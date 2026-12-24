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
#include <deque>
#include <map>
#include <optional>
#include <vector>

namespace LibFlute {
namespace PacketFec {

/// The MBMS FEC scheme for packet flows: the fully-specified FEC scheme of RFC 6681 section 6 with FEC Scheme ID 1 (Raptor of RFC 5053),
/// which TS 26.346 clause 8.2.2 gives to the UDP flows of the streaming and transparent delivery methods. The module builds the FEC source
/// packets and FEC repair packets of the sender, and recovers the lost packets at the receiver; what it knows nothing of is the sockets, the
/// UDP headers, the Session Description and the timing, which belong to whoever sends and receives the packets.
///
/// Source Block Number, Encoding Symbol ID and Source Block Length are the 16-bit fields of payload ID format A, the one that TS 26.346
/// clauses 8.2.2.9 and 8.2.2.10 use. All fields are in network byte order.

/// RFC 5053 clause 5.7: the number of source symbols of a Raptor source block is at least 4.
constexpr uint32_t MIN_SOURCE_BLOCK_LENGTH = 4;
/// RFC 6681 clause 6.2.1.2: the maximum source block length is less than 8192 for FEC Scheme 1.
constexpr uint32_t MAX_SOURCE_BLOCK_LENGTH = 8191;
/// The Source FEC Payload ID, format A, which follows the ADU in a FEC source packet: SBN (16 bits) and ESI (16 bits).
constexpr size_t SOURCE_FEC_PAYLOAD_ID_LENGTH = 4;
/// The Repair FEC Payload ID, format A, which starts a FEC repair packet: SBN (16 bits), ESI (16 bits) and SBL (16 bits).
constexpr size_t REPAIR_FEC_PAYLOAD_ID_LENGTH = 6;
/// The octets of an ADU that the source block holds besides the ADU itself: the flow identifier F (1 octet) and the length L (2 octets).
constexpr size_t ADU_INFORMATION_LENGTH = 3;

/// The FEC Object Transmission Information of the MBMS FEC scheme: the first four octets of the FEC-Scheme-Specific Information, which are the
/// symbol size T and the maximum source block length MSBL, 16 bits each (the P octet that selects payload ID format B is left out).
struct Oti {
  uint16_t symbol_size = 0;
  uint16_t max_source_block_length = 0;

  /// Throws std::invalid_argument when T is zero or MSBL is not in [MIN_SOURCE_BLOCK_LENGTH, MAX_SOURCE_BLOCK_LENGTH].
  void validate() const;
  std::array<uint8_t, 4> serialize() const;
  /// Throws std::invalid_argument when fewer than four octets are given or the values are not valid.
  static Oti parse(const uint8_t* data, size_t length);
};

/// The sender: places the original UDP packets (Application Data Units) in a source block, one after the other, and sends each as a FEC source
/// packet; when the block is complete, finish() gives the FEC repair packets of it and the next block begins. The caller decides when a block
/// is complete, for instance when the next packet no longer fits (fits()) or when the time that a block may take has passed.
class Encoder {
 public:
  /// @param first_source_block_number the Source Block Number of the first block; the numbers are allocated sequentially and wrap to zero after 65535.
  explicit Encoder(const Oti& oti, uint16_t first_source_block_number = 0);

  uint16_t source_block_number() const { return _sbn; }
  /// The number of source symbols the current source block holds.
  uint32_t source_block_length() const { return _symbols; }
  bool empty() const { return _symbols == 0; }

  /// The number of source symbols that an ADU of \p adu_length octets takes in the source block: the smallest s with s * T >= adu_length + 3.
  uint32_t symbols_of(size_t adu_length) const;
  /// Whether an ADU of \p adu_length octets can be added to the current block without the block exceeding the maximum source block length.
  bool fits(size_t adu_length) const;

  /// Places an ADU of the flow \p flow_id in the current source block and returns the UDP payload of its FEC source packet: the ADU followed by
  /// the Source FEC Payload ID. Throws std::length_error when the ADU does not fit (fits() tells), which includes an ADU that no block can hold.
  std::vector<uint8_t> add(uint8_t flow_id, const uint8_t* payload, size_t length);

  /// The source block as it stands: the ADUs of the source block, each as its flow identifier, its length, itself and the padding that takes it up to
  /// the end of its last symbol (RFC 6681 clause 5).
  const std::vector<uint8_t>& source_block() const { return _block; }

  /// Closes the current source block and returns the UDP payloads of its FEC repair packets: \p repair_symbols repair symbols, \p symbols_per_packet
  /// to a packet (the last packet has the rest), each packet with the Repair FEC Payload ID of the first repair symbol in it. A block of fewer
  /// source symbols than Raptor has a code for is not protected: the answer is one empty repair packet, only the Repair FEC Payload ID, which tells
  /// the receiver the length of the block. The next source block is then the one after.
  std::vector<std::vector<uint8_t>> finish(uint32_t repair_symbols, uint32_t symbols_per_packet = 1);

 private:
  Oti _oti;
  uint16_t _sbn;
  uint32_t _symbols = 0;
  std::vector<uint8_t> _block;
};

/// The receiver: takes the FEC source packets and FEC repair packets as they arrive, in any order and with any losses, and gives back the Application
/// Data Units that were lost and can be recovered. The ADUs that arrived as FEC source packets are not returned: the caller has them.
class Decoder {
 public:
  /// An ADU recovered from the repair symbols.
  struct Recovered {
    uint16_t source_block_number;
    uint16_t encoding_symbol_id;  ///< the starting symbol index of the ADU in its source block
    uint8_t flow_id;
    std::vector<uint8_t> payload;
  };

  /// @param max_open_source_blocks how many source blocks are kept at the same time; the one that has been open longest is dropped when another is begun.
  explicit Decoder(const Oti& oti, size_t max_open_source_blocks = 16);

  /// A FEC source packet: the UDP payload (the ADU followed by the Source FEC Payload ID) and the identifier of the flow it arrived on. A packet that
  /// is too short to hold the Source FEC Payload ID is dropped.
  std::vector<Recovered> add_source_packet(uint8_t flow_id, const uint8_t* packet, size_t length);

  /// A FEC repair packet: the UDP payload (the Repair FEC Payload ID followed by repair symbols). A packet whose length is not that of the Repair FEC
  /// Payload ID and whole symbols, one that says a block longer than the maximum source block length, and one whose Encoding Symbol ID is that of
  /// a source symbol are dropped.
  std::vector<Recovered> add_repair_packet(const uint8_t* packet, size_t length);

 private:
  struct Source {
    uint8_t flow_id;
    std::vector<uint8_t> adu;
  };
  struct Block {
    std::map<uint16_t, Source> sources;                 ///< by the ESI of the first symbol of the ADU
    std::map<uint32_t, std::vector<uint8_t>> repairs;   ///< by the ESI of the repair symbol
    std::optional<uint32_t> length;                     ///< the number of source symbols (SBL), once a repair packet has said
    bool done = false;                                  ///< nothing more is to be recovered from this block
  };

  Block& block_of(uint16_t sbn);
  std::vector<Recovered> try_to_recover(uint16_t sbn, Block& block);

  Oti _oti;
  size_t _max_open;
  std::map<uint16_t, Block> _blocks;
  std::deque<uint16_t> _order;  ///< the numbers of the open blocks, the one that was begun first at the front
};

} // namespace PacketFec
} // namespace LibFlute
