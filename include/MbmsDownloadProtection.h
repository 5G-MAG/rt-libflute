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
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace LibFlute {

  /**
   *  The protection of MBMS download data (an object of a FLUTE session, or the FDT Instance) with an MBMS Traffic Key.
   *
   *  3GPP TS 33.246 clause 6.6.3.2 has MBMS download data protected with an OMA DRM V2.0 DCF (OMA-TS-DRM-DCF-V2_0-20060303-A):
   *  minor version 2, no Rights Object, the keys derived from the MTK, an OMADRMSignature (HMAC-SHA1) in the Mutable DRM
   *  information box over the range that clause 5.3 of the DCF specification gives. The keys are derived as RFC 3830 clause
   *  4.1.3 says, with a cs_id of zero (TS 33.246 clause 6.5.4). This class holds one MTK and writes DCFs under it.
   *
   *  What it does not write is the OMABCASTKeyInfoBox ('obki') that TS 33.246 clause 6.6.3.2 puts in the extended headers,
   *  because its syntax is in OMA DRM XBS, which is not part of the texts this library was written from. The caller that has
   *  the box gives it as bytes (extended_headers of the constructor) and it is written unchanged into the common headers.
   *  key_id() gives the KeyID that the box carries.
   *
   *  The class has no state that changes after construction, and may be used from any thread.
   */
  class MbmsDownloadProtection {
    public:
      /** The media type of the object that protect() makes: OMA-TS-DRM-DCF-V2_0-20060303-A clause 6.1. */
      static constexpr const char* media_type = "application/vnd.oma.drm.dcf";

      /** The MTK, what identifies it, and what the key derivation takes besides. */
      struct Mtk {
        std::array<uint8_t, 3> key_domain_id{};   ///< MCC || MNC, TS 33.246 clause 6.3.2.1
        uint32_t msk_id = 0;                      ///< the 4 octets of the MSK ID, TS 33.246 clause 6.3.2.1
        uint16_t mtk_id = 0;                      ///< TS 33.246 clause 6.3.3.1
        std::vector<uint8_t> key;                 ///< the MTK itself (16 octets in MBMS)
        uint32_t csb_id = 0;                      ///< the CSB ID of the common header of the MTK message
        std::vector<uint8_t> rand;                ///< the MIKEY-RAND that was sent with the MSK
      };

      /** The keys that the download protection protocol takes. */
      struct Keys {
        std::vector<uint8_t> encryption;          ///< AES-128 key (16 octets)
        std::vector<uint8_t> authentication;      ///< HMAC-SHA1 key (20 octets)
      };

      /**
       *  The default PRF of MIKEY: RFC 3830 clause 4.1.2.
       *
       *  @param inkey The input key
       *  @param label The label
       *  @param outkey_bits The length of the output key in bits
       *  @return The output key, the outkey_bits most significant bits of the PRF (rounded up to whole octets)
       */
      static std::vector<uint8_t> prf(const std::vector<uint8_t>& inkey, const std::vector<uint8_t>& label, size_t outkey_bits);

      /**
       *  The authentication and the encryption key of the MTK: RFC 3830 clause 4.1.3 with the label constant || cs_id ||
       *  csb_id || RAND, the constants of its table 4.1.3 and a cs_id of zero (TS 33.246 clause 6.5.4).
       */
      static Keys derive_keys(const Mtk& mtk);

      /** The KeyID of the MTK: the base64 encoding of Key Domain ID || MSK ID || MTK ID (TS 33.246 clause 6.6.3.2). */
      static std::string key_id(const Mtk& mtk);

      /**
       *  @param mtk The MTK to protect with
       *  @param extended_headers The boxes for the ExtendedHeaders field of the common headers (the 'obki' box), written as
       *                          they are given; none by default
       *  @throws std::invalid_argument when the MTK is not 16 octets or the RAND is empty
       */
      explicit MbmsDownloadProtection(Mtk mtk, std::vector<uint8_t> extended_headers = {});

      /** The KeyID of the MTK this protects with. */
      std::string key_id() const { return key_id(_mtk); }

      /**
       *  Wrap data in a DCF: the AES-128-CBC encryption of the data under the encryption key, with a fresh IV that prefixes
       *  the ciphertext, the OMADRMSignature of the container in the Mutable DRM information box.
       *
       *  @param content_type The media type of the data (what the DCF's ContentType says)
       *  @param data The data
       *  @param length The length of the data
       *  @param content_id The ContentID (a cid-url, RFC 2392) of the container; one is made when it is empty
       *  @return The octets of the DCF
       */
      std::vector<uint8_t> protect(const std::string& content_type, const uint8_t* data, size_t length, const std::string& content_id = "") const;

      /** As above with the IV given (for tests that need to know it); the IV is 16 octets. */
      std::vector<uint8_t> protect_with_iv(const std::string& content_type, const uint8_t* data, size_t length,
                                           const std::string& content_id, const std::array<uint8_t, 16>& iv) const;

    private:
      Mtk _mtk;
      Keys _keys;
      std::vector<uint8_t> _extended_headers;
  };

}
