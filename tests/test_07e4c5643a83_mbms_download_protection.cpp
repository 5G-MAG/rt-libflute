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
// is the library's: the DCF that wraps an object, and the keys that the MTK gives. The DCF written by MbmsDownloadProtection is taken
// apart here with OpenSSL and a parser of the test's own, and the keys are those of an implementation of RFC 3830 clause 4.1 made apart
// in Python (the known answers below), so that the library is not checked against itself.
//
// TS 33.246 V19.0.0 clause 6.6.3.2: "When it is required to protect MBMS download data, OMA DRM V2.0 DCF as defined in OMA DRM V2.0 DCF [15] shall be used."
//
// TS 33.246 V19.0.0 clause 6.6.3.2: "MBMS download data are therefore indicated by minor version 0x00000002 in a DCF."
//
// TS 33.246 V19.0.0 clause 6.6.3.2: "OMA DRM Rights Objects are not utilized."
//
// TS 33.246 V19.0.0 clause 6.6.3.2: "The range of data for the HMAC calculation shall be according to section 5.3 of OMA DRM V2.0 DCF [15]."
//
// TS 33.246 V19.0.0 clause 6.6.3.2: "KeyID is the base64 encoded concatenation (Key Domain ID || MSK ID || MTK ID)."
//
// TS 33.246 V19.0.0 clause 6.5.4: "In case of download service, key derivation as defined in section 4.1.3 of RFC 3820 [9] shall be used to derive authentication and encryption keys from MTK in the ME using the constants for authentication and encryption keys defined in table 4.1.3 of RFC 3830 [9]."
//
// TS 33.246 V19.0.0 clause 6.5.4: "The derived authentication and encryption keys shall be provided to the download protection protocol."
//
// The layout of the DCF is that of OMA-TS-DRM-DCF-V2_0-20060303-A (OMA DRM Content Format, Approved Version 2.0): the File Type box with the brand
// odcf and minor version 2 (clause 6.2.2); the OMA DRM Container box (odrm), a FullBox whose size is 1 and whose 64 bit size follows (clause 6.3.1), with the
// Discrete Media headers box (odhe, clause 6.3.2: the length and the text of the content type, then the Common Headers box ohdr of clause 5.2.1 with
// EncryptionMethod AES_128_CBC 0x01, PaddingScheme RFC_2630 0x01, the PlaintextLength, the ContentID and the extended headers) and the Content Object box (odda, a
// FullBox with a 64 bit size, clause 6.3.3, the data length that includes the IV, then the IV and the ciphertext); the Mutable DRM information box (mdri, clause
// 5.2.4) after the container, with the OMADRMSignature (odfs: SignatureMethod 0x01 for HMAC-SHA1, then the HMAC) that 33.246 clause 6.6.3.2 defines. The HMAC is
// over the DCF from its beginning to the end of the last container, the Mutable DRM information box ignored (clause 5.3).
//
// The keys: RFC 3830 clause 4.1.3 has the label constant || cs_id || csb_id || RAND, the constant 0x15798CEF for the encryption key and 0x1B5C7973 for the
// authentication key; clause 6.5.4 of TS 33.246 sets cs_id to zero, which is one octet because RFC 3830 clause 4.1.1 has the cs_id as an 8 bit unsigned integer.

#include <gtest/gtest.h>

#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <array>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include "MbmsDownloadProtection.h"

namespace
{
  using Bytes = std::vector<uint8_t>;
  using LibFlute::MbmsDownloadProtection;

  Bytes from_hex(const std::string& hex)
  {
    Bytes out;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) out.push_back(static_cast<uint8_t>(std::stoi(hex.substr(i, 2), nullptr, 16)));
    return out;
  }

  Bytes sequence(size_t n, uint8_t first = 0)
  {
    Bytes out(n);
    for (size_t i = 0; i < n; i++) out[i] = static_cast<uint8_t>(first + i);
    return out;
  }

  MbmsDownloadProtection::Mtk test_mtk()
  {
    MbmsDownloadProtection::Mtk mtk;
    mtk.key_domain_id = {0x13, 0x00, 0x62};
    mtk.msk_id = 0x00010002;
    mtk.mtk_id = 7;
    mtk.key = sequence(16);
    mtk.csb_id = 0x01020304;
    mtk.rand = Bytes(16, 0xaa);
    return mtk;
  }

  // What the keys of test_mtk() are, from an implementation of RFC 3830 clause 4.1 in Python made apart from the library (hmac and hashlib).
  const char* const known_encryption_key = "2de51d3f4221c66b36566c38c9f3a328";
  const char* const known_authentication_key = "13ce782f4e6098ec38ebda1809f33cfaf48909f0";
  // The PRF over an input key of 32 octets (two blocks of the 256 bits that clause 4.1.2 cuts the key into counts one) and its 128 bit and 160 bit outputs for the same label.
  const char* const known_encryption_key_32 = "ba5abe685344e6a4447d0b2f44e4d090";
  const char* const known_authentication_key_32 = "dd8584ef50d08f45e20d57c316faf11f8e81bc17";
  // 400 bits of output for the constant of a TEK (0x2AD01C64): three blocks of the P function, the last one cut.
  const char* const known_tek_400 = "72bb63196bb016b185b266044db6ceb5985371764987ffe93890b6b1a7e0cebcbb9a2c4fbd9790f925754a2992572d165349";

  Bytes label(uint32_t constant, const MbmsDownloadProtection::Mtk& mtk)
  {
    Bytes out = {static_cast<uint8_t>(constant >> 24), static_cast<uint8_t>(constant >> 16), static_cast<uint8_t>(constant >> 8), static_cast<uint8_t>(constant), 0x00,
                 static_cast<uint8_t>(mtk.csb_id >> 24), static_cast<uint8_t>(mtk.csb_id >> 16), static_cast<uint8_t>(mtk.csb_id >> 8), static_cast<uint8_t>(mtk.csb_id)};
    out.insert(out.end(), mtk.rand.begin(), mtk.rand.end());
    return out;
  }

  uint64_t be(const Bytes& b, size_t at, size_t n)
  {
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) v = (v << 8) | b.at(at + i);
    return v;
  }

  std::string text(const Bytes& b, size_t at, size_t n) { return std::string(b.begin() + at, b.begin() + at + n); }

  // The DCF taken apart, as far as the test needs.
  struct Parsed {
    size_t ftyp_size = 0;
    std::string major_brand, compatible_brand;
    uint32_t minor_version = 0;
    uint32_t odrm_small_size = 0;
    uint64_t odrm_large_size = 0;
    size_t odrm_end = 0;
    std::string content_type;
    uint8_t encryption_method = 0xff, padding_scheme = 0xff;
    uint64_t plaintext_length = 0;
    std::string content_id, rights_issuer_url, textual_headers;
    Bytes extended_headers;
    uint32_t odda_small_size = 0;
    uint64_t odda_large_size = 0;
    uint64_t data_length = 0;
    Bytes data;   // IV and ciphertext
    std::string mdri_type, odfs_type;
    uint8_t signature_method = 0xff;
    Bytes signature;
    size_t total = 0;
  };

  Parsed parse(const Bytes& dcf)
  {
    Parsed p;
    p.ftyp_size = be(dcf, 0, 4);
    EXPECT_EQ(text(dcf, 4, 4), "ftyp");
    p.major_brand = text(dcf, 8, 4);
    p.minor_version = static_cast<uint32_t>(be(dcf, 12, 4));
    p.compatible_brand = text(dcf, 16, 4);
    size_t at = 20;
    p.odrm_small_size = static_cast<uint32_t>(be(dcf, at, 4));
    EXPECT_EQ(text(dcf, at + 4, 4), "odrm");
    p.odrm_large_size = be(dcf, at + 8, 8);
    EXPECT_EQ(be(dcf, at + 16, 4), 0u) << "odrm version and flags";
    p.odrm_end = at + p.odrm_large_size;
    size_t in = at + 20;
    // odhe, a box with a 32 bit size
    const size_t odhe_size = be(dcf, in, 4);
    EXPECT_EQ(text(dcf, in + 4, 4), "odhe");
    EXPECT_EQ(be(dcf, in + 8, 4), 0u) << "odhe version and flags";
    const size_t content_type_length = dcf.at(in + 12);
    p.content_type = text(dcf, in + 13, content_type_length);
    size_t oh = in + 13 + content_type_length;
    const size_t ohdr_size = be(dcf, oh, 4);
    EXPECT_EQ(text(dcf, oh + 4, 4), "ohdr");
    EXPECT_EQ(be(dcf, oh + 8, 4), 0u) << "ohdr version and flags";
    EXPECT_EQ(in + odhe_size, oh + ohdr_size) << "the Common Headers box ends the Discrete Media headers box";
    p.encryption_method = dcf.at(oh + 12);
    p.padding_scheme = dcf.at(oh + 13);
    p.plaintext_length = be(dcf, oh + 14, 8);
    const size_t content_id_length = be(dcf, oh + 22, 2);
    const size_t rights_issuer_length = be(dcf, oh + 24, 2);
    const size_t textual_length = be(dcf, oh + 26, 2);
    size_t field = oh + 28;
    p.content_id = text(dcf, field, content_id_length);
    field += content_id_length;
    p.rights_issuer_url = text(dcf, field, rights_issuer_length);
    field += rights_issuer_length;
    p.textual_headers = text(dcf, field, textual_length);
    field += textual_length;
    p.extended_headers.assign(dcf.begin() + field, dcf.begin() + oh + ohdr_size);
    // odda, a box whose size is 1 and whose 64 bit size follows
    size_t od = in + odhe_size;
    p.odda_small_size = static_cast<uint32_t>(be(dcf, od, 4));
    EXPECT_EQ(text(dcf, od + 4, 4), "odda");
    p.odda_large_size = be(dcf, od + 8, 8);
    EXPECT_EQ(be(dcf, od + 16, 4), 0u) << "odda version and flags";
    p.data_length = be(dcf, od + 20, 8);
    p.data.assign(dcf.begin() + od + 28, dcf.begin() + od + 28 + p.data_length);
    EXPECT_EQ(od + p.odda_large_size, p.odrm_end) << "the Content Object box ends the container";
    EXPECT_EQ(od + 28 + p.data_length, p.odrm_end);
    // mdri and odfs
    size_t md = p.odrm_end;
    const size_t mdri_size = be(dcf, md, 4);
    p.mdri_type = text(dcf, md + 4, 4);
    const size_t odfs_size = be(dcf, md + 8, 4);
    p.odfs_type = text(dcf, md + 12, 4);
    EXPECT_EQ(be(dcf, md + 16, 4), 0u) << "odfs version and flags";
    p.signature_method = dcf.at(md + 20);
    p.signature.assign(dcf.begin() + md + 21, dcf.begin() + md + 8 + odfs_size);
    EXPECT_EQ(mdri_size, 8 + odfs_size);
    p.total = md + mdri_size;
    return p;
  }

  Bytes hmac_sha1(const Bytes& key, const uint8_t* data, size_t n)
  {
    Bytes out(20);
    unsigned int len = 0;
    HMAC(EVP_sha1(), key.data(), static_cast<int>(key.size()), data, n, out.data(), &len);
    EXPECT_EQ(len, 20u);
    return out;
  }

  // The decryption of the IV and ciphertext by OpenSSL, the padding of RFC 2630 taken off by it.
  bool decrypt(const Bytes& key, const Bytes& iv_and_ciphertext, Bytes& plain)
  {
    if (iv_and_ciphertext.size() < 32) return false;
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    plain.assign(iv_and_ciphertext.size(), 0);
    int a = 0, b = 0;
    const bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_128_cbc(), nullptr, key.data(), iv_and_ciphertext.data()) == 1 &&
                    EVP_DecryptUpdate(ctx, plain.data(), &a, iv_and_ciphertext.data() + 16, static_cast<int>(iv_and_ciphertext.size() - 16)) == 1 &&
                    EVP_DecryptFinal_ex(ctx, plain.data() + a, &b) == 1;
    EVP_CIPHER_CTX_free(ctx);
    if (ok) plain.resize(static_cast<size_t>(a + b));
    return ok;
  }
}

// The keys are those of RFC 3830 clause 4.1.3 and no others.
TEST(MbmsDownloadProtectionKeys, MatchTheKnownAnswers)
{
  const auto mtk = test_mtk();
  const auto keys = MbmsDownloadProtection::derive_keys(mtk);
  EXPECT_EQ(keys.encryption, from_hex(known_encryption_key));
  EXPECT_EQ(keys.authentication, from_hex(known_authentication_key));
}

TEST(MbmsDownloadProtectionKeys, PrfOverAnInputKeyOfMoreThanOneBlock)
{
  auto mtk = test_mtk();
  mtk.key = sequence(32);
  EXPECT_EQ(MbmsDownloadProtection::prf(mtk.key, label(0x15798CEF, mtk), 128), from_hex(known_encryption_key_32));
  EXPECT_EQ(MbmsDownloadProtection::prf(mtk.key, label(0x1B5C7973, mtk), 160), from_hex(known_authentication_key_32));
}

TEST(MbmsDownloadProtectionKeys, PrfOutputLongerThanOneHash)
{
  const auto mtk = test_mtk();
  const auto out = MbmsDownloadProtection::prf(mtk.key, label(0x2AD01C64, mtk), 400);
  EXPECT_EQ(out, from_hex(known_tek_400));
  EXPECT_EQ(out.size(), 50u);
}

// What the label is made of is each of its parts: another csb_id, RAND or MTK gives other keys.
TEST(MbmsDownloadProtectionKeys, EachInputChangesTheKeys)
{
  const auto base = MbmsDownloadProtection::derive_keys(test_mtk());
  auto other = test_mtk();
  other.csb_id++;
  EXPECT_NE(MbmsDownloadProtection::derive_keys(other).encryption, base.encryption);
  other = test_mtk();
  other.rand[15] ^= 1;
  EXPECT_NE(MbmsDownloadProtection::derive_keys(other).authentication, base.authentication);
  other = test_mtk();
  other.key[0] ^= 1;
  EXPECT_NE(MbmsDownloadProtection::derive_keys(other).encryption, base.encryption);
  EXPECT_EQ(base.encryption.size(), 16u);
  EXPECT_EQ(base.authentication.size(), 20u);
}

TEST(MbmsDownloadProtectionKeys, KeyIdIsTheBase64OfDomainMskAndMtkIds)
{
  EXPECT_EQ(MbmsDownloadProtection::key_id(test_mtk()), "EwBiAAEAAgAH");
  EXPECT_EQ(MbmsDownloadProtection(test_mtk()).key_id(), "EwBiAAEAAgAH");
}

TEST(MbmsDownloadProtectionKeys, AnMtkOfAnotherLengthIsRefused)
{
  auto mtk = test_mtk();
  mtk.key = sequence(15);
  EXPECT_THROW(MbmsDownloadProtection{mtk}, std::invalid_argument);
  mtk = test_mtk();
  mtk.rand.clear();
  EXPECT_THROW(MbmsDownloadProtection{mtk}, std::invalid_argument);
}

// The DCF of an object is what the specifications say, and opens with the keys of the MTK.
class MbmsDownloadProtectionDcf : public ::testing::TestWithParam<size_t> {};

TEST_P(MbmsDownloadProtectionDcf, IsADcfOfMinorVersionTwoThatOpensWithTheKeysOfTheMtk)
{
  const size_t length = GetParam();
  const Bytes plain = sequence(length, 3);
  const auto mtk = test_mtk();
  const MbmsDownloadProtection protection(mtk);
  const Bytes dcf = protection.protect("text/html", plain.data(), length, "cid:object-1@example.invalid");
  const Parsed p = parse(dcf);

  // the File Type box
  EXPECT_EQ(p.ftyp_size, 20u);
  EXPECT_EQ(p.major_brand, "odcf");
  EXPECT_EQ(p.minor_version, 2u);
  EXPECT_EQ(p.compatible_brand, "odcf");
  // the container
  EXPECT_EQ(p.odrm_small_size, 1u);
  EXPECT_EQ(p.odda_small_size, 1u);
  EXPECT_EQ(p.content_type, "text/html");
  EXPECT_EQ(p.encryption_method, 0x01);
  EXPECT_EQ(p.padding_scheme, 0x01);
  EXPECT_EQ(p.plaintext_length, length);
  EXPECT_EQ(p.content_id, "cid:object-1@example.invalid");
  EXPECT_TRUE(p.rights_issuer_url.empty()) << "no Rights Object, the key issuer is not the Rights Issuer";
  EXPECT_TRUE(p.textual_headers.empty());
  EXPECT_TRUE(p.extended_headers.empty());
  // the data: IV, then whole blocks, with the padding that 16 octets always get
  EXPECT_EQ(p.data_length, 16 + (length / 16 + 1) * 16);
  // the mutable box with the signature
  EXPECT_EQ(p.mdri_type, "mdri");
  EXPECT_EQ(p.odfs_type, "odfs");
  EXPECT_EQ(p.signature_method, 0x01);
  EXPECT_EQ(p.signature.size(), 20u);
  EXPECT_EQ(p.total, dcf.size());

  // the signature is the HMAC-SHA1 under the authentication key over the DCF up to the end of the container
  const Bytes authentication = from_hex(known_authentication_key);
  EXPECT_EQ(p.signature, hmac_sha1(authentication, dcf.data(), p.odrm_end));
  // and the data decrypt, under the encryption key, to what was given
  Bytes decrypted;
  ASSERT_TRUE(decrypt(from_hex(known_encryption_key), p.data, decrypted));
  EXPECT_EQ(decrypted, plain);
}

INSTANTIATE_TEST_SUITE_P(Lengths, MbmsDownloadProtectionDcf, ::testing::Values(0u, 1u, 15u, 16u, 17u, 31u, 32u, 1000u, 65536u));

TEST(MbmsDownloadProtectionDcfBox, ExtendedHeadersAreWrittenAsGivenAtTheEndOfTheCommonHeaders)
{
  const Bytes extended = {0x00, 0x00, 0x00, 0x0c, 'x', 'x', 'x', 'x', 1, 2, 3, 4};
  const MbmsDownloadProtection protection(test_mtk(), extended);
  const Bytes plain = sequence(40);
  const Bytes dcf = protection.protect("application/xml", plain.data(), plain.size());
  const Parsed p = parse(dcf);
  EXPECT_EQ(p.extended_headers, extended);
  // they are part of what the signature covers
  EXPECT_EQ(p.signature, hmac_sha1(from_hex(known_authentication_key), dcf.data(), p.odrm_end));
}

TEST(MbmsDownloadProtectionDcfBox, ContentIdIsMadeWhenNoneIsGivenAndIsACidUrlThatDiffersFromOneObjectToAnother)
{
  const MbmsDownloadProtection protection(test_mtk());
  const Bytes plain = sequence(8);
  const Parsed a = parse(protection.protect("text/plain", plain.data(), plain.size()));
  const Parsed b = parse(protection.protect("text/plain", plain.data(), plain.size()));
  EXPECT_EQ(a.content_id.substr(0, 4), "cid:");
  EXPECT_NE(a.content_id.find('@'), std::string::npos);
  EXPECT_NE(a.content_id, b.content_id);
  EXPECT_NE(a.data, b.data) << "a fresh IV for each object";
}

TEST(MbmsDownloadProtectionDcfBox, TheSignatureDoesNotVerifyAfterTheSmallestChange)
{
  const MbmsDownloadProtection protection(test_mtk());
  const Bytes plain = sequence(100);
  Bytes dcf = protection.protect("application/octet-stream", plain.data(), plain.size());
  const Parsed p = parse(dcf);
  dcf[p.odrm_end - 1] ^= 0x01;
  EXPECT_NE(p.signature, hmac_sha1(from_hex(known_authentication_key), dcf.data(), p.odrm_end));
}

TEST(MbmsDownloadProtectionDcfBox, ContentTypeIsOneToTwoHundredFiftyFiveOctets)
{
  const MbmsDownloadProtection protection(test_mtk());
  const Bytes plain = sequence(4);
  EXPECT_THROW(protection.protect("", plain.data(), plain.size()), std::invalid_argument);
  EXPECT_THROW(protection.protect(std::string(256, 'a'), plain.data(), plain.size()), std::invalid_argument);
  EXPECT_NO_THROW(protection.protect(std::string(255, 'a'), plain.data(), plain.size()));
}
