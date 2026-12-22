// libflute - FLUTE/ALC library
//
// Copyright (C) 2026 5G-MAG Association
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
// The FDT Instances of an object collection or an object carousel describe every object that is available, and an object
// that is sent again is described by an instance that has not expired.
// Cases 1fb54b48174e and 6346aba7a2f9 of board card 280 (MBS User Services: Object Distribution Method).
//
// TS 26.517 V19.3.0 clause 6.2.3.3: "In this operating mode, each FDT Instance delivered in the FLUTE Session should describe all objects that are currently part of the collection."
// TS 26.517 V19.3.0 clause 6.2.3.4: "In this operating mode, the FDT Instance should describe all objects that are currently available in the FLUTE Session, considering the potential object update interval."
// TS 26.517 V19.3.0 clause 6.2.1: "Generally, the end of transmission of an object is the expiry time for the latest FDT instance describing the object."
// TS 26.346 V19.3.0 clause 7.2.9: "For MBMS operation, the UE shall not use a received FDT Instance to interpret packets received beyond the expiration time of the FDT Instance."
//
// A Transmitter drops the description of an object once the object has been sent, unless retain_transmitted_in_fdt() is
// on, which a sender of a collection or a carousel sets. The first test holds the retained table to what the first two
// clauses ask, on the wire; the second holds a carousel that sends an object again after an idle gap to the last two: the
// object is not sent while the only instance describing it has expired.
//
// The repeat interval of the FDT is one second, so that an instance is valid for two seconds. The datagrams of a Transmitter
// are captured on a loopback socket and the FDT Instances in them are read.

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
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "AlcPacket.h"
#include "File.h"
#include "Transmitter.h"

namespace
{
    using namespace std::chrono_literals;
    using boost::asio::ip::udp;

    constexpr uint64_t tsi = 84;
    constexpr uint64_t ntp_to_unix_offset = 2208988800ULL;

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
        explicit Sender(short port, uint32_t rate = 0)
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

    std::vector<char> payload(size_t octets, char fill)
    {
        return std::vector<char>(octets, fill);
    }

    /// The FDT datagrams, in the order they arrived.
    std::vector<Datagram> fdt_datagrams(const std::vector<Datagram>& datagrams)
    {
        std::vector<Datagram> out;
        for (const auto& d : datagrams) {
            if (d.toi == 0 && d.expires != 0) {
                out.push_back(d);
            }
        }
        return out;
    }
} // namespace

TEST(FdtRetentionTest_6346aba7a2f9, EveryInstanceOfARetainedTableDescribesEveryObjectOfTheCollectionAndDropsOneThatIsWithdrawn)
{
    Capture capture(23200);
    Sender sender(23200);
    sender.tx.retain_transmitted_in_fdt(true);
    const auto a = payload(3000, 'a'), b = payload(3000, 'b'), c = payload(3000, 'c');
    auto da = std::make_shared<LibFlute::Transmitter::FileDescription>("http://example.invalid/a.bin", a);
    auto db = std::make_shared<LibFlute::Transmitter::FileDescription>("http://example.invalid/b.bin", b);
    auto dc = std::make_shared<LibFlute::Transmitter::FileDescription>("http://example.invalid/c.bin", c);
    sender.tx.send(da);
    sender.tx.send(db);
    sender.tx.send(dc);
    sender.run();
    std::this_thread::sleep_for(3500ms);

    const auto before_withdrawal = fdt_datagrams(capture.seen());
    ASSERT_GE(before_withdrawal.size(), 2U) << "the FDT was not repeated after the objects had been sent";
    for (const auto& d : before_withdrawal) {
        EXPECT_EQ(d.files, 3U) << "an FDT Instance delivered after the objects were sent did not describe all of them";
    }

    // An object that leaves the collection is no longer described; the others still are.
    const auto seen_before = capture.seen().size();
    sender.tx.withdraw_file(db->toi());
    std::this_thread::sleep_for(1500ms);
    const auto all = capture.seen();
    ASSERT_GT(all.size(), seen_before);
    const auto after_withdrawal = fdt_datagrams(std::vector<Datagram>(all.begin() + seen_before, all.end()));
    ASSERT_FALSE(after_withdrawal.empty());
    for (const auto& d : after_withdrawal) {
        EXPECT_EQ(d.files, 2U) << "an FDT Instance still described the object that was withdrawn";
    }
}

TEST(FdtRetentionTest_6346aba7a2f9, AnObjectSentAgainAfterAnIdleGapIsNotSentWhileTheOnlyInstanceDescribingItHasExpired)
{
    Capture capture(23210);
    Sender sender(23210);
    sender.tx.retain_transmitted_in_fdt(true);
    const auto data = payload(3000, 'q');
    auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("http://example.invalid/carousel.bin", data);
    sender.tx.send(description);
    sender.run();
    // Longer than an instance is valid for (two repeat intervals): the carousel is between two rotations. Half an interval
    // after a repeat of the FDT, so that the repeat does not come at the moment the object is sent again.
    std::this_thread::sleep_for(3500ms);
    const auto sent_before = capture.seen().size();
    // The next rotation: the same object under the same TOI, described exactly as before.
    sender.tx.send(description);
    std::this_thread::sleep_for(500ms);

    const auto datagrams = capture.seen();
    ASSERT_GT(datagrams.size(), sent_before) << "the object was not sent again";
    uint64_t latest_expires = 0;
    bool checked = false;
    for (size_t i = 0; i < datagrams.size(); ++i) {
        const auto& d = datagrams[i];
        if (d.toi == 0 && d.expires != 0) {
            latest_expires = d.expires;
        } else if (d.toi != 0 && d.toi != UINT64_MAX && i >= sent_before) {
            checked = true;
            EXPECT_GE(latest_expires, d.ntp_at) << "a packet of the object was sent while the latest FDT Instance had expired";
            break;
        }
    }
    EXPECT_TRUE(checked);
}

TEST(FdtRetentionTest_6346aba7a2f9, AnObjectSentAgainWhileTheInstanceIsValidForAnotherIntervalIssuesNoNewInstance)
{
    Capture capture(23220);
    Sender sender(23220);
    sender.tx.retain_transmitted_in_fdt(true);
    // An instance is valid for six seconds, whole seconds of Expires making it five at the least: more than an interval at
    // the time the object is sent again, whatever the fraction of the second.
    sender.tx.fdt_repeat_interval(3);
    const auto data = payload(3000, 'r');
    auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("http://example.invalid/again.bin", data);
    sender.tx.send(description);
    sender.run();
    std::this_thread::sleep_for(300ms);
    sender.tx.send(description);
    std::this_thread::sleep_for(500ms);

    // The instance is valid for far longer than an interval: nothing to renew, and a renewal would restart an FDT of several
    // symbols from its first one.
    EXPECT_EQ(instances(capture.seen()).size(), 1U);
}
