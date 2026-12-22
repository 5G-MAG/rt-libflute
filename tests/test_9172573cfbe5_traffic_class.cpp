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
// The DSCP marking of an MBS Distribution Session is applied to what the Transmitter sends: to the UDP socket (the outer
// header when a tunnel is used) and to the IPv4 Type-of-Service or IPv6 Traffic Class of the inner header of a tunnel.
// Case 9172573cfbe5 of board card 637 (MBS User Services: Distribution Session control in the MBSTF), library part.
//
// TS 29.581 V19.3.0 Table 6.1.6.2.4-1: “dscpMarking | string | O | 0..1 | DSCP Marking to be applied to outgoing traffic. It shall be encoded as two octet string in hexadecimal representation. The first octet shall contain the DSCP value in the IPv4 Type-of-Service or the IPv6 Traffic-Class field and the second octet shall contain the ToS/Traffic Class mask field, which shall be set to "0xFC". Write-Only: true |”
//
// The datagrams of a Transmitter are received on loopback sockets that ask for the Type-of-Service (IP_RECVTOS) or the
// Traffic Class (IPV6_RECVTCLASS) of every datagram, so that what is checked is what the kernel put in the header. A tunnel
// datagram carries an IP header and a UDP header of its own, which are read from its payload.

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <boost/asio.hpp>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include "AlcPacket.h"
#include "File.h"
#include "Transmitter.h"

namespace
{
    using namespace std::chrono_literals;
    using boost::asio::ip::udp;

    constexpr uint64_t tsi = 637;

    /// One datagram as received: the Type-of-Service or Traffic Class that arrived with it and its payload.
    struct Received {
        int marking = -1; ///< -1 when the kernel reported none
        std::vector<uint8_t> payload;
    };

    /// A loopback UDP socket that reports the Type-of-Service or Traffic Class of each datagram.
    class MarkedSocket {
    public:
        MarkedSocket(bool v6, uint16_t port) : _v6(v6)
        {
            _fd = ::socket(v6 ? AF_INET6 : AF_INET, SOCK_DGRAM, 0);
            if (_fd < 0) {
                throw std::runtime_error("socket");
            }
            const int on = 1;
            ::setsockopt(_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
            if (v6) {
                ::setsockopt(_fd, IPPROTO_IPV6, IPV6_RECVTCLASS, &on, sizeof(on));
                sockaddr_in6 address{};
                address.sin6_family = AF_INET6;
                address.sin6_addr = in6addr_loopback;
                address.sin6_port = htons(port);
                if (::bind(_fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
                    throw std::runtime_error("bind");
                }
            } else {
                ::setsockopt(_fd, IPPROTO_IP, IP_RECVTOS, &on, sizeof(on));
                sockaddr_in address{};
                address.sin_family = AF_INET;
                address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                address.sin_port = htons(port);
                if (::bind(_fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
                    throw std::runtime_error("bind");
                }
            }
            timeval timeout{0, 200000};
            ::setsockopt(_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        }

        ~MarkedSocket() { ::close(_fd); }

        /// Reads datagrams for the given time.
        std::vector<Received> collect(std::chrono::milliseconds duration)
        {
            std::vector<Received> out;
            const auto end = std::chrono::steady_clock::now() + duration;
            while (std::chrono::steady_clock::now() < end) {
                uint8_t buffer[4096];
                alignas(cmsghdr) char control[256];
                iovec vec{buffer, sizeof(buffer)};
                msghdr message{};
                message.msg_iov = &vec;
                message.msg_iovlen = 1;
                message.msg_control = control;
                message.msg_controllen = sizeof(control);
                const ssize_t n = ::recvmsg(_fd, &message, 0);
                if (n < 0) {
                    continue; // the receive timeout, to look at the clock again
                }
                Received r;
                r.payload.assign(buffer, buffer + n);
                for (cmsghdr* c = CMSG_FIRSTHDR(&message); c != nullptr; c = CMSG_NXTHDR(&message, c)) {
                    if (!_v6 && c->cmsg_level == IPPROTO_IP && c->cmsg_type == IP_TOS) {
                        r.marking = *reinterpret_cast<uint8_t*>(CMSG_DATA(c));
                    } else if (_v6 && c->cmsg_level == IPPROTO_IPV6 && c->cmsg_type == IPV6_TCLASS) {
                        int value = 0;
                        std::memcpy(&value, CMSG_DATA(c), sizeof(value));
                        r.marking = value;
                    }
                }
                out.push_back(std::move(r));
            }
            return out;
        }

    private:
        bool _v6;
        int _fd = -1;
    };

    /// Runs a Transmitter on its own io_context.
    struct Sender {
        boost::asio::io_context io;
        boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work{io.get_executor()};
        LibFlute::Transmitter tx;
        std::thread thread;

        Sender(const std::string& destination, short port, const std::optional<udp::endpoint>& tunnel)
            : tx(destination, port, tsi, 1400, 0, io, tunnel, LibFlute::FileDeliveryTable::FDT_NS_RFC3926, false)
        {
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

    std::shared_ptr<LibFlute::Transmitter::FileDescription> object(const char* location, std::vector<char>& data)
    {
        return std::make_shared<LibFlute::Transmitter::FileDescription>(location, data);
    }

    // The IPv4 header checksum of RFC 791 is valid when the one's complement sum over the header is all ones.
    bool ipv4_checksum_valid(const std::vector<uint8_t>& datagram)
    {
        uint32_t sum = 0;
        for (size_t i = 0; i < 20; i += 2) {
            sum += (static_cast<uint32_t>(datagram[i]) << 8) | datagram[i + 1];
        }
        while (sum >> 16) {
            sum = (sum & 0xFFFF) + (sum >> 16);
        }
        return sum == 0xFFFF;
    }

    // The Type-of-Service octet of the inner IPv4 header of a tunnel datagram, after checking that it is one.
    int inner_ipv4_marking(const std::vector<uint8_t>& datagram)
    {
        if (datagram.size() < 28 || datagram[0] != 0x45) {
            return -1;
        }
        EXPECT_TRUE(ipv4_checksum_valid(datagram)) << "the inner IPv4 header checksum does not hold after the marking";
        return datagram[1];
    }

    // The Traffic Class of the inner IPv6 header of a tunnel datagram: its high nibble is the low nibble of the first octet
    // and its low nibble the high nibble of the second. The Flow Label that follows is left at zero.
    int inner_ipv6_marking(const std::vector<uint8_t>& datagram)
    {
        if (datagram.size() < 48 || (datagram[0] >> 4) != 6) {
            return -1;
        }
        EXPECT_EQ(datagram[1] & 0x0F, 0) << "the Flow Label was touched";
        EXPECT_EQ(datagram[2], 0);
        EXPECT_EQ(datagram[3], 0);
        return ((datagram[0] & 0x0F) << 4) | (datagram[1] >> 4);
    }

    constexpr int ef = 0xB8; // the DSCP 46 in the Type-of-Service octet
} // namespace

TEST(TrafficClassTest_9172573cfbe5, TheDatagramsSentToTheDestinationCarryTheDscpOnIpv4)
{
    MarkedSocket socket(false, 24100);
    Sender sender("127.0.0.1", 24100, std::nullopt);
    sender.tx.traffic_class(ef);
    std::vector<char> data(3000, 'a');
    sender.tx.send(object("http://example.invalid/a.bin", data));
    sender.run();

    const auto datagrams = socket.collect(1500ms);
    ASSERT_GE(datagrams.size(), 3U);
    for (const auto& d : datagrams) {
        EXPECT_EQ(d.marking, ef) << "a datagram of the session left without the DSCP";
    }
}

TEST(TrafficClassTest_9172573cfbe5, TheDatagramsSentToTheDestinationCarryTheDscpOnIpv6)
{
    MarkedSocket socket(true, 24110);
    Sender sender("::1", 24110, std::nullopt);
    sender.tx.traffic_class(ef);
    std::vector<char> data(3000, 'a');
    sender.tx.send(object("http://example.invalid/a.bin", data));
    sender.run();

    const auto datagrams = socket.collect(1500ms);
    ASSERT_GE(datagrams.size(), 3U);
    for (const auto& d : datagrams) {
        EXPECT_EQ(d.marking, ef) << "a datagram of the session left without the DSCP";
    }
}

TEST(TrafficClassTest_9172573cfbe5, TheOuterAndTheInnerHeaderOfAnIpv4TunnelCarryTheDscp)
{
    MarkedSocket socket(false, 24120);
    Sender sender("239.255.4.1", 24121, udp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 24120));
    sender.tx.traffic_class(ef);
    std::vector<char> data(3000, 'a');
    sender.tx.send(object("http://example.invalid/a.bin", data));
    sender.run();

    const auto datagrams = socket.collect(1500ms);
    ASSERT_GE(datagrams.size(), 3U);
    for (const auto& d : datagrams) {
        EXPECT_EQ(d.marking, ef) << "the outer datagram of the tunnel left without the DSCP";
        EXPECT_EQ(inner_ipv4_marking(d.payload), ef) << "the inner IPv4 header does not carry the DSCP";
    }
}

TEST(TrafficClassTest_9172573cfbe5, TheOuterAndTheInnerHeaderOfAnIpv6TunnelCarryTheDscp)
{
    MarkedSocket socket(true, 24130);
    Sender sender("ff0e::4:1", 24131, udp::endpoint(boost::asio::ip::make_address("::1"), 24130));
    sender.tx.traffic_class(ef);
    std::vector<char> data(3000, 'a');
    sender.tx.send(object("http://example.invalid/a.bin", data));
    sender.run();

    const auto datagrams = socket.collect(1500ms);
    ASSERT_GE(datagrams.size(), 3U);
    for (const auto& d : datagrams) {
        EXPECT_EQ(d.marking, ef) << "the outer datagram of the tunnel left without the DSCP";
        EXPECT_EQ(inner_ipv6_marking(d.payload), ef) << "the inner IPv6 header does not carry the DSCP";
    }
}

TEST(TrafficClassTest_9172573cfbe5, TheEndOfSessionPacketOfATunnelCarriesTheDscpToo)
{
    MarkedSocket socket(false, 24140);
    Sender sender("239.255.4.2", 24141, udp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 24140));
    sender.tx.traffic_class(ef);
    sender.run();
    // Nothing is queued: the packet that signals the end of the session is sent on its own.
    sender.tx.close_session();

    const auto datagrams = socket.collect(800ms);
    ASSERT_FALSE(datagrams.empty());
    bool close_packet = false;
    for (const auto& d : datagrams) {
        EXPECT_EQ(d.marking, ef);
        EXPECT_EQ(inner_ipv4_marking(d.payload), ef);
        // 20 octets of IPv4 header and 8 of UDP header, then the ALC header with the Close Session flag and no payload: far
        // shorter than a packet that carries a symbol.
        close_packet = close_packet || d.payload.size() < 28 + 24;
    }
    EXPECT_TRUE(close_packet) << "no packet without a payload was seen";
}

TEST(TrafficClassTest_9172573cfbe5, TheTwoEcnBitsAreOutsideTheMaskAndAreSentAsZero)
{
    MarkedSocket socket(false, 24150);
    Sender sender("239.255.4.3", 24151, udp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 24150));
    // The DSCP 46 with the ECN field of Congestion Experienced: the mask of the marking is 0xFC.
    sender.tx.traffic_class(0xBB);
    EXPECT_EQ(sender.tx.traffic_class(), ef);
    std::vector<char> data(3000, 'a');
    sender.tx.send(object("http://example.invalid/a.bin", data));
    sender.run();

    const auto datagrams = socket.collect(1500ms);
    ASSERT_GE(datagrams.size(), 3U);
    for (const auto& d : datagrams) {
        EXPECT_EQ(d.marking, ef);
        EXPECT_EQ(inner_ipv4_marking(d.payload), ef);
    }
}

TEST(TrafficClassTest_9172573cfbe5, NothingIsMarkedUntilAMarkingIsSetAndAChangeAppliesToWhatIsSentAfterwards)
{
    MarkedSocket socket(false, 24160);
    Sender sender("127.0.0.1", 24160, std::nullopt);
    EXPECT_EQ(sender.tx.traffic_class(), 0);
    std::vector<char> first(3000, 'a'), second(3000, 'b');
    sender.tx.send(object("http://example.invalid/first.bin", first));
    sender.run();

    const auto before = socket.collect(1200ms);
    ASSERT_GE(before.size(), 3U);
    for (const auto& d : before) {
        EXPECT_EQ(d.marking, 0) << "a datagram was marked although no marking was set";
    }

    sender.tx.traffic_class(ef);
    sender.tx.send(object("http://example.invalid/second.bin", second));
    const auto after = socket.collect(1500ms);
    ASSERT_GE(after.size(), 3U);
    for (const auto& d : after) {
        EXPECT_EQ(d.marking, ef) << "a datagram sent after the marking was set left without it";
    }
}
