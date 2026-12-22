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
// The Receiver reports the reception time of the first packet of each object, so that an MBS Client starts the back-off of
// the in-session object repair at that packet and not at the next time it looks.
// Cases 8880d0636e44 (offsetTime) and 36c810230b9c (repairStartTime) of board card 302 (MBS User Services: Object repair),
// library part.
//
// TS 26.517 V19.3.0 clause 5.2.8: "For in-session repair: delay after receiving a packet for an object in the object delivery session."
// TS 26.517 V19.3.0 clause 6.2.4.3.2: "the sum of (i) the reception time of the first packet of this transmission object and (ii) the value of a parameter in the service announcement offsetTime associated with this FLUTE Session in milliseconds"
//
// The datagrams of a transmission of two objects are captured from a Transmitter and replayed to a Receiver one at a time, so
// that the time of each packet is known to the test.

#include <gtest/gtest.h>

#include <boost/asio.hpp>

#include <array>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "AlcPacket.h"
#include "File.h"
#include "Receiver.h"
#include "Transmitter.h"
#include "WallClock.h"

namespace
{
    using namespace std::chrono_literals;
    using boost::asio::ip::udp;
    using Datagram = std::vector<uint8_t>;
    using Clock = LibFlute::WallClock;

    constexpr uint64_t tsi = 88;
    const std::string group = "239.255.0.88";

    uint64_t toi_of(Datagram datagram)
    {
        LibFlute::AlcPacket packet(reinterpret_cast<char*>(datagram.data()), datagram.size());
        return packet.toi();
    }

    void arm(udp::socket& socket, udp::endpoint& from, std::array<uint8_t, 2048>& buffer, std::vector<Datagram>& out)
    {
        socket.async_receive_from(boost::asio::buffer(buffer), from, [&](const boost::system::error_code& ec, size_t n) {
            if (!ec) {
                out.emplace_back(buffer.begin(), buffer.begin() + n);
                arm(socket, from, buffer, out);
            }
        });
    }

    /// What a Transmitter sends for two objects, in the order it sends it, by TOI: the FDT Instances (TOI 0), the packets of
    /// the first object and those of the second.
    struct Transmission {
        std::vector<Datagram> fdt;
        std::vector<Datagram> first;
        std::vector<Datagram> second;
    };

    /// The first object is content encoded with gzip when asked: its packets then carry an EXT_FTI of their own, so that the
    /// Receiver can start the object from a packet without the FDT Instance that describes it. The data is not
    /// compressible, so the encoded object still takes several packets.
    Transmission capture_transmission(short port, size_t first_octets, size_t second_octets, bool gzip_first = false)
    {
        boost::asio::io_context cio, tio;
        udp::socket socket(cio, udp::endpoint(boost::asio::ip::make_address("127.0.0.1"), port));
        udp::endpoint from;
        std::array<uint8_t, 2048> buffer{};
        std::vector<Datagram> all;
        arm(socket, from, buffer, all);

        LibFlute::Transmitter tx("127.0.0.1", port, tsi, 1400, 0, tio);
        std::vector<char> a(first_octets, 'a'), b(second_octets, 'b');
        if (gzip_first) {
            uint32_t state = 12345;
            for (auto& c : a) {
                state = state * 1664525U + 1013904223U;
                c = static_cast<char>(state >> 24);
            }
        }
        auto da = std::make_shared<LibFlute::Transmitter::FileDescription>("a.bin", a);
        if (gzip_first) {
            da->set_compression(LibFlute::Transmitter::FileDescription::COMPRESSION_GZIP);
        }
        auto db = std::make_shared<LibFlute::Transmitter::FileDescription>("b.bin", b);
        const auto toi_a = tx.send(da);
        const auto toi_b = tx.send(db);

        std::thread sender([&] { tio.run_for(1s); });
        cio.run_for(1200ms);
        tio.stop();
        sender.join();

        Transmission out;
        for (const auto& d : all) {
            const auto toi = toi_of(d);
            (toi == 0 ? out.fdt : toi == toi_a ? out.first : out.second).push_back(d);
        }
        return out;
    }

    /// A Receiver on its own thread that records what the first-packet callback reports.
    struct Rig {
        struct Report {
            std::shared_ptr<LibFlute::File> file;
            Clock::time_point at;
            bool complete_then; ///< whether the File was complete when the callback ran
            bool in_list_then;  ///< whether the File was in file_list() when the callback ran
        };

        boost::asio::io_context rio;
        udp::endpoint tunnel;
        std::unique_ptr<LibFlute::Receiver> receiver;
        std::thread thread;
        std::mutex mutex;
        std::vector<Report> reports;
        std::vector<std::string> order; ///< "completed" and "first packet", in the order the callbacks ran
        udp::socket socket;

        explicit Rig(short port) : tunnel(boost::asio::ip::make_address("127.0.0.1"), port + 1), socket(sio(), udp::v4())
        {
            receiver = std::make_unique<LibFlute::Receiver>("0.0.0.0", group, port, tsi, rio, "", tunnel,
                                                            boost::asio::ip::make_address("127.0.0.1"), std::nullopt);
            receiver->register_completion_callback([this](std::shared_ptr<LibFlute::File>) {
                const std::lock_guard<std::mutex> lock(mutex);
                order.push_back("completed");
            });
            receiver->register_first_packet_callback([this](std::shared_ptr<LibFlute::File> file, Clock::time_point at) {
                bool listed = false;
                // Taking the lock of the Receiver is what a callback that held it could not do.
                for (const auto& held : receiver->file_list()) {
                    listed = listed || held == file;
                }
                receiver->remove_expired_files(3600);
                const std::lock_guard<std::mutex> lock(mutex);
                reports.push_back({file, at, file->complete(), listed});
                order.push_back("first packet");
            });
            thread = std::thread([this] { rio.run(); });
            std::this_thread::sleep_for(200ms);
        }

        ~Rig()
        {
            rio.stop();
            thread.join();
        }

        static boost::asio::io_context& sio()
        {
            static boost::asio::io_context context;
            return context;
        }

        /// Sends the datagram and waits until the Receiver has had time to take it in.
        void send(const Datagram& datagram)
        {
            socket.send_to(boost::asio::buffer(datagram), tunnel);
            std::this_thread::sleep_for(60ms);
        }

        std::vector<Report> seen()
        {
            const std::lock_guard<std::mutex> lock(mutex);
            return reports;
        }

        std::vector<std::string> callbacks()
        {
            const std::lock_guard<std::mutex> lock(mutex);
            return order;
        }
    };
} // namespace

TEST(FirstPacketTest_8880d0636e44, TheFirstPacketOfEachObjectIsReportedOnceWithItsReceptionTime)
{
    const auto transmission = capture_transmission(24200, 8000, 8000);
    ASSERT_FALSE(transmission.fdt.empty());
    ASSERT_GE(transmission.first.size(), 3U);
    ASSERT_GE(transmission.second.size(), 3U);

    Rig rig(24210);
    for (const auto& d : transmission.fdt) {
        rig.send(d);
    }
    EXPECT_TRUE(rig.seen().empty()) << "the FDT, or the description of an object, was taken for the packet of an object";

    // The first packet of the first object is sent at a time the test knows.
    const auto before = Clock::now();
    rig.send(transmission.first[0]);
    const auto after = Clock::now();
    ASSERT_EQ(rig.seen().size(), 1U) << "the first packet of the first object was not reported";
    const auto first = rig.seen()[0];
    EXPECT_GE(first.at, before);
    EXPECT_LE(first.at, after);
    EXPECT_EQ(first.file->meta().toi, 1U);
    EXPECT_EQ(first.file->first_packet_at(), first.at) << "the File does not hold the time that was reported";
    EXPECT_FALSE(first.complete_then);
    EXPECT_TRUE(first.in_list_then);

    // Later packets of the object are not first packets, however long after.
    std::this_thread::sleep_for(300ms);
    for (size_t i = 1; i < transmission.first.size(); ++i) {
        rig.send(transmission.first[i]);
    }
    EXPECT_EQ(rig.seen().size(), 1U) << "a later packet of the object was reported as a first packet";

    // The second object begins later and has its own time.
    const auto second_before = Clock::now();
    rig.send(transmission.second[0]);
    const auto second_after = Clock::now();
    ASSERT_EQ(rig.seen().size(), 2U);
    const auto second = rig.seen()[1];
    EXPECT_EQ(second.file->meta().toi, 2U);
    EXPECT_GE(second.at, second_before);
    EXPECT_LE(second.at, second_after);
    EXPECT_GE(second.at - first.at, 300ms) << "the second object took the time of the first";
}

TEST(FirstPacketTest_8880d0636e44, TheTimeIsReadOnTheWallclockTheApplicationInstalled)
{
    const auto transmission = capture_transmission(24220, 8000, 1000);
    ASSERT_GE(transmission.first.size(), 3U);

    // An MBS Client keeps a wallclock of its own, which is not the host clock: here two seconds ahead of it, which keeps the
    // FDT Instance, that expires ten seconds after it was sent, valid.
    Clock::set_source([] { return std::chrono::system_clock::now() + 2s; });
    {
        Rig rig(24230);
        for (const auto& d : transmission.fdt) {
            rig.send(d);
        }
        const auto before = Clock::now();
        rig.send(transmission.first[0]);
        const auto after = Clock::now();
        const auto reports = rig.seen();
        Clock::reset_source();
        ASSERT_EQ(reports.size(), 1U);
        EXPECT_GE(reports[0].at, before);
        EXPECT_LE(reports[0].at, after);
        EXPECT_GE(reports[0].at, std::chrono::system_clock::now() + 1s) << "the time is the one of the host clock";
    }
    Clock::reset_source();
}

TEST(FirstPacketTest_8880d0636e44, AnObjectOfOnePacketIsReportedAfterItsCompletion)
{
    // An object of one packet is complete when its first packet has been taken in, and is gone from the list of the files:
    // the report says it, and gives the File whose first packet time can still be read.
    const auto transmission = capture_transmission(24240, 400, 8000);
    ASSERT_EQ(transmission.first.size(), 1U);

    Rig rig(24250);
    for (const auto& d : transmission.fdt) {
        rig.send(d);
    }
    rig.send(transmission.first[0]);
    const auto reports = rig.seen();
    ASSERT_EQ(reports.size(), 1U);
    EXPECT_TRUE(reports[0].complete_then);
    EXPECT_FALSE(reports[0].in_list_then);
    EXPECT_EQ(reports[0].file->first_packet_at(), reports[0].at);
    EXPECT_EQ(rig.callbacks(), (std::vector<std::string>{"completed", "first packet"}));
}

TEST(FirstPacketTest_8880d0636e44, APacketThatWasDroppedForLackOfADescriptionOfTheObjectIsNotTheFirstPacket)
{
    const auto transmission = capture_transmission(24260, 8000, 1000);
    ASSERT_GE(transmission.first.size(), 3U);

    Rig rig(24270);
    // No FDT Instance describes the object yet, and the packet carries no EXT_FTI to start from: the Receiver drops it.
    rig.send(transmission.first[0]);
    EXPECT_TRUE(rig.seen().empty());
    for (const auto& d : transmission.fdt) {
        rig.send(d);
    }
    EXPECT_TRUE(rig.seen().empty());
    const auto before = Clock::now();
    rig.send(transmission.first[1]);
    ASSERT_EQ(rig.seen().size(), 1U);
    EXPECT_GE(rig.seen()[0].at, before);
}

TEST(FirstPacketTest_8880d0636e44, AnObjectStartedFromItsOwnExtFtiIsReportedAtItsFirstPacketToo)
{
    const auto transmission = capture_transmission(24280, 8000, 1000, true);
    ASSERT_GE(transmission.first.size(), 3U);

    Rig rig(24290);
    // No FDT Instance has arrived: the packet starts the object from its EXT_FTI, and the object has no Content-Location yet.
    const auto before = Clock::now();
    rig.send(transmission.first[0]);
    const auto after = Clock::now();
    ASSERT_EQ(rig.seen().size(), 1U);
    EXPECT_GE(rig.seen()[0].at, before);
    EXPECT_LE(rig.seen()[0].at, after);
    EXPECT_TRUE(rig.seen()[0].file->meta().content_location.empty());
    rig.send(transmission.first[1]);
    EXPECT_EQ(rig.seen().size(), 1U);
}

TEST(FirstPacketTest_8880d0636e44, ACallbackThatThrowsDoesNotStopTheReceptionOfTheObject)
{
    const auto transmission = capture_transmission(24300, 8000, 1000);
    ASSERT_GE(transmission.first.size(), 3U);

    boost::asio::io_context rio;
    const udp::endpoint tunnel(boost::asio::ip::make_address("127.0.0.1"), 24311);
    LibFlute::Receiver receiver("0.0.0.0", group, 24310, tsi, rio, "", tunnel, boost::asio::ip::make_address("127.0.0.1"),
                                std::nullopt);
    std::mutex mutex;
    int first_packets = 0, completed = 0;
    receiver.register_first_packet_callback([&](std::shared_ptr<LibFlute::File>, Clock::time_point) {
        const std::lock_guard<std::mutex> lock(mutex);
        ++first_packets;
        throw std::runtime_error("the application failed");
    });
    receiver.register_completion_callback([&](std::shared_ptr<LibFlute::File>) {
        const std::lock_guard<std::mutex> lock(mutex);
        ++completed;
    });
    std::thread thread([&] { rio.run(); });
    std::this_thread::sleep_for(200ms);
    {
        boost::asio::io_context sio;
        udp::socket socket(sio, udp::v4());
        for (const auto& d : transmission.fdt) {
            socket.send_to(boost::asio::buffer(d), tunnel);
            std::this_thread::sleep_for(60ms);
        }
        for (const auto& d : transmission.first) {
            socket.send_to(boost::asio::buffer(d), tunnel);
            std::this_thread::sleep_for(60ms);
        }
    }
    rio.stop();
    thread.join();
    const std::lock_guard<std::mutex> lock(mutex);
    EXPECT_EQ(first_packets, 1);
    EXPECT_EQ(completed, 1) << "the object was not received after the callback threw";
}
