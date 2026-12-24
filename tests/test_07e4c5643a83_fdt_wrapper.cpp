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
// Case 07e4c5643a83 (board card 304 judge group K: the MBSTF protects the objects of a Distribution Session with the MTK), the part that
// is the library's: the FDT Instance of a protected download session is sent wrapped in a DCF.
//
// TS 33.246 V19.0.0 clause 6.6.3.2: "If the MBMS download data requires protection, see 6.3.2.1A, then the FDT of the FLUTE protocol shall be integrity protectedby wrapping the FDT in a DCF of its own."
//
// TS 33.246 V19.0.0 clause 6.6.3.2: "The correct MTK for verifying the integrity of the FDT shall be indicated by theKeyID in the OMABCASTKeyInfoBox 'obki' included in the ExtendedHeaders field in the OMADRMCommonHeaders box."
//
// The datagrams that a Transmitter sends are taken from its UDP tunnel, which carries each one whole (IP and UDP headers included), and the
// FDT object of TOI 0 is put together from them. It is opened with OpenSSL and the keys that RFC 3830 clause 4.1.3 gives for the MTK of the test
// (the known answers of test_07e4c5643a83_mbms_download_protection.cpp).

#include <gtest/gtest.h>

#include <boost/asio.hpp>

#include <openssl/evp.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "MbmsDownloadProtection.h"
#include "Transmitter.h"

namespace
{
  using namespace std::chrono_literals;
  using boost::asio::ip::udp;
  using LibFlute::MbmsDownloadProtection;
  using Bytes = std::vector<uint8_t>;

  constexpr short port = 18141;
  constexpr short tunnel_port = 18142;
  constexpr uint64_t tsi = 81;

  // What the test gives the keys of: the MTK of the known answers of the other test of this case.
  MbmsDownloadProtection::Mtk test_mtk()
  {
    MbmsDownloadProtection::Mtk mtk;
    mtk.key_domain_id = {0x13, 0x00, 0x62};
    mtk.msk_id = 0x00010002;
    mtk.mtk_id = 7;
    for (int i = 0; i < 16; i++) mtk.key.push_back(static_cast<uint8_t>(i));
    mtk.csb_id = 0x01020304;
    mtk.rand = Bytes(16, 0xaa);
    return mtk;
  }

  const Bytes known_encryption_key = {0x2d, 0xe5, 0x1d, 0x3f, 0x42, 0x21, 0xc6, 0x6b, 0x36, 0x56, 0x6c, 0x38, 0xc9, 0xf3, 0xa3, 0x28};

  struct Packet {
    uint32_t toi = 0;
    std::optional<uint32_t> fdt_instance;  // EXT_FDT (HET 192), RFC 3926 section 3.4.1
    uint16_t sbn = 0, esi = 0;
    Bytes payload;
  };

  // RFC 3451 section 5.1: the header length and field widths needed to reach TOI, the header extensions and the FEC Payload ID of Compact No-Code (RFC 5445).
  std::optional<Packet> parse(const Bytes& d, size_t n)
  {
    if (n < 20 + 8 + 4) return std::nullopt;
    const size_t ip = (d[0] & 0x0f) * 4;
    const uint8_t* p = d.data() + ip + 8;
    const size_t len = n - ip - 8;
    if (len < 4) return std::nullopt;
    const unsigned C = (p[0] >> 2) & 0x3;
    const unsigned S = (p[1] >> 7) & 0x1;
    const unsigned O = (p[1] >> 5) & 0x3;
    const unsigned H = (p[1] >> 4) & 0x1;
    const size_t hdr = p[2] * 4u;
    if (hdr > len || len < hdr + 4) return std::nullopt;
    size_t off = 4 + 4 * (C + 1);
    off += 4 * S + 2 * H;
    const size_t toi_len = 4 * O + 2 * H;
    Packet out;
    for (size_t i = 0; i < toi_len; ++i) out.toi = (out.toi << 8) | p[off + i];
    off += toi_len;
    while (off + 4 <= hdr) {
      const uint8_t het = p[off];
      const size_t ext = het >= 128 ? 4 : p[off + 1] * 4u;
      if (ext == 0) break;
      if (het == 192) out.fdt_instance = ((p[off + 1] & 0x0f) << 16) | (p[off + 2] << 8) | p[off + 3];
      off += ext;
    }
    out.sbn = static_cast<uint16_t>((p[hdr] << 8) | p[hdr + 1]);
    out.esi = static_cast<uint16_t>((p[hdr + 2] << 8) | p[hdr + 3]);
    out.payload.assign(p + hdr + 4, p + len);
    return out;
  }

  // A capture of the tunnel of a Transmitter.
  class Capture {
    public:
      Capture() : _socket(_io, udp::endpoint(boost::asio::ip::make_address("127.0.0.1"), tunnel_port))
      {
        _thread = std::thread([this] {
          Bytes buf(65536);
          _socket.non_blocking(true);
          while (!_stop.load()) {
            boost::system::error_code ec;
            const size_t n = _socket.receive(boost::asio::buffer(buf), 0, ec);
            if (ec == boost::asio::error::would_block) { std::this_thread::sleep_for(100us); continue; }
            if (ec) break;
            if (auto packet = parse(buf, n)) {
              std::lock_guard<std::mutex> g(_mutex);
              _packets.push_back(*packet);
            }
          }
        });
      }
      ~Capture() { _stop = true; _thread.join(); }

      std::vector<Packet> packets() const { std::lock_guard<std::mutex> g(_mutex); return _packets; }

      // The FDT objects that were completely captured, by FDT Instance ID: the payloads in the order of the source block and symbol.
      std::map<uint32_t, Bytes> fdt_objects() const
      {
        std::map<uint32_t, std::map<std::pair<uint16_t, uint16_t>, Bytes>> symbols;
        for (const auto& p : packets()) {
          if (p.toi == 0 && p.fdt_instance) symbols[*p.fdt_instance][{p.sbn, p.esi}] = p.payload;
        }
        std::map<uint32_t, Bytes> out;
        for (const auto& instance : symbols) {
          Bytes object;
          for (const auto& symbol : instance.second) object.insert(object.end(), symbol.second.begin(), symbol.second.end());
          out[instance.first] = object;
        }
        return out;
      }

    private:
      boost::asio::io_context _io;
      udp::socket _socket;
      std::thread _thread;
      std::atomic<bool> _stop{false};
      mutable std::mutex _mutex;
      std::vector<Packet> _packets;
  };

  // The octets of the content of the DCF's Content Object box, taken apart to the extent needed, and the plain text of it under the key.
  std::optional<std::string> open_dcf(const Bytes& dcf, std::string* content_type)
  {
    auto be = [&](size_t at, size_t n) { uint64_t v = 0; for (size_t i = 0; i < n; i++) v = (v << 8) | dcf.at(at + i); return v; };
    if (dcf.size() < 60 || std::string(dcf.begin() + 4, dcf.begin() + 8) != "ftyp" || std::string(dcf.begin() + 8, dcf.begin() + 12) != "odcf") return std::nullopt;
    if (std::string(dcf.begin() + 24, dcf.begin() + 28) != "odrm") return std::nullopt;
    const size_t odhe = 20 + 20;
    const size_t odhe_size = be(odhe, 4);
    const size_t type_length = dcf.at(odhe + 12);
    if (content_type) *content_type = std::string(dcf.begin() + odhe + 13, dcf.begin() + odhe + 13 + type_length);
    const size_t odda = odhe + odhe_size;
    const uint64_t data_length = be(odda + 20, 8);
    const size_t data = odda + 28;
    if (data + data_length > dcf.size() || data_length < 32) return std::nullopt;
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    Bytes plain(data_length, 0);
    int a = 0, b = 0;
    const bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_128_cbc(), nullptr, known_encryption_key.data(), dcf.data() + data) == 1 &&
                    EVP_DecryptUpdate(ctx, plain.data(), &a, dcf.data() + data + 16, static_cast<int>(data_length - 16)) == 1 &&
                    EVP_DecryptFinal_ex(ctx, plain.data() + a, &b) == 1;
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) return std::nullopt;
    return std::string(plain.begin(), plain.begin() + a + b);
  }
}

TEST(FdtWrapperTest, FdtInstanceIsSentAsTheDcfThatTheWrapperMakes)
{
  Capture capture;
  boost::asio::io_context io;
  auto work = boost::asio::make_work_guard(io);
  LibFlute::Transmitter tx("239.255.0.8", port, tsi, 1400, 0, io, udp::endpoint(boost::asio::ip::make_address("127.0.0.1"), tunnel_port));
  const MbmsDownloadProtection protection(test_mtk());
  std::atomic<int> calls{0};
  std::string seen_by_wrapper;
  std::mutex seen_mutex;
  tx.fdt_wrapper([&](const std::string& fdt) {
    ++calls;
    {
      std::lock_guard<std::mutex> g(seen_mutex);
      seen_by_wrapper = fdt;
    }
    const Bytes dcf = protection.protect("application/xml", reinterpret_cast<const uint8_t*>(fdt.data()), fdt.size());
    return std::string(dcf.begin(), dcf.end());
  });
  std::thread io_thread([&] { io.run(); });

  const std::string content = "the object that the FDT describes";

  const std::vector<char> data(content.begin(), content.end());  // the FileDescription refers to it, it does not copy it
  auto fd = std::make_shared<LibFlute::Transmitter::FileDescription>("http://example.invalid/object.bin", data);
  tx.send(fd);
  std::this_thread::sleep_for(1500ms);
  tx.deactivate();
  work.reset();
  io.stop();
  io_thread.join();

  const auto objects = capture.fdt_objects();
  ASSERT_FALSE(objects.empty()) << "no FDT Instance was captured";
  EXPECT_GE(calls.load(), 1);
  bool opened = false;
  for (const auto& object : objects) {
    // the FDT object is a DCF of the minor version 2 and not the XML
    ASSERT_GT(object.second.size(), 20u);
    EXPECT_NE(std::string(object.second.begin(), object.second.begin() + 5), "<?xml") << "the FDT Instance went out as it was";
    std::string content_type;
    const auto plain = open_dcf(object.second, &content_type);
    if (!plain) continue;   // an instance that was captured in part (the capture began or ended in the middle of it)
    opened = true;
    EXPECT_EQ(content_type, "application/xml");
    EXPECT_NE(plain->find("FDT-Instance"), std::string::npos);
    EXPECT_NE(plain->find("http://example.invalid/object.bin"), std::string::npos) << "the FDT describes the object";
  }
  EXPECT_TRUE(opened) << "an FDT Instance was captured whole and opens with the keys of the MTK";
  // the wrapper was given the XML of the FDT
  std::lock_guard<std::mutex> g(seen_mutex);
  EXPECT_NE(seen_by_wrapper.find("FDT-Instance"), std::string::npos);
}

TEST(FdtWrapperTest, ObjectsOtherThanTheFdtAreNotWrapped)
{
  Capture capture;
  boost::asio::io_context io;
  auto work = boost::asio::make_work_guard(io);
  LibFlute::Transmitter tx("239.255.0.8", port, tsi, 1400, 0, io, udp::endpoint(boost::asio::ip::make_address("127.0.0.1"), tunnel_port));
  tx.fdt_wrapper([](const std::string& fdt) { return "WRAPPED" + fdt; });
  std::thread io_thread([&] { io.run(); });
  const std::string content = "the plain content of the object";
  const std::vector<char> data(content.begin(), content.end());  // the FileDescription refers to it, it does not copy it
  auto fd = std::make_shared<LibFlute::Transmitter::FileDescription>("http://example.invalid/plain.bin", data);
  const uint16_t toi = tx.send(fd);
  std::this_thread::sleep_for(1000ms);
  tx.deactivate();
  work.reset();
  io.stop();
  io_thread.join();

  bool object_seen = false;
  for (const auto& p : capture.packets()) {
    if (p.toi != toi) continue;
    object_seen = true;
    EXPECT_EQ(std::string(p.payload.begin(), p.payload.end()), content);
  }
  EXPECT_TRUE(object_seen);
  const auto objects = capture.fdt_objects();
  ASSERT_FALSE(objects.empty());
  EXPECT_EQ(std::string(objects.begin()->second.begin(), objects.begin()->second.begin() + 7), "WRAPPED");
}

TEST(FdtWrapperTest, AnFdtThatTheWrapperCannotWrapIsNotSent)
{
  for (const bool throws : {true, false}) {
    Capture capture;
    boost::asio::io_context io;
    auto work = boost::asio::make_work_guard(io);
    LibFlute::Transmitter tx("239.255.0.8", port, tsi, 1400, 0, io, udp::endpoint(boost::asio::ip::make_address("127.0.0.1"), tunnel_port));
    std::atomic<int> calls{0};
    tx.fdt_wrapper([&](const std::string&) -> std::string {
      ++calls;
      if (throws) throw std::runtime_error("no key");
      return std::string();
    });
    std::thread io_thread([&] { io.run(); });
    const std::string content = "content";
    const std::vector<char> data(content.begin(), content.end());  // the FileDescription refers to it, it does not copy it
    auto fd = std::make_shared<LibFlute::Transmitter::FileDescription>("http://example.invalid/x.bin", data);
    tx.send(fd);
    std::this_thread::sleep_for(1200ms);
    tx.deactivate();
    work.reset();
    io.stop();
    io_thread.join();
    EXPECT_GE(calls.load(), 1) << (throws ? "throwing" : "empty");
    for (const auto& p : capture.packets()) EXPECT_NE(p.toi, 0u) << "an FDT that could not be protected was sent, wrapper " << (throws ? "throwing" : "returning nothing");
  }
}

TEST(FdtWrapperTest, WithoutAWrapperTheFdtIsTheXml)
{
  Capture capture;
  boost::asio::io_context io;
  auto work = boost::asio::make_work_guard(io);
  LibFlute::Transmitter tx("239.255.0.8", port, tsi, 1400, 0, io, udp::endpoint(boost::asio::ip::make_address("127.0.0.1"), tunnel_port));
  std::thread io_thread([&] { io.run(); });
  const std::string content = "content";
  const std::vector<char> data(content.begin(), content.end());  // the FileDescription refers to it, it does not copy it
  auto fd = std::make_shared<LibFlute::Transmitter::FileDescription>("http://example.invalid/y.bin", data);
  tx.send(fd);
  std::this_thread::sleep_for(1000ms);
  tx.deactivate();
  work.reset();
  io.stop();
  io_thread.join();
  const auto objects = capture.fdt_objects();
  ASSERT_FALSE(objects.empty());
  EXPECT_EQ(std::string(objects.begin()->second.begin(), objects.begin()->second.begin() + 5), "<?xml");
}
