// libflute - FLUTE/ALC library
//
// Copyright (C) 2021 Klaus Kühnhammer (Österreichische Rundfunksender GmbH & Co KG)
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
#include <chrono>
#include "Receiver.h"
#include "AlcPacket.h"
#include <cerrno>
#include <cstring>
#include <iostream>
#include <string>
#include <netinet/in.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <arpa/inet.h>
#include "spdlog/spdlog.h"
#include "IpSec.h"
#include "WallClock.h"

namespace {
  // Runs a function when the scope it is declared in is left, by a return or by an exception.
  template <typename F>
  class AtScopeExit {
    public:
      explicit AtScopeExit(F function) : _function(std::move(function)) {}
      AtScopeExit(const AtScopeExit&) = delete;
      AtScopeExit& operator=(const AtScopeExit&) = delete;
      ~AtScopeExit() { _function(); }
    private:
      F _function;
  };

  // IPv6 multicast join (both plain join_group() and MCAST_JOIN_SOURCE_GROUP)
  // identifies the local interface by OS index, unlike IPv4's by-address
  // ip_mreq[_source]/join_group(v4,v4) -- so restoring v6 support alongside
  // the v4-specific-interface-join fix below needs a way to turn the same
  // `iface` address string callers already pass into an interface index.
  // Returns 0 (the kernel's "let it choose" value) if iface_address is
  // empty/unspecified for its family or doesn't match any local interface.
  unsigned int resolve_iface_index(const std::string& iface_address) {
    if (iface_address.empty() || iface_address == "0.0.0.0" || iface_address == "::") {
      return 0;
    }
    struct ifaddrs* ifaddr = nullptr;
    if (getifaddrs(&ifaddr) != 0) {
      return 0;
    }
    unsigned int result = 0;
    for (auto* ifa = ifaddr; ifa != nullptr; ifa = ifa->ifa_next) {
      if (!ifa->ifa_addr) continue;
      char host[INET6_ADDRSTRLEN] = {};
      if (ifa->ifa_addr->sa_family == AF_INET6) {
        auto* sin6 = reinterpret_cast<struct sockaddr_in6*>(ifa->ifa_addr);
        if (inet_ntop(AF_INET6, &sin6->sin6_addr, host, sizeof(host)) && iface_address == host) {
          result = if_nametoindex(ifa->ifa_name);
          break;
        }
      } else if (ifa->ifa_addr->sa_family == AF_INET) {
        auto* sin = reinterpret_cast<struct sockaddr_in*>(ifa->ifa_addr);
        if (inet_ntop(AF_INET, &sin->sin_addr, host, sizeof(host)) && iface_address == host) {
          result = if_nametoindex(ifa->ifa_name);
          break;
        }
      }
    }
    freeifaddrs(ifaddr);
    return result;
  }
}

LibFlute::Receiver::Receiver ( const std::string& iface, const std::string& address,
    short port, uint64_t tsi,
    boost::asio::io_context& io_context,
    const std::string& source_address,
    const std::optional<boost::asio::ip::udp::endpoint>& tunnel_address,
    const std::optional<boost::asio::ip::address>& tunnel_source,
    const std::optional<packet_modifier_t>& packet_modifier)
    : _socket(io_context)
    , _tunnel_source(tunnel_source)
    , _packet_modifier(packet_modifier.value_or(nullptr))
    , _tunnel_data(max_length)
    , _tsi(tsi)
    , _mcast_address(address)
    , _mcast_port(static_cast<unsigned short>(port))
    , _fdt_expiry_timer(io_context)
{
    // Restored alongside the ANY-bind/specific-interface-join fixes below:
    // an earlier version of those fixes made this whole constructor IPv4
    // only, where the original code let Boost pick v4 vs v6 based on the
    // address types passed in. `address`'s family (not `iface`'s -- iface
    // can legitimately be "0.0.0.0"/"::"/empty, meaning "any") is the
    // authoritative signal for which family this session actually uses.
    auto mcast_address = boost::asio::ip::make_address(address);
    bool is_v6 = mcast_address.is_v6();

    // Bind to ANY, not the specific interface address: incoming multicast
    // packets are addressed to the group, not to a particular unicast
    // interface address, so binding to that unicast address is non-standard
    // - and in practice it also breaks epoll-based readiness notification
    // for this socket (confirmed directly: async_receive_from never
    // completes when bound to a specific interface address, even though the
    // data really does arrive and a plain synchronous recv() picks it up;
    // binding to ANY fixes it). `iface` is still used below to select which
    // interface's multicast membership to join.
    boost::asio::ip::udp::endpoint listen_endpoint(
        is_v6 ? boost::asio::ip::address(boost::asio::ip::address_v6::any())
              : boost::asio::ip::address(boost::asio::ip::address_v4::any()),
        port);
    _socket.open(listen_endpoint.protocol());
    _socket.set_option(boost::asio::ip::multicast::enable_loopback(true));
    _socket.set_option(boost::asio::ip::udp::socket::reuse_address(true));
    _socket.set_option(boost::asio::socket_base::receive_buffer_size(16*1024*1024));
    _socket.bind(listen_endpoint);

    if (!source_address.empty()) {
      _expected_source = boost::asio::ip::make_address(source_address);
    }

    if (!source_address.empty()) {
      // Source-specific multicast (SSM, RFC 4607): admits only packets from source_address,
      // as indicated by an SDP a=source-filter line (RFC 4570; TS 26.517 cl.6.2.2.3's own
      // examples use this for FLUTE sessions). boost::asio has no portable SSM join, so this
      // goes straight to the socket options Linux (and most other stacks) actually define --
      // IPv4's ip_mreq_source/IP_ADD_SOURCE_MEMBERSHIP identifies the interface by address;
      // IPv6's group_source_req/MCAST_JOIN_SOURCE_GROUP identifies it by index instead
      // (see resolve_iface_index() above), which is why the two branches build genuinely
      // different structures rather than sharing one.
      if (is_v6) {
        struct group_source_req gsr{};
        gsr.gsr_interface = resolve_iface_index(iface);

        struct sockaddr_in6 grp{};
        grp.sin6_family = AF_INET6;
        auto mcast_bytes = mcast_address.to_v6().to_bytes();
        std::memcpy(&grp.sin6_addr, mcast_bytes.data(), mcast_bytes.size());
        std::memcpy(&gsr.gsr_group, &grp, sizeof(grp));

        struct sockaddr_in6 src{};
        src.sin6_family = AF_INET6;
        auto src_bytes = boost::asio::ip::make_address(source_address).to_v6().to_bytes();
        std::memcpy(&src.sin6_addr, src_bytes.data(), src_bytes.size());
        std::memcpy(&gsr.gsr_source, &src, sizeof(src));

        if (setsockopt(_socket.native_handle(), IPPROTO_IPV6, MCAST_JOIN_SOURCE_GROUP,
                        &gsr, sizeof(gsr)) != 0) {
          spdlog::error("Receiver: MCAST_JOIN_SOURCE_GROUP for {} from {} failed: {}", address,
                        source_address, strerror(errno));
        } else {
          spdlog::info("Receiver: joined SSM {} from source {} on iface {}", address,
                       source_address, iface);
        }
      } else {
        struct ip_mreq_source mreq_source{};
        auto mcast_bytes = mcast_address.to_v4().to_bytes();
        auto src_bytes = boost::asio::ip::make_address(source_address).to_v4().to_bytes();
        auto iface_bytes = boost::asio::ip::make_address(iface).to_v4().to_bytes();
        std::memcpy(&mreq_source.imr_multiaddr, mcast_bytes.data(), mcast_bytes.size());
        std::memcpy(&mreq_source.imr_sourceaddr, src_bytes.data(), src_bytes.size());
        std::memcpy(&mreq_source.imr_interface, iface_bytes.data(), iface_bytes.size());

        if (setsockopt(_socket.native_handle(), IPPROTO_IP, IP_ADD_SOURCE_MEMBERSHIP,
                        &mreq_source, sizeof(mreq_source)) != 0) {
          spdlog::error("Receiver: IP_ADD_SOURCE_MEMBERSHIP for {} from {} failed: {}", address,
                        source_address, strerror(errno));
        } else {
          spdlog::info("Receiver: joined SSM {} from source {} on iface {}", address,
                       source_address, iface);
        }
      }
    } else if (is_v6) {
      // Plain (any-source) multicast join, IPv6: join_group(address_v6, interface_index) --
      // a different overload shape than IPv4's join_group(address_v4, address_v4) below,
      // since v6 identifies the interface by index (see resolve_iface_index()).
      _socket.set_option(
          boost::asio::ip::multicast::join_group(
            mcast_address.to_v6(), resolve_iface_index(iface)));
    } else {
      // Join the multicast group on the specific interface passed in - the
      // single-address join_group() overload ignores `iface` entirely and
      // joins via whatever interface the system considers the default route
      // for the group, which silently breaks reception when the content
      // actually arrives on a non-default interface (e.g. the modem's own
      // TUN device rather than a physical NIC).
      _socket.set_option(
          boost::asio::ip::multicast::join_group(
            mcast_address.to_v4(),
            boost::asio::ip::make_address(iface).to_v4()));
    }

    arm_receive();

    // https://github.com/5G-MAG/rt-libflute/issues/66 -- see packet_modifier_t's comment
    // for the full rationale. This is deliberately IN ADDITION to the multicast join above,
    // not instead of it: a Receiver has no way to know in advance whether local multicast
    // delivery will actually work on a given deployment's path, so both are always armed and
    // whichever one actually receives something feeds the same session state.
    if (tunnel_address && !_packet_modifier && !_tunnel_source) {
      /* Datagrams taken as ALC/LCT packets as they are, from anyone: RFC 3450 clause 4.5 has the receiver verify
         the sender address together with the TSI, and with neither a tunnel_source nor a packet_modifier to
         say who may send them, nothing here could. So the tunnel is not enabled, and tunnel_active() says
         so; multicast reception goes on. */
      spdlog::error("Receiver: tunnel reception on {}:{} not enabled: without a packet_modifier the datagrams are taken "
                    "as ALC/LCT packets as they are, which needs a tunnel_source to say who may send them",
                    tunnel_address->address().to_string(), tunnel_address->port());
    } else if (tunnel_address) {
      /* A tunnel socket that cannot be set up does not take the multicast path down with it:
         the error is logged and the Receiver goes on with multicast reception only. */
      boost::system::error_code ec;
      auto sock = std::make_unique<boost::asio::ip::udp::socket>(io_context);
      sock->open(tunnel_address->protocol(), ec);
      if (!ec) sock->set_option(boost::asio::ip::udp::socket::reuse_address(true), ec);
      if (!ec) sock->set_option(boost::asio::socket_base::receive_buffer_size(16*1024*1024), ec);
      if (!ec) sock->bind(*tunnel_address, ec);
      if (ec) {
        spdlog::error("Receiver: tunnel reception on {}:{} disabled, the socket could not be set up: {}",
                      tunnel_address->address().to_string(), tunnel_address->port(), ec.message());
      } else {
        _tunnel_socket = std::move(sock);
        spdlog::info("Receiver: listening for tunnelled datagrams on {}:{}{}",
                     tunnel_address->address().to_string(), tunnel_address->port(),
                     _packet_modifier ? "" : ", taken as ALC/LCT packets as they are (no packet_modifier)");
        arm_tunnel_receive();
      }
    }
}

LibFlute::Receiver::~Receiver()
{
  *_alive = false;
}

auto LibFlute::Receiver::arm_receive() -> void
{
  auto alive = _alive;
  _socket.async_receive_from(
      boost::asio::buffer(_data, max_length), _sender_endpoint,
      [this, alive](const boost::system::error_code& error, size_t bytes_recvd) {
        if (!*alive) return;
        handle_receive_from(error, bytes_recvd);
      });
}

namespace {
  /** Current time on the NTP epoch, matching the base the FDT's Expires attribute uses. Read from the wallclock the
      application installed, which is the host clock unless it says otherwise (see WallClock).
      Basis: 3GPP TS 26.502 V19.6.0, clause 4.2.7. */
  auto ntp_seconds_now() -> uint64_t
  {
    return LibFlute::WallClock::ntp_seconds_now();
  }
}

auto LibFlute::Receiver::arm_tunnel_receive() -> void
{
  auto alive = _alive;
  _tunnel_data.resize(max_length);
  _tunnel_socket->async_receive_from(
      boost::asio::buffer(_tunnel_data), _tunnel_sender_endpoint,
      [this, alive](const boost::system::error_code& error, size_t bytes_recvd) {
        if (!*alive) return;
        handle_tunnel_receive_from(error, bytes_recvd);
      });
}

auto LibFlute::Receiver::arm_fdt_expiry_timer(uint32_t fdt_instance_id, uint64_t expires) -> void
{
  const uint64_t generation = ++_fdt_expiry_generation;
  if (expires == 0) {
    /* FileDeliveryTable::expired() takes 0 as "does not expire". */
    _fdt_expiry_timer.cancel();
    _fdt_expiry_pending = false;
    return;
  }
  _fdt_expiry_pending = true;
  _fdt_expiry_instance_id = fdt_instance_id;
  _fdt_expiry_value = expires;
  /* The instance may be used through the second of its Expires (expired() is "now > Expires"), so the wait ends one
     second after it. The wait is cut at one day and taken up again when it ends early: a wait taken from the sender's
     value as it stands would overflow the clock arithmetic for a value that far ahead. */
  constexpr uint64_t longest_wait = 24 * 3600;
  const uint64_t now = ntp_seconds_now();
  const uint64_t remaining = expires >= now ? expires - now + 1 : 0;
  _fdt_expiry_timer.expires_after(std::chrono::seconds(std::min(remaining, longest_wait)));
  auto alive = _alive;
  _fdt_expiry_timer.async_wait(
      [this, alive, generation, fdt_instance_id, expires](const boost::system::error_code& error) {
        if (!*alive || error) return;
        on_fdt_expiry_timer(generation, fdt_instance_id, expires);
      });
}

auto LibFlute::Receiver::on_fdt_expiry_timer(uint64_t generation, uint32_t fdt_instance_id, uint64_t expires) -> void
{
  fdt_expiry_callback_t callback;
  {
    const std::lock_guard<std::mutex> lock(_files_mutex);
    /* A newer instance was accepted after this wait was queued, or the receiver was stopped. */
    if (generation != _fdt_expiry_generation || !_running) return;
    if (ntp_seconds_now() <= expires) {
      arm_fdt_expiry_timer(fdt_instance_id, expires);
      return;
    }
    /* A packet that arrived after the Expires has already reported it. */
    if (!_fdt_expiry_pending) return;
    _fdt_expiry_pending = false;
    callback = _fdt_expiry_cb;
  }
  /* Outside the lock: the callback may call back into the Receiver. */
  if (callback) {
    callback(fdt_instance_id, expires);
  }
}

auto LibFlute::Receiver::report_fdt_expiry_if_due() -> void
{
  fdt_expiry_callback_t callback;
  uint32_t fdt_instance_id = 0;
  uint64_t expires = 0;
  {
    const std::lock_guard<std::mutex> lock(_files_mutex);
    if (!_running || !_fdt_expiry_pending || ntp_seconds_now() <= _fdt_expiry_value) return;
    _fdt_expiry_pending = false;
    callback = _fdt_expiry_cb;
    fdt_instance_id = _fdt_expiry_instance_id;
    expires = _fdt_expiry_value;
  }
  /* Outside the lock: the callback may call back into the Receiver. */
  if (callback) {
    callback(fdt_instance_id, expires);
  }
}

auto LibFlute::Receiver::handle_tunnel_receive_from(const boost::system::error_code& error,
    size_t bytes_recvd) -> void
{
  if (!_running) return;

  if (!error)
  {
    if (_tunnel_source && _tunnel_sender_endpoint.address() != *_tunnel_source) {
      // The "extra address checking" this issue asks for on top of whatever packet_modifier
      // does -- see tunnel_source's comment in the header: this is a generic,
      // encapsulation-agnostic admission check the library can reasonably own itself, unlike
      // parsing any particular header format.
      spdlog::warn("Receiver: discarding tunnel datagram from unexpected source {} (expected {})",
                   _tunnel_sender_endpoint.address().to_string(), _tunnel_source->to_string());
    } else {
      _tunnel_data.resize(bytes_recvd);
      // Without a packet_modifier the datagram is the ALC/LCT packet itself.
      size_t payload_offset = _packet_modifier ? _packet_modifier(_tunnel_data) : 0;
      if (payload_offset < _tunnel_data.size()) {
        process_alc_datagram(reinterpret_cast<char*>(_tunnel_data.data() + payload_offset), _tunnel_data.size() - payload_offset,
                             _tunnel_sender_endpoint.address(), true);
      } else {
        spdlog::trace("Receiver: packet_modifier reported no usable payload in tunnel datagram, discarding");
      }
    }

    arm_tunnel_receive();
  }
  else
  {
    // BUG FIX (found live, 2026-08-11): this used to just log and return, never re-arming --
    // a single transient socket error (e.g. an ICMP port-unreachable surfacing as a UDP
    // socket error on a subsequent read, confirmed live with the raw-capture-relay's
    // loopback sendto() path) permanently killed tunnel reception for the rest of the
    // process's life, with no further log output and no way to recover short of restarting
    // rt-mbs-client. operation_aborted is the one error that means "don't re-arm" (this
    // Receiver, or its socket, is being torn down -- re-arming here would race the
    // destructor); every other error is presumed transient and worth retrying.
    if (error != boost::asio::error::operation_aborted) {
      spdlog::error("tunnel receive_from error: {} -- re-arming", error.message());
      arm_tunnel_receive();
    } else {
      spdlog::error("tunnel receive_from error: {}", error.message());
    }
  }
}

auto LibFlute::Receiver::enable_ipsec(uint32_t spi, const std::string& key, const std::string& auth_key) -> void
{
  LibFlute::IpSec::enable_esp(spi, _mcast_address, _mcast_port, LibFlute::IpSec::Direction::In,
                              key, auth_key);
}

auto LibFlute::Receiver::handle_receive_from(const boost::system::error_code& error,
    size_t bytes_recvd) -> void
{
  if (!_running) return;

  if (!error)
  {
    process_alc_datagram(_data, bytes_recvd, _sender_endpoint.address(), false);
    arm_receive();
  }
  else
  {
    // BUG FIX: see the matching NOTE in handle_tunnel_receive_from() -- same "never re-arms
    // on error" bug, same fix (re-arm on anything except operation_aborted).
    if (error != boost::asio::error::operation_aborted) {
      spdlog::error("receive_from error: {} -- re-arming", error.message());
      arm_receive();
    } else {
      spdlog::error("receive_from error: {}", error.message());
    }
  }
}

// The actual ALC/FLUTE processing, shared by the normal multicast-socket path
// (handle_receive_from(), unmodified) and the tunnel path (handle_tunnel_receive_from(),
// after packet_modifier_t has located the payload inside whatever encapsulation wrapped it --
// see packet_modifier_t's comment in the header for why these are two independent,
// simultaneously-armed receive loops feeding into this one function rather than two entirely
// separate copies of it).
auto LibFlute::Receiver::process_alc_datagram(char* data, size_t bytes_recvd,
    const boost::asio::ip::address& sender, bool from_tunnel) -> void
{
    /* Discards below return rather than arming: both receive loops arm their own socket after
       calling this, so arming here would leave two outstanding reads on the plain socket, and would
       arm the plain socket from a datagram that arrived through the tunnel. */
    spdlog::trace("Received {} bytes", bytes_recvd);
    /* The time the packet arrived, read before anything that can take time (the lock, the parsing, the decoding): it is the
       reception time that is reported with the first packet of an object. On the wallclock the application installed. */
    const auto received_at = LibFlute::WallClock::now();
    /* The first packet of an object is reported when the packet has been processed and _files_mutex has been released, which
       the order of destruction gives: this is declared before the lock is taken and so runs after it is released. The
       callback may therefore call back into the Receiver. A callback that throws does not stop the reception. */
    std::shared_ptr<LibFlute::File> first_packet_of;
    const AtScopeExit report_first_packet([this, &first_packet_of, received_at] {
      if (!first_packet_of || !_first_packet_cb) return;
      try {
        _first_packet_cb(first_packet_of, received_at);
      } catch (const std::exception& ex) {
        spdlog::warn("The first packet callback threw: {}", ex.what());
      } catch (...) {
        spdlog::warn("The first packet callback threw");
      }
    });
    /* The source is checked before the packet is parsed, so traffic that is not this session's
       cannot reach the parser at all, let alone influence how a parse failure is handled.

       RFC 3450 clause 4.5 orders the receiver's steps and puts this one before any processing of the
       payload: "The receiver MUST verify that the sender IP address together with the TSI carried in
       the header matches one of the (sender IP address, TSI) pairs that was received in a Session
       Description and that the receiver is currently joined to."

       Only checkable where the caller named the source. A source-specific join already has the
       kernel filtering on it, so this is defence in depth there against a routing or membership
       mistake; for an any-source session the library has no source to compare against and the
       obligation cannot be met, which is recorded as a limitation rather than passed over. */
    /* `sender` is the address of the socket the datagram arrived on, passed in by its receive
       handler, never a member shared between the two loops. source_address applies to the
       multicast socket; a tunnel datagram's sender is the tunnel's, admitted by tunnel_source in
       handle_tunnel_receive_from(). */
    if (!from_tunnel && _expected_source && sender != *_expected_source) {
      spdlog::warn("Discarding packet from {}, which is not this session's source {}",
                   sender.to_string(), _expected_source->to_string());
      return;
    }

    try {
      auto alc = LibFlute::AlcPacket(data, bytes_recvd);

      if (alc.tsi() == _tsi) {

        if (_close_cb && (alc.close_session_flag() || alc.close_object_flag())) {
          _close_cb(alc.close_session_flag(), alc.close_object_flag(), alc.toi());
        }

        /* A packet may legitimately carry nothing, and one that does carries no FEC Payload ID
           either, so there is nothing here to reassemble.

           RFC 3450 clause 4.1: "In some special cases an ALC sender may need to produce ALC
           packets that do not contain any payload."
           The same clause says how to tell: "The total datagram length, conveyed by outer protocol
           headers (e.g., the IP or UDP header), enables receivers to detect the absence of the ALC
           payload and FEC Payload ID."

           FLUTE gives this shape a specific meaning and a specific header.
           RFC 3926 clause 3.1: "the exception that ALC packets sent in a FLUTE session with the
           Close Session (A) flag set to 1 (signaling the end of the session) and that contain no
           payload (carrying no information for any file or FDT) SHALL NOT carry the TOI"

           Falling through was not merely useless. With no TOI the decoded value is zero, so such a
           packet was taken for an FDT packet and restarted FDT reassembly, discarding the instance
           in progress; then the payload walk subtracted a four-byte FEC Payload ID from a length of
           zero, wrapped, and read far past the buffer. One datagram from a conformant peer ending
           its session, and RFC 3926 clause 3.1 is what makes such a peer send one. */
        const size_t payload_len = bytes_recvd - alc.header_length();
        if (payload_len == 0) {
          return;
        }

        /* Anything shorter than a FEC Payload ID is not a valid packet, and step 1 of the receiver
           procedure disposes of it before the payload is touched.
           RFC 3450 clause 4.5: "The receiver MUST parse the packet header and verify that it is a
           valid header.  If it is not valid then the packet MUST be discarded without further
           processing." */
        if (payload_len < 4) {
          spdlog::warn("Discarding a {}-byte payload, too short to hold a FEC Payload ID",
                       payload_len);
          return;
        }

        /* The expiry of the FDT Instance is reported before the packet is looked at, and so before the instance or a File
           made from it is dropped below: the wait for the expiry (arm_fdt_expiry_timer()) ends up to a second after the
           second in which a packet is no longer interpreted, and a File erased by a packet in between would no longer be
           in ::file_list when the callback looks for what is incomplete.
           TS 26.346 V19.3.0 clause 9.3.2: "The starting time of Associated Delivery Procedure for the MBMS download is the
           expiration time of the FDT instance at the latest." */
        report_fdt_expiry_if_due();

        const std::lock_guard<std::mutex> lock(_files_mutex);

        /* An expired FDT Instance may not be used to interpret anything that arrives after it.
           TS 26.346 V18.2.0 clause 7.2.9: "For MBMS operation, the UE shall not use a received FDT
           Instance to interpret packets received beyond the expiration time of the FDT Instance."
           The same clause records that this is stricter than RFC 3926, which says only that the
           receiver SHOULD NOT, so the held instance is dropped here and packets for TOIs it
           described stop being interpreted until a fresh instance arrives. Reception of the next
           FDT itself, on TOI 0, is unaffected. */
        if (_fdt && _fdt->expired(ntp_seconds_now())) {
          spdlog::debug("Discarding FDT instance {}, expired at {}", _fdt->instance_id(),
                        _fdt->expires());
          _fdt.reset();
        }

        /* A File made from an FDT entry is not interpreted with it beyond the expiry of the FDT Instance that carried the
           entry.
           TS 26.346 V19.3.0 clause 7.2.9: "For MBMS operation, the UE shall not use a received FDT Instance to interpret
           packets received beyond the expiration time of the FDT Instance." The File is dropped, as the FDT Instance is
           above; the object is received again when a valid FDT Instance describes it.
           The Expires attribute of the File element is not applied here: TS 26.346 V19.3.0 no longer defines it in the
           profiled schema or says that it takes precedence, while TS 26.517 V19.3.0 clause 6.2.3.5 still requires it
           (5G-MAG/Standards#238, open). */
        if (alc.toi() != 0) {
          if (auto held = _files.find(alc.toi());
              held != _files.end() && held->second->fdt_expiry() != 0 && ntp_seconds_now() > held->second->fdt_expiry()) {
            spdlog::debug("Discarding the File with TOI {}, its FDT entry expired at {}", alc.toi(),
                          held->second->fdt_expiry());
            _files.erase(held);
            return;
          }
        }

        if (alc.toi() == 0 && (!_fdt || _fdt->instance_id() != alc.fdt_instance_id())) {
          // (Re)start reception of the FDT (TOI 0) for THIS instance. The FDT is
          // a FLUTE object reassembled from its symbols like any file, but unlike
          // a static file its instance changes over the session's lifetime (here
          // every few seconds, as content segments roll out of the live window,
          // each new FDT instance carrying a different file set). If we kept
          // feeding symbols from a newer instance into the File started for an
          // older one, the two serialisations would overlay into one buffer and
          // corrupt it (e.g. a dropped byte at the seam, so an attribute like
          // Content-Location loses its '='). So whenever the in-progress TOI-0
          // object belongs to a different instance than the arriving packet,
          // discard it and reassemble the new instance from scratch.
          auto existing = _files.find(0);
          if (existing == _files.end() || _fdt_in_progress_instance_id != alc.fdt_instance_id()) {
            FileDeliveryTable::FileEntry fe{0, "", static_cast<uint32_t>(alc.fec_oti().transfer_length), "", "", 0, alc.fec_oti()};
            _files[0] = std::make_shared<LibFlute::File>(fe);
            _fdt_in_progress_instance_id = alc.fdt_instance_id();
          }
        }

        if (alc.toi() != 0 && _files.find(alc.toi()) == _files.end() && alc.has_fec_oti()) {
          // No <File> entry for this TOI yet (the FDT describing it hasn't arrived, or won't --
          // RFC 3926 clause 5 makes EXT_FTI support mandatory for a receiver on any TOI other
          // reception doesn't have to wait on that). Bootstrap the FEC OTI straight from this
          // packet instead of discarding it; content_location is filled in later, either from
          // the FDT once it arrives (see the merge below) or left blank if it never does.
          FileDeliveryTable::FileEntry fe{static_cast<uint32_t>(alc.toi()), "", static_cast<uint32_t>(alc.fec_oti().transfer_length), "", "", 0, alc.fec_oti()};
          _files[alc.toi()] = std::make_shared<LibFlute::File>(fe);

          /* The FDT may already have described this object and been unable to say how long it is,
             in which case its entry is waiting here rather than lost: adopt it now, so the object
             is written to its Content-Location and decoded per its Content-Encoding instead of
             landing anonymous and still compressed. */
          if (_fdt) {
            for (const auto& entry : _fdt->file_entries()) {
              if (entry.toi == alc.toi()) {
                _files[alc.toi()]->adopt_fdt_metadata(entry);
                break;
              }
            }
          }
        }

        if (_files.find(alc.toi()) != _files.end() && !_files[alc.toi()]->complete()) {
          auto encoding_symbols = LibFlute::EncodingSymbol::from_payload(
              data + alc.header_length(),
              payload_len,
              _files[alc.toi()]->fec_oti(),
              alc.content_encoding());

          for (const auto& symbol : encoding_symbols) {
            spdlog::debug("received TOI {} SBN {} ID {}", alc.toi(), symbol.source_block_number(), symbol.id() );
            _files[alc.toi()]->put_symbol(symbol);
          }

          // The in-session repair back-off of an object counts from its first packet, so the application is told when it comes.
          // Basis: 3GPP TS 26.517 V19.3.0, clause 6.2.4.3.2.
          // The first packet is the first one taken in: not the FDT (TOI 0), and not a packet that did not parse or whose
          // symbols were refused above.
          if (alc.toi() != 0 && _files[alc.toi()]->note_packet_received(received_at)) {
            first_packet_of = _files[alc.toi()];
          }

          auto file = _files[alc.toi()].get();
          if (_files[alc.toi()]->complete()) {
            for (auto it = _files.cbegin(); it != _files.cend();)
            {
              // An empty content location is not an identifying URL. It is what the TOI 0 FDT's
              // own transient file carries, and what a file bootstrapped from a packet's own
              // EXT_FTI carries until its FDT entry arrives. Matching on it would erase an
              // unrelated bootstrapped file the moment the FDT completed, which is every time.
              if (it->second.get() != file && !file->meta().content_location.empty() &&
                  it->second->meta().content_location == file->meta().content_location)
              {
                spdlog::debug("Replacing file with TOI {}", it->first);
                it = _files.erase(it);
              }
              else
              {
                ++it;
              }
            }

            file->decode();

            /* An object whose decoded content fails its Content-MD5 is reset to incomplete by decode() and is not handed
               on as it is. The object is received again, from a File made afresh from its FDT entry: the one at hand
               holds the decoded content in the buffer that the symbols are written to. */
            if (!file->complete()) {
              spdlog::warn("File with TOI {} fails its Content-MD5 after decoding, receiving it again", alc.toi());
              _files[alc.toi()] = std::make_shared<LibFlute::File>(file->meta());
              return;
            }

            spdlog::debug("File with TOI {} completed", alc.toi());
            if (alc.toi() != 0 && _completion_cb) {
              _completion_cb(_files[alc.toi()]);
              _files.erase(alc.toi());
            }

            if (alc.toi() == 0) { // parse complete FDT
              _fdt = std::make_unique<LibFlute::FileDeliveryTable>(
                  alc.fdt_instance_id(), _files[alc.toi()]->buffer(), _files[alc.toi()]->length());
              arm_fdt_expiry_timer(_fdt->instance_id(), _fdt->expires());

              _files.erase(alc.toi());
              for (const auto& file_entry : _fdt->file_entries()) {
                // automatically receive all files in the FDT
                auto existing_file = _files.find(file_entry.toi);
                if (existing_file != _files.end() && existing_file->second->meta().content_location.empty() &&
                    !existing_file->second->complete()) {
                  // Reception for this TOI was bootstrapped from a packet's own EXT_FTI before
                  // this FDT arrived (content_location wasn't known yet) -- this is that same
                  // in-progress transfer, not a stale one. Adopt the FDT's metadata in place
                  // rather than discarding and restarting it.
                  existing_file->second->adopt_fdt_metadata(file_entry);
                  existing_file->second->set_fdt_expiry(_fdt->expires());
                } else if (existing_file != _files.end() &&
                    existing_file->second->meta().content_location != file_entry.content_location) {
                  // TOI numbers get reused across FDT instances (the live window
                  // rolls forward). If a File is still sitting here incomplete
                  // under this TOI from an earlier instance and this instance
                  // now describes a *different* content_location for the same
                  // TOI, that object is stale, abandoned reception state, not
                  // an in-progress transfer of the current file. Feeding this
                  // file's symbols into it would corrupt the buffer (mismatched
                  // source-block layout) and its received_at would keep the
                  // timestamp from the abandoned transfer, making the completed
                  // file look ancient to cache expiry the instant it lands. Drop
                  // it and start clean.
                  spdlog::debug("Discarding stale incomplete file for reused TOI {} ({} != {})",
                      file_entry.toi, existing_file->second->meta().content_location, file_entry.content_location);
                  _files.erase(existing_file);
                  existing_file = _files.end();
                } else if (existing_file != _files.end()) {
                  /* The File is described again, by a later instance: the same TOI and Content-Location, with an Expires of
                     its own. The File is held through the later of the two Expires, an Expires of 0 being no expiry.
                     TS 26.346 V19.3.0 clause 9.3.2: "When a particular file (URI) is present in more than one FDT Instance with the same TOI value, then the end of transmission time is defined by the expiration time of the latest FDT Instance to expire."
                     Without this the File is dropped by the first packet after the Expires of the instance that started
                     it, though an instance received since describes it. */
                  const uint64_t held = existing_file->second->fdt_expiry();
                  const uint64_t described = _fdt->expires();
                  existing_file->second->set_fdt_expiry(held == 0 || described == 0 ? 0 : std::max(held, described));
                }
                if (existing_file == _files.end()) {
                  if (file_entry.fec_oti.transfer_length == 0) {
                    /* The FDT does not say how long this object is on the wire, which happens for a
                       content-encoded object under the MBMS Download Profile: TS 26.346 V18.2.0
                       clause L.4.4 forbids the sender from carrying Transfer-Length, and RFC 3926
                       clause 3.4.2 only lets Content-Length stand in when no encoding was applied.
                       Starting reception now would mean partitioning the object to a length that is
                       simply unknown. Wait instead: the object's own EXT_FTI carries the length, and
                       the branch above picks this entry's metadata up again once it arrives. */
                    spdlog::debug("Deferring reception for TOI {}: transfer length not in the FDT, "
                                  "awaiting the object's EXT_FTI", file_entry.toi);
                    continue;
                  }
                  spdlog::debug("Starting reception for file with TOI {}: {} ({})", file_entry.toi,
                      file_entry.content_location, file_entry.content_type);
                  auto started = std::make_shared<LibFlute::File>(file_entry);
                  started->set_fdt_expiry(_fdt->expires());
                  _files.emplace(file_entry.toi, std::move(started));
                }
              }
            }
          }
        } else {
          spdlog::trace("Discarding packet for unknown or already completed file with TOI {}", alc.toi());
        }
      } else {
        spdlog::warn("Discarding packet for unknown TSI {}", alc.tsi());
      }
    } catch (const std::exception &ex) {
      log_decode_failure(ex.what(), from_tunnel);
    } catch (const char* ex) {
      // AlcPacket/EncodingSymbol/File/FileDeliveryTable all throw raw
      // string literals (not std::exception) for malformed/unsupported
      // packets - a single such packet would otherwise propagate past this
      // handler entirely uncaught and crash the whole receiver via
      // std::terminate().
      log_decode_failure(ex, from_tunnel);
    }
}

auto LibFlute::Receiver::log_decode_failure(const char* what, bool from_tunnel) -> void
{
  if (!from_tunnel) {
    spdlog::warn("Failed to decode ALC/FLUTE packet: {}", what);
    return;
  }
  /* Tunnel traffic that does not parse is most often still encapsulated (a missing or wrong
     packet_modifier), and then every datagram fails: say so once, then count quietly. */
  if (++_tunnel_decode_failures == 1) {
    spdlog::warn("Failed to decode a tunnel datagram as ALC/FLUTE: {} -- if the tunnel traffic is "
                 "encapsulated, give a packet_modifier; further failures are logged at debug level", what);
  } else {
    spdlog::debug("Failed to decode tunnel datagram {} as ALC/FLUTE: {}", _tunnel_decode_failures, what);
  }
}

auto LibFlute::Receiver::file_list() -> std::vector<std::shared_ptr<LibFlute::File>>
{
  std::vector<std::shared_ptr<LibFlute::File>> files;
  for (auto& f : _files) {
    files.push_back(f.second);
  }
  return files;
}

auto LibFlute::Receiver::remove_expired_files(unsigned max_age) -> void
{
  const std::lock_guard<std::mutex> lock(_files_mutex);
  for (auto it = _files.cbegin(); it != _files.cend();)
  {
    auto age = LibFlute::WallClock::unix_seconds_now() - it->second->received_at();
    if ( it->second->meta().content_location != "bootstrap.multipart"  && age > max_age) {
      it = _files.erase(it);
    } else {
      ++it;
    }
  }
}

auto LibFlute::Receiver::remove_file_with_content_location(const std::string& cl) -> void
{
  const std::lock_guard<std::mutex> lock(_files_mutex);
  for (auto it = _files.cbegin(); it != _files.cend();)
  {
    if ( it->second->meta().content_location == cl) {
      it = _files.erase(it);
    } else {
      ++it;
    }
  }
}
