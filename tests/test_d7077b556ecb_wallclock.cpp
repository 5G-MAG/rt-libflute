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
// The wallclock the library reads can be installed by the application, so that an MBS Client that has synchronised its
// wallclock judges the expiry of an FDT Instance on that wallclock and not on the host clock. The library part of case
// d7077b556ecb of board card 311 (MBS User Services: Time synchronisation), whose client part is in rt-mbs-client.
//
// TS 26.502 V19.6.0 clause 4.2.7: "Aligned with the specification of time synchronization for MBMS specified in clause 4.6
// of TS 26.346 [20], the MBS Client is required to be time-synchronized with the 5G System (i.e. MBSF, MBSTF and/or the MBS
// AS) with a precision of at least ±1s to support certain MBS User Service functions."
// TS 26.346 V19.3.0 clause 7.2.9: "For MBMS operation, the UE shall not use a received FDT Instance to interpret packets
// received beyond the expiration time of the FDT Instance."
// RFC 3926 clause 3.3 requires a sender to use an expiry time in the future of its Sender Current Time, which is read here.
//
// The tests that run a Receiver replay the datagrams of a transmission that a Transmitter made, with the Expires of its FDT
// Instance rewritten in place (10 digits, so the length of the FDT does not change).

#include <gtest/gtest.h>

#include <boost/asio.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "File.h"
#include "FileDeliveryTable.h"
#include "Receiver.h"
#include "Transmitter.h"
#include "WallClock.h"

namespace
{
    using namespace std::chrono_literals;
    using boost::asio::ip::udp;
    using Datagrams = std::vector<std::vector<uint8_t>>;

    constexpr uint64_t tsi = 83;
    const std::string group = "239.255.0.83";
    constexpr uint64_t ntp_to_unix_offset = 2208988800ULL;

    uint64_t host_ntp_now()
    {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count() +
               ntp_to_unix_offset;
    }

    /// Puts a wallclock that is `offset` away from the host clock in place for the length of a test.
    struct ScopedWallClock {
        explicit ScopedWallClock(std::chrono::seconds offset)
        {
            LibFlute::WallClock::set_source([offset] { return std::chrono::system_clock::now() + offset; });
        }
        ~ScopedWallClock() { LibFlute::WallClock::reset_source(); }
    };

    void arm(udp::socket& socket, udp::endpoint& from, std::array<uint8_t, 2048>& buffer, Datagrams& out)
    {
        socket.async_receive_from(boost::asio::buffer(buffer), from, [&](const boost::system::error_code& ec, size_t n) {
            if (!ec) {
                out.emplace_back(buffer.begin(), buffer.begin() + n);
                arm(socket, from, buffer, out);
            }
        });
    }

    /// The datagrams that a Transmitter sends for one plain object.
    Datagrams capture_transmission(short port)
    {
        boost::asio::io_context cio, tio;
        udp::socket socket(cio, udp::endpoint(boost::asio::ip::make_address("127.0.0.1"), port));
        udp::endpoint from;
        std::array<uint8_t, 2048> buffer{};
        Datagrams out;
        arm(socket, from, buffer, out);

        LibFlute::Transmitter tx("127.0.0.1", port, tsi, 1400, 0, tio);
        std::vector<char> data(8000, 'x');
        auto description = std::make_shared<LibFlute::Transmitter::FileDescription>("o.bin", data);
        tx.send(description);

        std::thread sender([&] { tio.run_for(1s); });
        cio.run_for(1200ms);
        tio.stop();
        sender.join();
        return out;
    }

    /// The 10 digits that follow the first 'Expires="' of the FDT datagram.
    std::optional<uint64_t> expires_of(const std::vector<uint8_t>& datagram)
    {
        const std::string key = "Expires=\"";
        const std::string text(datagram.begin(), datagram.end());
        const size_t pos = text.find(key);
        if (pos == std::string::npos) {
            return std::nullopt;
        }
        return std::stoull(text.substr(pos + key.size(), 10));
    }

    void set_expires(std::vector<uint8_t>& datagram, uint64_t value)
    {
        const std::string key = "Expires=\"";
        const std::string text(datagram.begin(), datagram.end());
        size_t pos = text.find(key);
        ASSERT_NE(pos, std::string::npos);
        pos += key.size();
        std::string digits = std::to_string(value);
        ASSERT_LE(digits.size(), 10U);
        digits.insert(0, 10 - digits.size(), '0');
        for (size_t i = 0; i < digits.size(); ++i) {
            datagram[pos + i] = static_cast<uint8_t>(digits[i]);
        }
    }

    /// A Receiver on its own thread that records the reports of an expired FDT Instance and the files it completes.
    struct Rig {
        boost::asio::io_context rio;
        udp::endpoint tunnel;
        std::unique_ptr<LibFlute::Receiver> receiver;
        std::thread thread;
        std::mutex mutex;
        std::vector<uint32_t> expiry_reports;
        std::vector<std::string> completed;
        udp::socket socket;

        explicit Rig(short port) : tunnel(boost::asio::ip::make_address("127.0.0.1"), port + 1), socket(sio(), udp::v4())
        {
            receiver = std::make_unique<LibFlute::Receiver>("0.0.0.0", group, port, tsi, rio, "", tunnel,
                                                            boost::asio::ip::make_address("127.0.0.1"), std::nullopt);
            receiver->register_fdt_expiry_callback([this](uint32_t id, uint64_t) {
                const std::lock_guard<std::mutex> lock(mutex);
                expiry_reports.push_back(id);
            });
            receiver->register_completion_callback([this](std::shared_ptr<LibFlute::File> file) {
                const std::lock_guard<std::mutex> lock(mutex);
                completed.push_back(file->meta().content_location);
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

        void send(const std::vector<uint8_t>& datagram) { socket.send_to(boost::asio::buffer(datagram), tunnel); }

        std::vector<uint32_t> reports()
        {
            const std::lock_guard<std::mutex> lock(mutex);
            return expiry_reports;
        }

        std::vector<std::string> done()
        {
            const std::lock_guard<std::mutex> lock(mutex);
            return completed;
        }
    };

    /// Sends the whole captured transmission, its FDT first with the Expires given, and waits for it to be taken in.
    void replay(Rig& rig, const Datagrams& datagrams, uint64_t fdt_expires)
    {
        std::vector<uint8_t> fdt = datagrams.at(0);
        set_expires(fdt, fdt_expires);
        rig.send(fdt);
        std::this_thread::sleep_for(200ms);
        for (size_t i = 1; i < datagrams.size(); ++i) {
            rig.send(datagrams[i]);
        }
        std::this_thread::sleep_for(800ms);
    }
} // namespace

TEST(WallClockTest_d7077b556ecb, TheInstalledSourceIsWhatTheLibraryReadsAndAnEmptyOneRestoresTheHostClock)
{
    const auto host_before = host_ntp_now();
    {
        ScopedWallClock behind(-3600s);
        const auto read = LibFlute::WallClock::ntp_seconds_now();
        EXPECT_NEAR(static_cast<double>(read), static_cast<double>(host_before) - 3600.0, 2.0);
        EXPECT_NEAR(static_cast<double>(LibFlute::WallClock::unix_seconds_now()),
                    static_cast<double>(host_before) - 3600.0 - static_cast<double>(ntp_to_unix_offset), 2.0);
    }
    EXPECT_NEAR(static_cast<double>(LibFlute::WallClock::ntp_seconds_now()), static_cast<double>(host_ntp_now()), 2.0);
}

TEST(WallClockTest_d7077b556ecb, ASourceMayBeInstalledWhileOtherThreadsReadTheClock)
{
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> reads{0};
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i) {
        readers.emplace_back([&] {
            while (!stop) {
                (void)LibFlute::WallClock::now();
                ++reads;
            }
        });
    }
    // The rounds below take a fraction of a millisecond, and are over before a reader has been scheduled on a busy machine: the
    // source is to be replaced while the clock is being read, so the first read is waited for.
    while (reads.load() == 0) {
        std::this_thread::yield();
    }
    for (int round = 0; round < 200; ++round) {
        LibFlute::WallClock::set_source([round] { return std::chrono::system_clock::now() + std::chrono::seconds(round); });
        LibFlute::WallClock::reset_source();
    }
    stop = true;
    for (auto& reader : readers) {
        reader.join();
    }
    EXPECT_GT(reads.load(), 0U);
}

TEST(WallClockTest_d7077b556ecb, ATransmitterWritesTheExpiresOfAnFdtInstanceOnTheInstalledWallclock)
{
    // The instance is valid for twice the repeat interval (5 s by default), counted from the wallclock the sender reads.
    // RFC 3926 clause 3.3: an expiry in the future of the sender's current time, which is that wallclock.
    ScopedWallClock ahead(7200s);
    const uint64_t wall_now = host_ntp_now() + 7200;
    const Datagrams datagrams = capture_transmission(23100);
    ASSERT_GE(datagrams.size(), 2U);
    const auto expires = expires_of(datagrams.at(0));
    ASSERT_TRUE(expires.has_value());
    EXPECT_NEAR(static_cast<double>(*expires), static_cast<double>(wall_now + 10), 3.0)
        << "the Expires was taken from the host clock, not from the installed wallclock";
}

TEST(WallClockTest_d7077b556ecb, AnFdtInstanceMustExpireInTheFutureOfTheInstalledWallclock)
{
    LibFlute::FecOti oti{};
    LibFlute::FileDeliveryTable fdt(1, oti);
    ScopedWallClock ahead(3600s);
    // In the future of the host clock, in the past of the wallclock: refused.
    EXPECT_THROW(fdt.set_expires(host_ntp_now() + 600), std::runtime_error);
    // In the future of the wallclock: accepted.
    EXPECT_NO_THROW(fdt.set_expires(host_ntp_now() + 3600 + 600));
}

TEST(WallClockTest_d7077b556ecb, AReceiverHoldsAnFdtInstanceThatIsValidOnTheInstalledWallclockEvenThoughTheHostClockSaysItExpired)
{
    const Datagrams datagrams = capture_transmission(23110);
    ASSERT_GE(datagrams.size(), 2U);
    // The host clock is an hour ahead of the synchronised wallclock; the instance expired 10 minutes ago by the host clock
    // and has 50 minutes to go on the wallclock.
    ScopedWallClock behind(-3600s);
    Rig rig(23120);
    replay(rig, datagrams, host_ntp_now() - 600);
    EXPECT_TRUE(rig.reports().empty()) << "the instance was reported expired on the host clock";
    ASSERT_EQ(rig.done().size(), 1U) << "the object was dropped with an FDT Instance that is valid on the wallclock";
    EXPECT_EQ(rig.done()[0], "o.bin");
}

TEST(WallClockTest_d7077b556ecb, AReceiverDropsAnFdtInstanceThatHasExpiredOnTheInstalledWallclockEvenThoughTheHostClockSaysItIsValid)
{
    const Datagrams datagrams = capture_transmission(23130);
    ASSERT_GE(datagrams.size(), 2U);
    // The host clock is an hour behind the synchronised wallclock; the instance has 10 minutes to go by the host clock and
    // expired 50 minutes ago on the wallclock.
    ScopedWallClock ahead(3600s);
    Rig rig(23140);
    replay(rig, datagrams, host_ntp_now() + 600);
    EXPECT_EQ(rig.reports().size(), 1U) << "the instance was not reported expired on the wallclock";
    EXPECT_TRUE(rig.done().empty()) << "an object was interpreted with an FDT Instance that has expired on the wallclock";
}

TEST(WallClockTest_d7077b556ecb, TheTimeAFileWasFirstReceivedIsTakenOnTheInstalledWallclock)
{
    // The reception time of the first packet of an object is a wallclock time, the one the repair start time starts from.
    // TS 26.517 V19.3.0 clause 6.2.4.3.2: "the sum of (i) the reception time of the first packet of this transmission object and (ii) the value of a parameter in the service announcement offsetTime associated with this FLUTE Session in milliseconds, if the offsetTime parameter is present, or else"
    ScopedWallClock behind(-3600s);
    LibFlute::FileDeliveryTable::FileEntry entry{};
    entry.toi = 1;
    entry.content_length = 100;
    entry.fec_oti.encoding_id = LibFlute::FecScheme::CompactNoCode;
    entry.fec_oti.transfer_length = 100;
    entry.fec_oti.encoding_symbol_length = 50;
    entry.fec_oti.max_source_block_length = 64;
    LibFlute::File file(entry);
    const auto host_unix = static_cast<double>(host_ntp_now() - ntp_to_unix_offset);
    EXPECT_NEAR(static_cast<double>(file.received_at()), host_unix - 3600.0, 2.0);
}
