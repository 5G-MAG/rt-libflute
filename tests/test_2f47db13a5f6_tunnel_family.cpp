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
// The tunnel endpoint of a Transmitter and the multicast group it encapsulates are addressed independently: the outer datagram goes
// to the endpoint on a socket of the endpoint's address family, and the inner datagram is of the group's. Case 2f47db13a5f6 of board
// card 637 (MBS User Services: Distribution Session control in the MBSTF), library part: the socket used to follow the family of the
// group, so an IPv6 tunnel endpoint served an IPv6 group only, and an IPv4 tunnel endpoint an IPv4 group only.
//
// TS 29.581 V19.3.0 Table 6.1.6.2.4-1: “The tunnel endpoint address of the MB-UPF that supports this MBS Distribution Session at reference point Nmb9 or the tunnel endpoint address of the MBMS-GW at reference point SGi-mb.”
// TS 29.571 V19.8.0 Table 5.2.4.22-1: “At least one of these IEs shall be present.”
//
// The tunnel endpoints are loopback sockets that read what the Transmitter sends and, for the checks on the marking, the
// Type-of-Service or Traffic Class that arrived with it. The inner headers are read from the payload of the outer datagram.

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <boost/asio.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

#include "File.h"
#include "Transmitter.h"

namespace
{
    using namespace std::chrono_literals;
    using boost::asio::ip::udp;

    constexpr uint64_t tsi = 331;
    constexpr unsigned short mtu = 1400;
    constexpr int ef = 0xB8; // the DSCP 46 in the Type-of-Service octet

    const std::string v4_group = "239.255.33.1";
    const std::string v4_source = "192.0.2.33";
    const std::string v6_group = "ff3e::33:1";
    const std::string v6_source = "fd00::33";
    // A source that can be bound where there is no tunnel, which the sender of the next tests needs while it is not tunnelled.
    const std::string local_source = "127.0.0.1";

    /// One datagram as received: the Type-of-Service or Traffic Class that arrived with it and its payload.
    struct Received {
        int marking = -1; ///< -1 when the kernel reported none
        std::vector<uint8_t> payload;
    };

    /// A loopback UDP socket of one family that reports the Type-of-Service or Traffic Class of each datagram.
    class TunnelEnd {
    public:
        TunnelEnd(bool v6, uint16_t port) : _v6(v6)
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

        ~TunnelEnd() { ::close(_fd); }

        udp::endpoint endpoint(uint16_t port) const
        {
            return udp::endpoint(boost::asio::ip::make_address(_v6 ? "::1" : "127.0.0.1"), port);
        }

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

        Sender(const std::string& group, short port, const std::optional<udp::endpoint>& tunnel,
               const std::optional<std::string>& source)
            : tx(group, port, tsi, mtu, 0, io, tunnel, LibFlute::FileDeliveryTable::FDT_NS_RFC3926, false, source)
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

    void queue_object(LibFlute::Transmitter& tx, const char* location, std::vector<char>& data)
    {
        tx.send(std::make_shared<LibFlute::Transmitter::FileDescription>(location, data));
    }

    // The one's complement sum of RFC 1071 over the given octets, added to the sum so far.
    uint32_t add_words(uint32_t sum, const uint8_t* data, size_t length)
    {
        for (size_t i = 0; i + 1 < length; i += 2) {
            sum += (static_cast<uint32_t>(data[i]) << 8) | data[i + 1];
        }
        if (length % 2) {
            sum += static_cast<uint32_t>(data[length - 1]) << 8;
        }
        return sum;
    }

    bool sums_to_all_ones(uint32_t sum)
    {
        while (sum >> 16) {
            sum = (sum & 0xFFFF) + (sum >> 16);
        }
        return sum == 0xFFFF;
    }

    /// What is read from the inner datagram of a tunnel datagram.
    struct Inner {
        int version = 0;
        std::vector<uint8_t> source;      ///< 4 or 16 octets
        std::vector<uint8_t> destination; ///< 4 or 16 octets
        uint16_t destination_port = 0;
        bool checksums_hold = false;      ///< the IPv4 header checksum, where there is one, and the UDP checksum
        size_t header_length = 0;         ///< the inner IP header and the UDP header
    };

    Inner read_inner(const std::vector<uint8_t>& datagram)
    {
        Inner inner;
        if (datagram.empty()) {
            return inner;
        }
        inner.version = datagram[0] >> 4;
        const uint8_t* udp_header = nullptr;
        uint32_t pseudo = 0;
        size_t udp_length = 0;
        if (inner.version == 4 && datagram.size() >= 28) {
            inner.header_length = 28;
            inner.source.assign(datagram.begin() + 12, datagram.begin() + 16);
            inner.destination.assign(datagram.begin() + 16, datagram.begin() + 20);
            udp_header = datagram.data() + 20;
            udp_length = (static_cast<size_t>(udp_header[4]) << 8) | udp_header[5];
            pseudo = add_words(0, datagram.data() + 12, 8) + 17 + udp_length;
            inner.checksums_hold = sums_to_all_ones(add_words(0, datagram.data(), 20));
        } else if (inner.version == 6 && datagram.size() >= 48) {
            inner.header_length = 48;
            inner.source.assign(datagram.begin() + 8, datagram.begin() + 24);
            inner.destination.assign(datagram.begin() + 24, datagram.begin() + 40);
            udp_header = datagram.data() + 40;
            udp_length = (static_cast<size_t>(udp_header[4]) << 8) | udp_header[5];
            pseudo = add_words(0, datagram.data() + 8, 32) + static_cast<uint32_t>(udp_length) + 17;
            inner.checksums_hold = true;
        } else {
            return inner;
        }
        inner.destination_port = static_cast<uint16_t>((udp_header[2] << 8) | udp_header[3]);
        inner.checksums_hold = inner.checksums_hold && udp_length >= 8 && inner.header_length + (udp_length - 8) == datagram.size() &&
                               sums_to_all_ones(add_words(pseudo, udp_header, udp_length));
        return inner;
    }

    std::vector<uint8_t> address_octets(const std::string& text)
    {
        const auto address = boost::asio::ip::make_address(text);
        if (address.is_v6()) {
            const auto bytes = address.to_v6().to_bytes();
            return std::vector<uint8_t>(bytes.begin(), bytes.end());
        }
        const auto bytes = address.to_v4().to_bytes();
        return std::vector<uint8_t>(bytes.begin(), bytes.end());
    }

    // The checks that apply to every datagram of a tunnel: the inner datagram is of the family of the group, carries the group as its
    // destination and the configured source as its source, is intact, and the outer datagram fits the path.
    void expect_inner_datagrams(const std::vector<Received>& datagrams, int version, const std::string& group_address,
                                const std::string& source_address, uint16_t group_port, size_t outer_headers, size_t minimum = 3)
    {
        ASSERT_GE(datagrams.size(), minimum) << "the object did not arrive through the tunnel endpoint";
        for (const auto& d : datagrams) {
            const Inner inner = read_inner(d.payload);
            EXPECT_EQ(inner.version, version) << "the inner datagram is not of the family of the group";
            EXPECT_EQ(inner.destination, address_octets(group_address));
            EXPECT_EQ(inner.source, address_octets(source_address));
            EXPECT_EQ(inner.destination_port, group_port);
            EXPECT_TRUE(inner.checksums_hold) << "an inner checksum or length does not hold";
            // The packets are sized for the path: the outer IP and UDP headers and the payload have to fit the MTU.
            EXPECT_LE(d.payload.size() + outer_headers, mtu) << "the outer datagram is larger than the path allows";
        }
    }
} // namespace

TEST(TunnelFamilyTest_2f47db13a5f6, AnIpv4GroupIsSentThroughAnIpv6TunnelEndpoint)
{
    TunnelEnd end(true, 24200);
    Sender sender(v4_group, 24201, end.endpoint(24200), v4_source);
    std::vector<char> data(3000, 'a');
    queue_object(sender.tx, "http://example.invalid/a.bin", data);
    sender.run();

    // The outer headers are those of IPv6 and UDP, 48 octets, and the inner ones those of IPv4 and UDP.
    expect_inner_datagrams(end.collect(1500ms), 4, v4_group, v4_source, 24201, 48);
}

TEST(TunnelFamilyTest_2f47db13a5f6, AnIpv6GroupIsSentThroughAnIpv4TunnelEndpoint)
{
    TunnelEnd end(false, 24210);
    Sender sender(v6_group, 24211, end.endpoint(24210), v6_source);
    std::vector<char> data(3000, 'a');
    queue_object(sender.tx, "http://example.invalid/a.bin", data);
    sender.run();

    // The outer headers are those of IPv4 and UDP, 28 octets, and the inner ones those of IPv6 and UDP.
    expect_inner_datagrams(end.collect(1500ms), 6, v6_group, v6_source, 24211, 28);
}

namespace
{
    // The size of the largest outer datagram payload that a sender of the group sends through a tunnel endpoint of the family and port.
    size_t largest_outer_payload(const std::string& group_address, short group_port, const std::string& source_address, bool v6_tunnel,
                                 uint16_t tunnel_port)
    {
        TunnelEnd end(v6_tunnel, tunnel_port);
        Sender sender(group_address, group_port, end.endpoint(tunnel_port), source_address);
        std::vector<char> data(6000, 'a');
        queue_object(sender.tx, "http://example.invalid/a.bin", data);
        sender.run();
        size_t largest = 0;
        for (const auto& d : end.collect(1000ms)) {
            largest = std::max(largest, d.payload.size());
        }
        return largest;
    }
} // namespace

TEST(TunnelFamilyTest_2f47db13a5f6, ThePacketsAreSizedForTheOuterHeaderOfTheTunnelEndpointAndTheInnerHeaderOfTheGroup)
{
    // The outer IPv6 header is 20 octets longer than the outer IPv4 header, so what a packet may carry is that much shorter through an
    // IPv6 tunnel endpoint, whichever the family of the group is.
    const size_t v6_group_v4_tunnel = largest_outer_payload(v6_group, 24311, v6_source, false, 24310);
    const size_t v6_group_v6_tunnel = largest_outer_payload(v6_group, 24321, v6_source, true, 24320);
    const size_t v4_group_v4_tunnel = largest_outer_payload(v4_group, 24331, v4_source, false, 24330);
    const size_t v4_group_v6_tunnel = largest_outer_payload(v4_group, 24341, v4_source, true, 24340);
    ASSERT_GT(v6_group_v6_tunnel, 0U);
    ASSERT_GT(v4_group_v6_tunnel, 0U);
    EXPECT_EQ(v6_group_v4_tunnel, v6_group_v6_tunnel + 20);
    EXPECT_EQ(v4_group_v4_tunnel, v4_group_v6_tunnel + 20);
    // The inner header of the group is 20 octets longer for IPv6 than for IPv4 and leaves that much less for the packet, so what is
    // left of the datagram, the inner headers included, is the same for both groups.
    EXPECT_EQ(v6_group_v4_tunnel, v4_group_v4_tunnel);
    EXPECT_EQ(v6_group_v6_tunnel, v4_group_v6_tunnel);
}

TEST(TunnelFamilyTest_2f47db13a5f6, TheEndOfSessionPacketFollowsTheTunnelEndpointToo)
{
    TunnelEnd end(true, 24220);
    Sender sender(v4_group, 24221, end.endpoint(24220), v4_source);
    sender.run();
    // Nothing is queued: the packet that signals the end of the session is sent on its own.
    sender.tx.close_session();

    const auto datagrams = end.collect(800ms);
    ASSERT_FALSE(datagrams.empty()) << "the end of session packet did not arrive through the tunnel endpoint";
    const Inner inner = read_inner(datagrams.front().payload);
    EXPECT_EQ(inner.version, 4);
    EXPECT_TRUE(inner.checksums_hold);
}

TEST(TunnelFamilyTest_2f47db13a5f6, AnEncapsulatedSourceOfTheOtherFamilyThanTheGroupIsRefused)
{
    // Without a source address of its own the inner datagram would take the address the outer one leaves from, which is of the
    // family of the tunnel endpoint and cannot be the source of a datagram to the group.
    boost::asio::io_context io;
    EXPECT_THROW(LibFlute::Transmitter(v4_group, 24231, tsi, mtu, 0, io, udp::endpoint(boost::asio::ip::make_address("::1"), 24230),
                                       LibFlute::FileDeliveryTable::FDT_NS_RFC3926, false),
                 std::runtime_error);
    EXPECT_THROW(LibFlute::Transmitter(v6_group, 24241, tsi, mtu, 0, io, udp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 24240),
                                       LibFlute::FileDeliveryTable::FDT_NS_RFC3926, false),
                 std::runtime_error);
}

TEST(TunnelFamilyTest_2f47db13a5f6, ATunnelEndpointOfTheFamilyOfTheGroupNeedsNoSourceAddress)
{
    // The inner source is then the address the outer datagram leaves from, as it was.
    TunnelEnd end(false, 24250);
    Sender sender(v4_group, 24251, end.endpoint(24250), std::nullopt);
    std::vector<char> data(3000, 'a');
    queue_object(sender.tx, "http://example.invalid/a.bin", data);
    sender.run();

    const auto datagrams = end.collect(1500ms);
    ASSERT_GE(datagrams.size(), 3U);
    for (const auto& d : datagrams) {
        const Inner inner = read_inner(d.payload);
        EXPECT_EQ(inner.version, 4);
        EXPECT_EQ(inner.source, address_octets("127.0.0.1"));
        EXPECT_TRUE(inner.checksums_hold);
    }
}

TEST(TunnelFamilyTest_2f47db13a5f6, ATunnelEndpointOfTheOtherFamilyAddedWhileRunningIsServed)
{
    TunnelEnd v4_end(false, 24260);
    TunnelEnd v6_end(true, 24270);
    // Sent to the group's own address and port, here on loopback, until the tunnel endpoint is set.
    Sender sender("127.0.0.1", 24260, std::nullopt, local_source);
    sender.tx.traffic_class(ef);
    // The objects are of one symbol: a change of the tunnel endpoint changes the room in a packet, and a symbol of an object queued before it
    // is the size of the packet that was then.
    std::vector<char> first(500, 'a'), second(500, 'b');
    queue_object(sender.tx, "http://example.invalid/first.bin", first);
    sender.run();

    const auto before = v4_end.collect(1200ms);
    ASSERT_GE(before.size(), 2U) << "the object was not sent to the group's own address before the tunnel endpoint was set";
    EXPECT_EQ(before.front().marking, ef);

    // The marking of the session stays on what is sent through the other family's socket.
    sender.tx.udp_tunnel_address(v6_end.endpoint(24270));
    queue_object(sender.tx, "http://example.invalid/second.bin", second);
    const auto after = v6_end.collect(1500ms);
    expect_inner_datagrams(after, 4, "127.0.0.1", local_source, 24260, 48, 2);
    for (const auto& d : after) {
        EXPECT_EQ(d.marking, ef) << "the outer datagram of the tunnel left without the marking of the session";
    }
}

TEST(TunnelFamilyTest_2f47db13a5f6, ATunnelEndpointChangedToTheOtherFamilyWhileRunningIsServed)
{
    TunnelEnd v4_end(false, 24280);
    TunnelEnd v6_end(true, 24290);
    Sender sender(v6_group, 24291, v4_end.endpoint(24280), v6_source);
    // The objects are of one symbol, as in the test above.
    std::vector<char> first(500, 'a'), second(500, 'b');
    queue_object(sender.tx, "http://example.invalid/first.bin", first);
    sender.run();
    expect_inner_datagrams(v4_end.collect(1200ms), 6, v6_group, v6_source, 24291, 28, 2);

    sender.tx.udp_tunnel_address(v6_end.endpoint(24290));
    queue_object(sender.tx, "http://example.invalid/second.bin", second);
    expect_inner_datagrams(v6_end.collect(1500ms), 6, v6_group, v6_source, 24291, 48, 2);
}

TEST(TunnelFamilyTest_2f47db13a5f6, ATunnelEndpointOfTheOtherFamilyIsRefusedWhenThereIsNoSourceToEncapsulateWith)
{
    boost::asio::io_context io;
    LibFlute::Transmitter tx(v4_group, 24301, tsi, mtu, 0, io, std::nullopt, LibFlute::FileDeliveryTable::FDT_NS_RFC3926, false);
    EXPECT_THROW(tx.udp_tunnel_address(udp::endpoint(boost::asio::ip::make_address("::1"), 24300)), std::runtime_error);
    EXPECT_FALSE(tx.udp_tunnel_address().has_value()) << "a refused tunnel endpoint was taken all the same";
    tx.source_address(boost::asio::ip::make_address(local_source));
    EXPECT_NO_THROW(tx.udp_tunnel_address(udp::endpoint(boost::asio::ip::make_address("::1"), 24300)));
    EXPECT_TRUE(tx.udp_tunnel_address().has_value());
    // With the tunnel endpoint of the other family in use the source of the encapsulated datagrams cannot be taken away.
    EXPECT_THROW(tx.source_address(std::optional<boost::asio::ip::address>()), std::runtime_error);
    EXPECT_TRUE(tx.source_address().has_value());
}
