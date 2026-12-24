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
#include "fec/PacketFec.h"

#include <algorithm>
#include <stdexcept>
#include <string>

#include "fec/RaptorCodec.h"

namespace LibFlute {
namespace PacketFec {

namespace {

void put16(std::vector<uint8_t>& out, uint16_t value) {
  out.push_back(static_cast<uint8_t>(value >> 8));
  out.push_back(static_cast<uint8_t>(value & 0xff));
}

uint16_t get16(const uint8_t* data) { return static_cast<uint16_t>((data[0] << 8) | data[1]); }

/// The number of symbols of size \p symbol_size that an ADU of \p adu_length octets takes: the smallest s with s * T >= l + 3.
uint32_t symbols_for(size_t adu_length, uint32_t symbol_size) {
  return static_cast<uint32_t>((adu_length + ADU_INFORMATION_LENGTH + symbol_size - 1) / symbol_size);
}

/// The ADU information and the ADU, with the padding that takes them up to the end of the last symbol (RFC 6681 clause 5).
void append_adu_information(std::vector<uint8_t>& block, uint8_t flow_id, const uint8_t* payload, size_t length, uint32_t symbol_size) {
  const size_t size = static_cast<size_t>(symbols_for(length, symbol_size)) * symbol_size;
  block.push_back(flow_id);
  put16(block, static_cast<uint16_t>(length));
  block.insert(block.end(), payload, payload + length);
  block.resize(block.size() + size - (length + ADU_INFORMATION_LENGTH), 0);
}

} // namespace

void Oti::validate() const {
  if (symbol_size == 0) throw std::invalid_argument("the symbol size T of the MBMS FEC scheme is zero");
  if (max_source_block_length < MIN_SOURCE_BLOCK_LENGTH || max_source_block_length > MAX_SOURCE_BLOCK_LENGTH) {
    throw std::invalid_argument("the maximum source block length of the MBMS FEC scheme is not in [" + std::to_string(MIN_SOURCE_BLOCK_LENGTH) + ", " +
                                std::to_string(MAX_SOURCE_BLOCK_LENGTH) + "]");
  }
}

std::array<uint8_t, 4> Oti::serialize() const {
  validate();
  return {static_cast<uint8_t>(symbol_size >> 8), static_cast<uint8_t>(symbol_size & 0xff), static_cast<uint8_t>(max_source_block_length >> 8),
          static_cast<uint8_t>(max_source_block_length & 0xff)};
}

Oti Oti::parse(const uint8_t* data, size_t length) {
  if (length < 4) throw std::invalid_argument("the FEC Object Transmission Information of the MBMS FEC scheme is four octets");
  Oti oti;
  oti.symbol_size = get16(data);
  oti.max_source_block_length = get16(data + 2);
  oti.validate();
  return oti;
}

Encoder::Encoder(const Oti& oti, uint16_t first_source_block_number) : _oti(oti), _sbn(first_source_block_number) { _oti.validate(); }

uint32_t Encoder::symbols_of(size_t adu_length) const { return symbols_for(adu_length, _oti.symbol_size); }

bool Encoder::fits(size_t adu_length) const {
  if (adu_length > 0xffff) return false;
  return static_cast<size_t>(_symbols) + symbols_of(adu_length) <= _oti.max_source_block_length;
}

std::vector<uint8_t> Encoder::add(uint8_t flow_id, const uint8_t* payload, size_t length) {
  if (!fits(length)) throw std::length_error("the ADU does not fit in the source block");
  const uint16_t esi = static_cast<uint16_t>(_symbols);
  append_adu_information(_block, flow_id, payload, length, _oti.symbol_size);
  _symbols += symbols_of(length);

  std::vector<uint8_t> packet(payload, payload + length);
  put16(packet, _sbn);
  put16(packet, esi);
  return packet;
}

std::vector<std::vector<uint8_t>> Encoder::finish(uint32_t repair_symbols, uint32_t symbols_per_packet) {
  if (symbols_per_packet == 0) throw std::invalid_argument("a repair packet holds at least one repair symbol");
  std::vector<std::vector<uint8_t>> packets;
  if (_symbols == 0) return packets;
  const uint32_t K = _symbols;
  if (static_cast<uint64_t>(K) + repair_symbols > 0xffff) throw std::length_error("the Encoding Symbol IDs of the repair symbols do not fit in 16 bits");

  if (K < MIN_SOURCE_BLOCK_LENGTH || repair_symbols == 0) {
    /* No code to protect the block with: only the Repair FEC Payload ID, which tells the receiver how long the block is. */
    std::vector<uint8_t> empty;
    put16(empty, _sbn);
    put16(empty, static_cast<uint16_t>(K));
    put16(empty, static_cast<uint16_t>(K));
    packets.push_back(std::move(empty));
  } else {
    const size_t T = _oti.symbol_size;
    std::vector<std::vector<uint8_t>> source_symbols(K);
    for (uint32_t i = 0; i < K; i++) source_symbols[i].assign(_block.begin() + i * T, _block.begin() + (i + 1) * T);
    Raptor::RaptorCodec codec(K);
    const auto intermediate = codec.compute_intermediate_symbols(source_symbols);
    for (uint32_t first = 0; first < repair_symbols; first += symbols_per_packet) {
      const uint32_t count = std::min(symbols_per_packet, repair_symbols - first);
      std::vector<uint8_t> packet;
      put16(packet, _sbn);
      put16(packet, static_cast<uint16_t>(K + first));
      put16(packet, static_cast<uint16_t>(K));
      for (uint32_t j = 0; j < count; j++) {
        const auto symbol = codec.generate_encoding_symbol(K + first + j, intermediate);
        packet.insert(packet.end(), symbol.begin(), symbol.end());
      }
      packets.push_back(std::move(packet));
    }
  }

  _sbn = static_cast<uint16_t>(_sbn + 1);
  _symbols = 0;
  _block.clear();
  return packets;
}

Decoder::Decoder(const Oti& oti, size_t max_open_source_blocks) : _oti(oti), _max_open(std::max<size_t>(1, max_open_source_blocks)) { _oti.validate(); }

Decoder::Block& Decoder::block_of(uint16_t sbn) {
  auto found = _blocks.find(sbn);
  if (found != _blocks.end()) return found->second;
  while (_order.size() >= _max_open) {
    _blocks.erase(_order.front());
    _order.pop_front();
  }
  _order.push_back(sbn);
  return _blocks[sbn];
}

std::vector<Decoder::Recovered> Decoder::add_source_packet(uint8_t flow_id, const uint8_t* packet, size_t length) {
  if (length < SOURCE_FEC_PAYLOAD_ID_LENGTH) return {};
  const size_t adu_length = length - SOURCE_FEC_PAYLOAD_ID_LENGTH;
  if (adu_length > 0xffff) return {};
  const uint16_t sbn = get16(packet + adu_length);
  const uint16_t esi = get16(packet + adu_length + 2);
  Block& block = block_of(sbn);
  if (block.done) return {};
  block.sources[esi] = Source{flow_id, std::vector<uint8_t>(packet, packet + adu_length)};
  return try_to_recover(sbn, block);
}

std::vector<Decoder::Recovered> Decoder::add_repair_packet(const uint8_t* packet, size_t length) {
  if (length < REPAIR_FEC_PAYLOAD_ID_LENGTH) return {};
  const uint16_t sbn = get16(packet);
  const uint16_t esi = get16(packet + 2);
  const uint16_t sbl = get16(packet + 4);
  const size_t payload = length - REPAIR_FEC_PAYLOAD_ID_LENGTH;
  /* The Source Block Length of any packet shall not exceed the maximum source block length of the FEC Object Transmission Information. */
  if (sbl > _oti.max_source_block_length || payload % _oti.symbol_size != 0) return {};
  if (payload > 0 && esi < sbl) return {};
  Block& block = block_of(sbn);
  if (block.done) return {};
  if (block.length && *block.length != sbl) return {};
  block.length = sbl;
  for (size_t at = 0; at < payload; at += _oti.symbol_size) {
    const uint32_t symbol_esi = static_cast<uint32_t>(esi) + static_cast<uint32_t>(at / _oti.symbol_size);
    const uint8_t* data = packet + REPAIR_FEC_PAYLOAD_ID_LENGTH + at;
    block.repairs[symbol_esi] = std::vector<uint8_t>(data, data + _oti.symbol_size);
  }
  return try_to_recover(sbn, block);
}

std::vector<Decoder::Recovered> Decoder::try_to_recover(uint16_t sbn, Block& block) {
  std::vector<Recovered> recovered;
  if (block.done || !block.length) return recovered;
  const uint32_t K = *block.length;
  if (K < MIN_SOURCE_BLOCK_LENGTH) {
    block.done = true;  // not protected: there is nothing to recover from
    return recovered;
  }
  const size_t T = _oti.symbol_size;

  uint32_t source_symbols = 0;
  for (const auto& [esi, source] : block.sources) {
    if (static_cast<uint32_t>(esi) + symbols_for(source.adu.size(), T) > K) return recovered;  // the packet does not belong to a block of this length
    source_symbols += symbols_for(source.adu.size(), T);
  }
  if (source_symbols >= K) {
    block.done = true;  // every source packet has arrived
    return recovered;
  }
  if (source_symbols + block.repairs.size() < K) return recovered;  // fewer symbols than the code needs

  Raptor::RaptorCodec codec(K);
  for (const auto& [esi, source] : block.sources) {
    std::vector<uint8_t> unit;
    append_adu_information(unit, source.flow_id, source.adu.data(), source.adu.size(), static_cast<uint32_t>(T));
    for (size_t at = 0; at < unit.size(); at += T) {
      codec.add_received_symbol(static_cast<uint32_t>(esi + at / T), std::vector<uint8_t>(unit.begin() + at, unit.begin() + at + T));
    }
  }
  for (const auto& [esi, symbol] : block.repairs) codec.add_received_symbol(esi, symbol);
  if (!codec.can_decode()) return recovered;

  std::vector<uint8_t> bytes;
  for (const auto& symbol : codec.decode_source_symbols()) bytes.insert(bytes.end(), symbol.begin(), symbol.end());
  block.done = true;
  for (uint32_t at = 0; at < K;) {
    const size_t offset = static_cast<size_t>(at) * T;
    if (offset + ADU_INFORMATION_LENGTH > bytes.size()) break;
    const uint8_t flow_id = bytes[offset];
    const size_t adu_length = get16(bytes.data() + offset + 1);
    if (offset + ADU_INFORMATION_LENGTH + adu_length > bytes.size()) break;
    if (!block.sources.count(static_cast<uint16_t>(at))) {
      const auto begin = bytes.begin() + offset + ADU_INFORMATION_LENGTH;
      recovered.push_back(Recovered{sbn, static_cast<uint16_t>(at), flow_id, std::vector<uint8_t>(begin, begin + adu_length)});
    }
    at += symbols_for(adu_length, static_cast<uint32_t>(T));
  }
  return recovered;
}

} // namespace PacketFec
} // namespace LibFlute
