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
#include "MbmsDownloadProtection.h"

#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <memory>
#include <stdexcept>

#include "base64.h"

namespace {

  using Bytes = std::vector<uint8_t>;

  // The constants of RFC 3830 table 4.1.3.
  constexpr uint32_t constant_authentication_key = 0x1B5C7973;
  constexpr uint32_t constant_encryption_key = 0x15798CEF;

  auto put16(Bytes& out, uint16_t v) -> void {
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
  }

  auto put32(Bytes& out, uint32_t v) -> void {
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(v >> shift));
  }

  auto put64(Bytes& out, uint64_t v) -> void {
    for (int shift = 56; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(v >> shift));
  }

  auto put4cc(Bytes& out, const char (&cc)[5]) -> void {
    out.insert(out.end(), cc, cc + 4);
  }

  auto hmac_sha1(const Bytes& key, const Bytes& data) -> Bytes {
    Bytes out(SHA_DIGEST_LENGTH);
    unsigned int length = 0;
    if (!HMAC(EVP_sha1(), key.data(), static_cast<int>(key.size()), data.data(), data.size(), out.data(), &length) ||
        length != out.size()) {
      throw std::runtime_error("HMAC-SHA1 failed");
    }
    return out;
  }

  // A box with a 32 bit size: the size, the type and the content.
  auto box(const char (&type)[5], const Bytes& content) -> Bytes {
    Bytes out;
    put32(out, static_cast<uint32_t>(8 + content.size()));
    put4cc(out, type);
    out.insert(out.end(), content.begin(), content.end());
    return out;
  }

  // A FullBox with a 32 bit size, of version 0 and no flags.
  auto full_box(const char (&type)[5], const Bytes& content) -> Bytes {
    Bytes body;
    put32(body, 0);
    body.insert(body.end(), content.begin(), content.end());
    return box(type, body);
  }

  // A FullBox of version 0 and no flags whose size is 1 and whose size follows as 64 bits.
  auto large_full_box(const char (&type)[5], const Bytes& content) -> Bytes {
    Bytes out;
    put32(out, 1);
    put4cc(out, type);
    put64(out, 16 + 4 + content.size());
    put32(out, 0);
    out.insert(out.end(), content.begin(), content.end());
    return out;
  }

  // The ContentID of a container that was given none: a cid-url with a random local part.
  auto make_content_id() -> std::string {
    Bytes random(16);
    if (RAND_bytes(random.data(), static_cast<int>(random.size())) != 1) throw std::runtime_error("RAND_bytes failed");
    static const char digits[] = "0123456789abcdef";
    std::string id = "cid:";
    for (uint8_t b : random) {
      id += digits[b >> 4];
      id += digits[b & 0x0f];
    }
    return id + "@flute.invalid";
  }

  // AES-128-CBC of the data under the key, with the padding of RFC 2630 (which is what PKCS#7 padding is) and the IV in front.
  auto encrypt(const Bytes& key, const std::array<uint8_t, 16>& iv, const uint8_t* data, size_t length) -> Bytes {
    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    if (!ctx || EVP_EncryptInit_ex(ctx.get(), EVP_aes_128_cbc(), nullptr, key.data(), iv.data()) != 1) {
      throw std::runtime_error("AES-128-CBC could not be set up");
    }
    Bytes out(iv.begin(), iv.end());
    out.resize(iv.size() + length + 16);
    int written = 0;
    int total = 0;
    if (EVP_EncryptUpdate(ctx.get(), out.data() + iv.size(), &written, data, static_cast<int>(length)) != 1) {
      throw std::runtime_error("AES-128-CBC failed");
    }
    total = written;
    if (EVP_EncryptFinal_ex(ctx.get(), out.data() + iv.size() + total, &written) != 1) {
      throw std::runtime_error("AES-128-CBC failed");
    }
    total += written;
    out.resize(iv.size() + total);
    return out;
  }

}

namespace LibFlute {

auto MbmsDownloadProtection::prf(const Bytes& inkey, const Bytes& label, size_t outkey_bits) -> Bytes
{
  // The input key is cut into blocks of 256 bits and the output is the exclusive or of the P function of each.
  // Basis: IETF RFC 3830, clause 4.1.2.
  const size_t blocks = std::max<size_t>(1, (inkey.size() * 8 + 255) / 256);
  const size_t m = (outkey_bits + 159) / 160;
  Bytes result(m * SHA_DIGEST_LENGTH, 0);
  for (size_t i = 0; i < blocks; i++) {
    const size_t begin = i * 32;
    const Bytes s(inkey.begin() + static_cast<std::ptrdiff_t>(std::min(begin, inkey.size())),
                  inkey.begin() + static_cast<std::ptrdiff_t>(std::min(begin + 32, inkey.size())));
    Bytes a = label;  // A_0 = label
    Bytes p;
    for (size_t j = 1; j <= m; j++) {
      a = hmac_sha1(s, a);  // A_j = HMAC(s, A_(j-1))
      Bytes input = a;
      input.insert(input.end(), label.begin(), label.end());
      const Bytes block = hmac_sha1(s, input);  // HMAC(s, A_j || label)
      p.insert(p.end(), block.begin(), block.end());
    }
    for (size_t k = 0; k < result.size(); k++) result[k] ^= p[k];
  }
  result.resize((outkey_bits + 7) / 8);
  if (outkey_bits % 8) result.back() &= static_cast<uint8_t>(0xff << (8 - outkey_bits % 8));
  return result;
}

auto MbmsDownloadProtection::derive_keys(const Mtk& mtk) -> Keys
{
  // The label is the constant, the cs_id (one octet, zero for a download service), the csb_id and the RAND.
  // Basis: 3GPP TS 33.246 V19.0.0, clause 6.5.4.
  auto label = [&mtk](uint32_t constant) {
    Bytes out;
    put32(out, constant);
    out.push_back(0x00);
    put32(out, mtk.csb_id);
    out.insert(out.end(), mtk.rand.begin(), mtk.rand.end());
    return out;
  };
  Keys keys;
  keys.encryption = prf(mtk.key, label(constant_encryption_key), 128);
  keys.authentication = prf(mtk.key, label(constant_authentication_key), 160);
  return keys;
}

auto MbmsDownloadProtection::key_id(const Mtk& mtk) -> std::string
{
  Bytes id(mtk.key_domain_id.begin(), mtk.key_domain_id.end());
  put32(id, mtk.msk_id);
  put16(id, mtk.mtk_id);
  return base64_encode(id.data(), id.size());
}

MbmsDownloadProtection::MbmsDownloadProtection(Mtk mtk, std::vector<uint8_t> extended_headers)
  : _mtk(std::move(mtk))
  , _extended_headers(std::move(extended_headers))
{
  if (_mtk.key.size() != 16) throw std::invalid_argument("an MTK is 16 octets");
  if (_mtk.rand.empty()) throw std::invalid_argument("the MIKEY-RAND is needed to derive the keys of the MTK");
  _keys = derive_keys(_mtk);
}

auto MbmsDownloadProtection::protect(const std::string& content_type, const uint8_t* data, size_t length,
                                     const std::string& content_id) const -> Bytes
{
  std::array<uint8_t, 16> iv{};
  if (RAND_bytes(iv.data(), static_cast<int>(iv.size())) != 1) throw std::runtime_error("RAND_bytes failed");
  return protect_with_iv(content_type, data, length, content_id, iv);
}

auto MbmsDownloadProtection::protect_with_iv(const std::string& content_type, const uint8_t* data, size_t length,
                                             const std::string& content_id, const std::array<uint8_t, 16>& iv) const -> Bytes
{
  if (content_type.empty() || content_type.size() > 255) throw std::invalid_argument("the content type of a DCF is 1 to 255 octets");
  const std::string cid = content_id.empty() ? make_content_id() : content_id;
  if (cid.size() > 0xffff) throw std::invalid_argument("the ContentID is too long");

  // The Common Headers box says AES_128_CBC, the padding of RFC 2630, the length, the ContentID and no Rights Issuer URL.
  // Basis: OMA-TS-DRM-DCF-V2_0-20060303-A, clause 5.2.1.
  Bytes ohdr_content;
  ohdr_content.push_back(0x01);
  ohdr_content.push_back(0x01);
  put64(ohdr_content, length);
  put16(ohdr_content, static_cast<uint16_t>(cid.size()));
  put16(ohdr_content, 0);
  put16(ohdr_content, 0);
  ohdr_content.insert(ohdr_content.end(), cid.begin(), cid.end());
  ohdr_content.insert(ohdr_content.end(), _extended_headers.begin(), _extended_headers.end());
  const Bytes ohdr = full_box("ohdr", ohdr_content);

  // The Discrete Media headers box carries the content type and the Common Headers box.
  // Basis: OMA-TS-DRM-DCF-V2_0-20060303-A, clause 6.3.2.
  Bytes odhe_content;
  odhe_content.push_back(static_cast<uint8_t>(content_type.size()));
  odhe_content.insert(odhe_content.end(), content_type.begin(), content_type.end());
  odhe_content.insert(odhe_content.end(), ohdr.begin(), ohdr.end());
  const Bytes odhe = full_box("odhe", odhe_content);

  // The Content Object box carries the data length (IV included), then the IV and the ciphertext.
  // Basis: OMA-TS-DRM-DCF-V2_0-20060303-A, clause 6.3.3.
  const Bytes encrypted = encrypt(_keys.encryption, iv, data, length);
  Bytes odda_content;
  put64(odda_content, encrypted.size());
  odda_content.insert(odda_content.end(), encrypted.begin(), encrypted.end());
  const Bytes odda = large_full_box("odda", odda_content);

  // The OMA DRM Container box holds the two headers and the content.
  // Basis: OMA-TS-DRM-DCF-V2_0-20060303-A, clause 6.3.1.
  Bytes odrm_content(odhe);
  odrm_content.insert(odrm_content.end(), odda.begin(), odda.end());
  const Bytes odrm = large_full_box("odrm", odrm_content);

  // The File Type box has the brand odcf, minor version 2 and the compatible brand odcf.
  // Basis: OMA-TS-DRM-DCF-V2_0-20060303-A, clause 6.2.2.
  Bytes dcf;
  put32(dcf, 20);
  put4cc(dcf, "ftyp");
  put4cc(dcf, "odcf");
  put32(dcf, 2);
  put4cc(dcf, "odcf");
  dcf.insert(dcf.end(), odrm.begin(), odrm.end());

  // The HMAC is over the DCF from its beginning to the end of the last container, the Mutable DRM information box left out.
  // Basis: 3GPP TS 33.246 V19.0.0, clause 6.6.3.2.
  Bytes odfs_content;
  odfs_content.push_back(0x01);  // HMAC-SHA1
  const Bytes signature = hmac_sha1(_keys.authentication, dcf);
  odfs_content.insert(odfs_content.end(), signature.begin(), signature.end());
  const Bytes mdri = box("mdri", full_box("odfs", odfs_content));
  dcf.insert(dcf.end(), mdri.begin(), mdri.end());
  return dcf;
}

}
