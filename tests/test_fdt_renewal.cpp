// libflute - FLUTE/ALC library
//
// Copyright (C) 2026 5G-MAG Association (Jordi J. Gimenez <gimenez@5g-mag.com>)
//
// Licensed under the License terms and conditions for use, reproduction, and
// distribution of 5G-MAG software (the “License”).  You may not use this file
// except in compliance with the License.  You may obtain a copy of the License at
// https://www.5g-mag.com/reference-tools.  Unless required by applicable law or
// agreed to in writing, software distributed under the License is distributed on
// an “AS IS” BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express
// or implied.
//
// See the License for the specific language governing permissions and limitations
// under the License.
//
// An object that takes longer to send than an FDT Instance is valid for stays described by an instance that has not
// expired: the FDT Instance is issued again, as a new instance, while the object is being sent.
//
// TS 26.517 V19.3.0 clause 6.2.1: "Generally, the end of transmission of an object is the expiry time for the latest FDT instance describing the object."
//
// The repeat interval of the FDT is set to one second, so that an instance is valid for two seconds and an object of
// five seconds outlasts it. The datagrams of a Transmitter are captured on a loopback socket and the FDT Instances in
// them are read; one test sends to a Receiver.

#include <gtest/gtest.h>

#include <boost/asio.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <regex>
#include <string>
#include <thread>
#include <vector>

#include "AlcPacket.h"
#include "File.h"
#include "Receiver.h"
#include "Transmitter.h"

namespace
{
    using namespace std::chrono_literals;
    using boost::asio::ip::udp;

    constexpr uint64_t tsi = 81;
    constexpr uint64_t ntp_to_unix_offset = 2208988800ULL;
    constexpr uint32_t rate_kbps = 100;
    /// Five seconds of the object at 100 kbps, a little over: 62 500 octets are 5 s.
    constexpr size_t object_octets = 64000;

    uint64_t ntp_now()
    {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count() +
               ntp_to_unix_offset;
    }

    struct Datagram {
        std::chrono::steady_clock::time_point at;
        uint64_t ntp_at; ///< the whole second of the NTP clock at which it arrived
        uint64_t toi;
        uint32_t fdt_instance_id; ///< of an FDT datagram
        uint64_t expires;         ///< of an FDT datagram, 0 when the datagram holds no Expires
        size_t files = 0;         ///< the File elements of an FDT datagram
    };

    /// A socket that collects the datagrams of a Transmitter that sends to its address.
    struct Capture {
        boost::asio::io_context io;
        udp::socket socket;
        udp::endpoint from;
        std::array<uint8_t, 2048> buffer{};
        std::mutex mutex;
        std::vector<Datagram> datagrams;
        std::thread thread;

        explicit Capture(short port) : socket(io, udp::endpoint(boost::asio::ip::make_address("127.0.0.1"), port))
        {
            arm();
            thread = std::thread([this] { io.run(); });
        }

        ~Capture()
        {
            io.stop();
            thread.join();
        }

        void arm()
        {
            socket.async_receive_from(boost::asio::buffer(buffer), from, [this](const boost::system::error_code& ec, size_t n) {
                if (ec) {
                    return;
                }
                Datagram d{std::chrono::steady_clock::now(), ntp_now(), 0, 0, 0, 0};
                try {
                    LibFlute::AlcPacket packet(reinterpret_cast<char*>(buffer.data()), n);
                    d.toi = packet.toi();
                    if (d.toi == 0) {
                        d.fdt_instance_id = packet.fdt_instance_id();
                        /* The FDT is one symbol: the XML follows the headers and the four octets of the FEC Payload ID. */
                        const size_t offset = packet.header_length() + 4;
                        if (n > offset) {
                            const std::string xml(reinterpret_cast<char*>(buffer.data()) + offset, n - offset);
                            std::smatch match;
                            if (std::regex_search(xml, match, std::regex("Expires=\"([0-9]+)\""))) {
                                d.expires = std::stoull(match[1].str());
                            }
                            for (size_t at = xml.find("<File "); at != std::string::npos; at = xml.find("<File ", at + 1)) {
                                ++d.files;
                            }
                        }
                    }
                } catch (...) {
                    d.toi = UINT64_MAX;
                }
                {
                    const std::lock_guard<std::mutex> lock(mutex);
                    datagrams.push_back(d);
                }
                arm();
            });
        }

        std::vector<Datagram> seen()
        {
            const std::lock_guard<std::mutex> lock(mutex);
            return datagrams;
        }
    };

    std::vector<char> payload()
    {
        std::vector<char> data(object_octets);
        for (size_t i = 0; i < data.size(); ++i) {
            data[i] = static_cast<char>((i * 31 + i / 997) & 0xff);
        }
        return data;
    }

    /// The distinct FDT Instances in the order of their first datagram.
    std::vector<Datagram> instances(const std::vector<Datagram>& datagrams)
    {
        std::vector<Datagram> out;
        for (const auto& d : datagrams) {
            if (d.toi != 0 || d.expires == 0) {
                continue;
            }
            bool known = false;
            for (const auto& o : out) {
                known = known || (o.fdt_instance_id == d.fdt_instance_id);
            }
            if (!known) {
                out.push_back(d);
            }
        }
        return out;
    }

    /// Runs a Transmitter on its own io_context for the given time.
    struct Sender {
        boost::asio::io_context io;
        /* While the Transmitter is deactivated nothing is queued on the io_context, and run() would return: activate() sends from
           the io_context's thread, so the thread has to be running when the transmission starts again. */
        boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work{io.get_executor()};
        LibFlute::Transmitter tx;
        std::thread thread;

        /* Not active until run(): the first wait for a repeat of the FDT is armed when the Transmitter becomes active, so the
           interval has to be set before that for the first repeat to come after one second. */
        explicit Sender(short port, uint32_t rate = rate_kbps)
            : tx("127.0.0.1", port, tsi, 1400, rate, io, std::nullopt, LibFlute::FileDeliveryTable::FDT_NS_RFC3926, false)
        {
            tx.fdt_repeat_interval(1);
        }

        void run()
        {
            tx.activate();
            thread = std::thread([this] { io.run(); });
        }

        ~Sender()
        {
            tx.deactivate();
            work.reset();
            io.stop();
            if (thread.joinable()) {
                thread.join();
            }
        }
    };
} // namespace

TEST(FdtRenewalTest, AnObjectLongerThanAnInstanceIsDescribedByInstancesThatHaveNotExpired)
{
    Capture capture(22100);
    Sender sender(22100);
    const auto data = payload();
    auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("long.bin", data);
    sender.tx.send(description);
    sender.run();
    std::this_thread::sleep_for(7s);

    const auto datagrams = capture.seen();
    const auto ids = instances(datagrams);
    ASSERT_GE(ids.size(), 4U) << "the description was not issued again while the object was sent";
    for (size_t i = 1; i < ids.size(); ++i) {
        EXPECT_EQ(ids[i].fdt_instance_id, ids[i - 1].fdt_instance_id + 1) << "an instance follows the numbering";
        /* Expires counts whole seconds and the first repeat can come within the second of the first instance. */
        EXPECT_GE(ids[i].expires, ids[i - 1].expires) << "a renewed instance does not expire earlier";
    }
    EXPECT_GT(ids.back().expires, ids.front().expires) << "a renewed instance expires later";

    /* At every packet of the object, the latest instance sent before it has not expired. */
    uint64_t latest_expires = 0;
    size_t object_packets = 0;
    for (const auto& d : datagrams) {
        if (d.toi == 0 && d.expires != 0) {
            latest_expires = d.expires;
        } else if (d.toi != 0 && d.toi != UINT64_MAX) {
            ++object_packets;
            EXPECT_LE(d.ntp_at, latest_expires) << "a packet of the object was sent after the latest FDT Instance expired";
        }
    }
    EXPECT_GE(object_packets, 40U);
}

TEST(FdtRenewalTest, TheInstanceIsNotRenewedOnceTheObjectHasBeenSent)
{
    Capture capture(22110);
    Sender sender(22110);
    /* Kept in the FDT after it is sent, so that the FDT is repeated after the object: what is renewed is then seen to stop. */
    sender.tx.retain_transmitted_in_fdt(true);
    const auto data = payload();
    auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("long.bin", data);
    sender.tx.send(description);
    sender.run();
    std::this_thread::sleep_for(10s);

    const auto datagrams = capture.seen();
    std::chrono::steady_clock::time_point last_object_packet{};
    for (const auto& d : datagrams) {
        if (d.toi != 0 && d.toi != UINT64_MAX) {
            last_object_packet = d.at;
        }
    }
    ASSERT_NE(last_object_packet, std::chrono::steady_clock::time_point{}) << "the object was not sent";

    std::vector<uint32_t> ids_after;
    for (const auto& d : datagrams) {
        if (d.toi == 0 && d.expires != 0 && d.at > last_object_packet + 1500ms) {
            ids_after.push_back(d.fdt_instance_id);
        }
    }
    ASSERT_GE(ids_after.size(), 2U) << "the FDT was not repeated after the object, so nothing can be said about renewing";
    for (const auto id : ids_after) {
        EXPECT_EQ(id, ids_after.front()) << "the instance was renewed after the object had been sent";
    }
}

TEST(FdtRenewalTest, AnObjectSentWithinAnIntervalIsDescribedByOneInstance)
{
    Capture capture(22120);
    Sender sender(22120, 0);
    std::vector<char> data(3000, 'q');
    auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("short.bin", data);
    sender.tx.send(description);
    sender.run();
    std::this_thread::sleep_for(3500ms);

    EXPECT_EQ(instances(capture.seen()).size(), 1U);
}

TEST(FdtRenewalTest, ATransmissionThatStartsAgainDescribesTheObjectWithAnInstanceThatHasNotExpired)
{
    Capture capture(22130);
    Sender sender(22130);
    const auto data = payload();
    auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("long.bin", data);
    sender.tx.send(description);
    sender.run();
    std::this_thread::sleep_for(1200ms);
    sender.tx.deactivate();
    /* Longer than the instance is valid for: it has expired when the transmission starts again. */
    std::this_thread::sleep_for(3500ms);
    const auto before = capture.seen().size();
    const auto before_instances = instances(capture.seen()).size();
    sender.tx.activate();
    std::this_thread::sleep_for(500ms);

    const auto datagrams = capture.seen();
    ASSERT_GT(datagrams.size(), before) << "nothing was sent after the transmission started again";
    const auto& first = datagrams[before];
    EXPECT_EQ(first.toi, 0U) << "a packet of the object went out before an FDT Instance that describes it";
    EXPECT_GE(first.expires, first.ntp_at) << "the FDT Instance sent when the transmission started again had expired";
    EXPECT_EQ(instances(datagrams).size(), before_instances + 1) << "one new instance, not one for each datagram";
}

TEST(FdtRenewalTest, NothingIsRenewedAfterTheTransmissionIsHalted)
{
    Capture capture(22140);
    Sender sender(22140);
    const auto data = payload();
    auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("long.bin", data);
    sender.tx.send(description);
    sender.run();
    std::this_thread::sleep_for(1500ms);
    sender.tx.deactivate();
    std::this_thread::sleep_for(300ms);
    const auto count = capture.seen().size();
    std::this_thread::sleep_for(3500ms);
    EXPECT_EQ(capture.seen().size(), count);
}

TEST(FdtRenewalTest, TheRepeatIntervalCannotBeZero)
{
    boost::asio::io_context io;
    LibFlute::Transmitter tx("127.0.0.1", 22150, tsi, 1400, 0, io);
    EXPECT_EQ(tx.fdt_repeat_interval(), 5U);
    EXPECT_THROW(tx.fdt_repeat_interval(0), std::invalid_argument);
    EXPECT_EQ(tx.fdt_repeat_interval(), 5U);
    tx.fdt_repeat_interval(2);
    EXPECT_EQ(tx.fdt_repeat_interval(), 2U);
}

TEST(FdtRenewalTest, AReceiverGetsAnObjectLongerThanAnInstanceInBand)
{
    const std::string group = "239.255.0.81";
    constexpr short port = 22160;
    boost::asio::io_context receiver_io;
    boost::asio::io_context transmitter_io;
    LibFlute::Receiver receiver("0.0.0.0", group, port, tsi, receiver_io);
    LibFlute::Transmitter transmitter(group, port, tsi, 1400, rate_kbps, transmitter_io, std::nullopt,
                                      LibFlute::FileDeliveryTable::FDT_NS_RFC3926, false);
    transmitter.fdt_repeat_interval(1);

    std::mutex mutex;
    std::vector<char> received;
    int times = 0;
    receiver.register_completion_callback([&](const std::shared_ptr<LibFlute::File>& file) {
        const std::lock_guard<std::mutex> lock(mutex);
        ++times;
        received.assign(file->buffer(), file->buffer() + file->length());
    });
    std::atomic<int> reports{0};
    std::atomic<int> incomplete_at_report{0};
    receiver.register_fdt_expiry_callback([&](uint32_t, uint64_t) {
        ++reports;
        for (const auto& file : receiver.file_list()) {
            if (!file->complete()) {
                ++incomplete_at_report;
            }
        }
    });

    const auto data = payload();
    auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("long.bin", data);
    transmitter.send(description);

    transmitter.activate();
    std::thread receiver_thread([&] { receiver_io.run(); });
    std::thread transmitter_thread([&] { transmitter_io.run(); });
    const auto deadline = std::chrono::steady_clock::now() + 12s;
    for (;;) {
        {
            const std::lock_guard<std::mutex> lock(mutex);
            if (times > 0) {
                break;
            }
        }
        if (std::chrono::steady_clock::now() > deadline) {
            break;
        }
        std::this_thread::sleep_for(100ms);
    }
    /* Past the Expires of the last instance, to see that the object is delivered once and the expiry is reported once. */
    std::this_thread::sleep_for(4s);

    transmitter.deactivate();
    transmitter_io.stop();
    receiver.stop();
    receiver_io.stop();
    transmitter_thread.join();
    receiver_thread.join();

    const std::lock_guard<std::mutex> lock(mutex);
    ASSERT_EQ(times, 1) << "the object was not delivered once";
    EXPECT_EQ(received, data);
    /* The object is complete when the last instance expires: that is reported, with nothing left to repair. */
    EXPECT_EQ(reports.load(), 1);
    EXPECT_EQ(incomplete_at_report.load(), 0);
}

TEST(FdtRenewalTest, TheInstanceIsRenewedWhileADeactivationWaitsForTheObject)
{
    Capture capture(22170);
    Sender sender(22170);
    const auto data = payload();
    auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("long.bin", data);
    sender.tx.send(description);
    sender.run();
    std::this_thread::sleep_for(1500ms);
    /* The way a session that is deleted while it sends is wound up: the transmission is finished first. */
    sender.tx.deactivate(true);
    std::this_thread::sleep_for(7s);

    const auto datagrams = capture.seen();
    const auto ids = instances(datagrams);
    EXPECT_GE(ids.size(), 4U) << "the description was not issued again while the object was sent";
    uint64_t latest_expires = 0;
    std::chrono::steady_clock::time_point last{};
    for (const auto& d : datagrams) {
        if (d.toi == 0 && d.expires != 0) {
            latest_expires = d.expires;
        } else if (d.toi != 0 && d.toi != UINT64_MAX) {
            EXPECT_LE(d.ntp_at, latest_expires) << "a packet of the object was sent after the latest FDT Instance expired";
        }
        last = d.at;
    }
    /* The object has been sent, and with it the transmission has ended: nothing goes out after it. */
    const auto count = datagrams.size();
    std::this_thread::sleep_for(2500ms);
    EXPECT_EQ(capture.seen().size(), count);
    EXPECT_GT(last, std::chrono::steady_clock::time_point{});
}

TEST(FdtRenewalTest, ARenewedInstanceDescribesEveryFileOfTheTable)
{
    Capture capture(22180);
    Sender sender(22180);
    const auto first = payload();
    const std::vector<char> second(32000, 'z');
    auto one = std::make_shared<LibFlute::Transmitter::FileDescription>("one.bin", first);
    auto two = std::make_shared<LibFlute::Transmitter::FileDescription>("two.bin", second);
    sender.tx.send(one);
    sender.tx.send(two);
    sender.run();
    std::this_thread::sleep_for(3500ms);

    size_t renewed = 0;
    for (const auto& i : instances(capture.seen())) {
        /* While both are being sent every instance describes both. */
        EXPECT_EQ(i.files, 2U);
        ++renewed;
    }
    EXPECT_GE(renewed, 2U);
}

TEST(FdtRenewalTest, AReceiverThatJoinsInTheMiddleOfTheObjectHasTheIncompleteFileWhenTheLastInstanceExpires)
{
    const std::string group = "239.255.0.82";
    constexpr short port = 22190;
    boost::asio::io_context receiver_io;
    boost::asio::io_context transmitter_io;
    LibFlute::Transmitter transmitter(group, port, tsi, 1400, rate_kbps, transmitter_io, std::nullopt,
                                      LibFlute::FileDeliveryTable::FDT_NS_RFC3926, false);
    transmitter.fdt_repeat_interval(1);
    const auto data = payload();
    auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("long.bin", data);
    transmitter.send(description);
    transmitter.activate();
    std::thread transmitter_thread([&] { transmitter_io.run(); });
    std::this_thread::sleep_for(2500ms);

    LibFlute::Receiver receiver(
        "0.0.0.0", group, port, tsi, receiver_io);
    std::mutex mutex;
    int completed = 0;
    std::vector<std::vector<uint64_t>> incomplete_at_report;
    receiver.register_completion_callback([&](const std::shared_ptr<LibFlute::File>&) {
        const std::lock_guard<std::mutex> lock(mutex);
        ++completed;
    });
    receiver.register_fdt_expiry_callback([&](uint32_t, uint64_t) {
        std::vector<uint64_t> tois;
        for (const auto& file : receiver.file_list()) {
            if (!file->complete()) {
                tois.push_back(file->meta().toi);
            }
        }
        const std::lock_guard<std::mutex> lock(mutex);
        incomplete_at_report.push_back(tois);
    });
    std::thread receiver_thread([&] { receiver_io.run(); });
    /* The rest of the object (about 2.8 s), and then the Expires of the last instance (up to 2 s) and the wait for it. */
    std::this_thread::sleep_for(8s);

    transmitter.deactivate();
    transmitter_io.stop();
    receiver.stop();
    receiver_io.stop();
    transmitter_thread.join();
    receiver_thread.join();

    const std::lock_guard<std::mutex> lock(mutex);
    EXPECT_EQ(completed, 0) << "the first part of the object was not received, so it cannot be complete";
    ASSERT_EQ(incomplete_at_report.size(), 1U) << "the expiry of the last instance was not reported once";
    ASSERT_EQ(incomplete_at_report[0].size(), 1U) << "the File was not in file_list() at the report";
    EXPECT_EQ(incomplete_at_report[0][0], 1U);
}

TEST(FdtRenewalTest, ObjectsQueuedWhileTheInstanceIsRenewedAreSentAndDescribed)
{
    /* Queued from this thread while the io_context thread repeats and renews the FDT: the table, the serialised instance and
       the files are read and written from both, which a run under ThreadSanitizer checks. */
    Capture capture(22200);
    Sender sender(22200, 400);
    sender.run();
    std::vector<std::vector<char>> payloads;
    std::vector<std::shared_ptr<LibFlute::Transmitter::FileDescription>> descriptions;
    payloads.reserve(12);
    for (int i = 0; i < 12; ++i) {
        payloads.emplace_back(8000 + i, static_cast<char>('a' + i));
    }
    for (int i = 0; i < 12; ++i) {
        auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("o" + std::to_string(i) + ".bin", payloads[i]);
        descriptions.push_back(description);
        sender.tx.send(description);
        std::this_thread::sleep_for(300ms);
    }
    std::this_thread::sleep_for(2500ms);

    const auto datagrams = capture.seen();
    uint64_t latest_expires = 0;
    size_t object_packets = 0;
    for (const auto& d : datagrams) {
        if (d.toi == 0 && d.expires != 0) {
            latest_expires = d.expires;
        } else if (d.toi != 0 && d.toi != UINT64_MAX) {
            ++object_packets;
            EXPECT_LE(d.ntp_at, latest_expires);
        }
    }
    EXPECT_GE(object_packets, 12U * 6U);
    EXPECT_GE(instances(datagrams).size(), 12U);
}
