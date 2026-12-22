// libflute - FLUTE/ALC library
//
// Copyright (C) 2026 5G-MAG Association (Jordi J. Gimenez <gimenez@5g-mag.com>)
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
#include <cstdint>
#include <vector>

namespace LibFlute {

/// Shared shape of a per-source-block FEC codec, implemented by
/// Raptor::RaptorCodec (RFC 5053). Lets File hold this behind a polymorphic
/// interface rather than a Raptor-specific one directly, so a future scheme
/// can slot in alongside it without changing File's own bookkeeping.
class FecBlockCodec {
  public:
    virtual ~FecBlockCodec() = default;

    /// Encoder: solve for the intermediate symbols given all K source
    /// symbols (each the same fixed length).
    virtual std::vector<std::vector<uint8_t>> compute_intermediate_symbols(
        const std::vector<std::vector<uint8_t>>& source_symbols) = 0;

    /// Produce the encoding symbol for ESI `esi` (source or repair) from
    /// already-computed intermediate symbols.
    virtual std::vector<uint8_t> generate_encoding_symbol(
        uint32_t esi, const std::vector<std::vector<uint8_t>>& intermediate_symbols) const = 0;

    /// Decoder: register one received encoding symbol. Returns true if it
    /// was independent of everything received so far.
    virtual bool add_received_symbol(uint32_t esi, const std::vector<uint8_t>& data) = 0;

    virtual bool can_decode() const = 0;
    virtual uint32_t symbols_needed() const = 0;

    /// Decoder: once can_decode(), recover all K source symbols.
    virtual std::vector<std::vector<uint8_t>> decode_source_symbols() = 0;

    /// Decoder: of the source symbols named by `missing_source_esis` (ESIs below K that have not been received), the
    /// fewest that, together with every symbol received so far, let the decoder recover the block. This is what a client
    /// asks an object repair server for. The default is every one of them, which always suffices; a scheme overrides it
    /// when the symbols it has already received (repair symbols included) reduce the number of source symbols it needs.
    virtual std::vector<uint32_t> minimal_source_symbols_for_recovery(const std::vector<uint32_t>& missing_source_esis) const {
      return missing_source_esis;
    }
};

} // namespace LibFlute
