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
// The MBMS FEC scheme for packet flows (RFC 6681 clause 6, FEC Scheme ID 1, Raptor of RFC 5053): the source block that the original UDP packets are
// placed in, the FEC source packets and FEC repair packets, and the recovery of lost packets at the receiver. Case cd1e27bf947d of board card 634
// (MBS Transport Function: packet FEC).
//
// TS 26.346 V19.3.0 clause 8B.5.1: “If FEC protection is requested by the content provider, the BM-SC shall use the MBMS FEC scheme as specified in clause 8.2.2.”
//
// TS 26.346 V19.3.0 clause 8.2.2.0: “The "MBMS FEC scheme" is the fully-specified FEC scheme defined in RFC 6681 [106], section 6 with ID 1.”
//
// TS 26.346 V19.3.0 clause 8.2.2.7: “When the original UDP packet is placed into the source block, the value of the UDP flow identifier, F, followed by the value of the UDP payload length, L, are first written as a single byte and two-byte value in network byte order (i.e. with high order byte first) respectively into the first available bytes in the source block, followed by the UDP packet payload itself (i.e. not including the IP/UDP headers).”
//
// TS 26.346 V19.3.0 clause 8.2.2.7: “Following this, if the next available byte is not the first byte of a new symbol, then padding bytes up to the next symbol boundary shall be included using the value 0 in each byte.”
//
// TS 26.346 V19.3.0 clause 8.2.2.7: “In this example, three UDP packets of lengths 26, 52 and 103 bytes have been placed into a source block with symbol size T = 16 bytes.”
//
// TS 26.346 V19.3.0 clause 8.2.2.4: “The packet format for FEC source packets as defined in RFC 6363 [107], section 5.3, shall be used to encapsulate an original UDP packet.”
//
// TS 26.346 V19.3.0 clause 8.2.2.9: “The Source FEC payload ID shall be the Source FEC Payload ID format A in section 6.2.2 of RFC 6681 [106].”
//
// TS 26.346 V19.3.0 clause 8.2.2.5: “The UDP payload consists of the Repair FEC Payload ID, and zero, one or more repair symbols.”
//
// TS 26.346 V19.3.0 clause 8.2.2.10: “The Repair FEC Payload ID shall be the Repair FEC Payload ID format A in section 6.2.3 of RFC 6681 [106].”
//
// TS 26.346 V19.3.0 clause 8.2.2.10: “The FEC Object Transmission information shall be the first four octets of the FEC Scheme Specific Information in section 6.2.1.2 of RFC 6681 [106].”
//
// TS 26.346 V19.3.0 clause 8.2.2.10: “The Source Block Length signalled within the Repair FEC Payload ID of any packet of a stream shall not exceed the Maximum Source Block Length signalled within the FEC Object Transmission Information for the stream.”
//
// TS 26.346 V19.3.0 clause 8.2.2.0: “If any FEC source packets have been lost, but sufficient FEC source and FEC repair packets have been received, FEC decoding can be performed to recover the FEC source block.”
//
// TS 26.346 V19.3.0 clause 8.2.2.0: “If a UE that supports MBMS User Services receives a mathematically sufficient set of encoding symbols generated according to the encoder specification in RFC 5053 [91], section 5.3, for reconstruction of a source block, then the decoder shall recover the entire source block.”
//
// TS 26.346 V19.3.0 clause 8.2.2.1: “In particular cases it may be advantageous not to use FEC for some source blocks and to signal this to the receiver.”
//
// TS 26.346 V19.3.0 clause 8.2.2.1: “In this case the sender may send one or more empty repair packets consisting exclusively of the Repair FEC Payload ID.”
//
// RFC 6681 clause 6.3.1 has the sender allocate Source Block Numbers sequentially, wrapping around to zero after 65535 for payload ID format A; clause 6.2.1.2 has
// the maximum source block length below 8192 for FEC Scheme 1; clause 6.3.2 has the Encoding Symbol ID of a repair symbol follow RFC 5053 clause 5.3.2, where the
// first repair symbol of a block of K source symbols has ESI K and the symbols of a packet have consecutive ESIs.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <random>
#include <stdexcept>
#include <vector>

#include "fec/PacketFec.h"
#include "fec/RaptorCodec.h"

namespace {

using LibFlute::PacketFec::Decoder;
using LibFlute::PacketFec::Encoder;
using LibFlute::PacketFec::Oti;

/* Octets of an original packet that can be told apart: the value depends on the packet and the place. */
std::vector<uint8_t> original_packet(unsigned index, size_t length) {
  std::vector<uint8_t> data(length);
  for (size_t i = 0; i < length; i++) data[i] = static_cast<uint8_t>(index * 31 + i * 7 + 1);
  return data;
}

uint16_t be16(const std::vector<uint8_t>& data, size_t at) { return static_cast<uint16_t>((data[at] << 8) | data[at + 1]); }

}  // namespace

TEST(PacketFecOti, TheTwoFieldsAreTheFirstFourOctetsOfTheSchemeSpecificInformation) {
  const Oti oti{1400, 1000};
  const auto octets = oti.serialize();
  EXPECT_EQ(octets, (std::array<uint8_t, 4>{0x05, 0x78, 0x03, 0xe8}));
  const Oti parsed = Oti::parse(octets.data(), octets.size());
  EXPECT_EQ(parsed.symbol_size, 1400);
  EXPECT_EQ(parsed.max_source_block_length, 1000);
  /* the last octet of the FEC-Scheme-Specific Information, which selects format B, is not there: more than four octets are read as four */
  const uint8_t with_p[5] = {0x05, 0x78, 0x03, 0xe8, 0x80};
  EXPECT_EQ(Oti::parse(with_p, 5).max_source_block_length, 1000);
}

TEST(PacketFecOti, ValuesThatTheSchemeDoesNotAllowAreRefused) {
  const uint8_t short_data[3] = {0x05, 0x78, 0x03};
  EXPECT_THROW(Oti::parse(short_data, 3), std::invalid_argument);
  const uint8_t no_symbols[4] = {0x00, 0x00, 0x03, 0xe8};
  EXPECT_THROW(Oti::parse(no_symbols, 4), std::invalid_argument);
  const uint8_t too_long[4] = {0x05, 0x78, 0x20, 0x00};  // 8192
  EXPECT_THROW(Oti::parse(too_long, 4), std::invalid_argument);
  const uint8_t too_short[4] = {0x05, 0x78, 0x00, 0x03};  // below the 4 source symbols that Raptor has a code for
  EXPECT_THROW(Oti::parse(too_short, 4), std::invalid_argument);
  const uint8_t largest[4] = {0x05, 0x78, 0x1f, 0xff};  // 8191
  EXPECT_NO_THROW(Oti::parse(largest, 4));
  EXPECT_THROW(Encoder(Oti{0, 100}), std::invalid_argument);
  EXPECT_THROW(Decoder(Oti{16, 8192}), std::invalid_argument);
}

TEST(PacketFecSourceBlock, ThreePacketsOfTheExampleOfTheSpecificationFormTheBlockOfFigure14) {
  Encoder encoder(Oti{16, 100});
  const auto first = original_packet(0, 26);
  const auto second = original_packet(1, 52);
  const auto third = original_packet(2, 103);
  const auto first_packet = encoder.add(0, first.data(), first.size());
  const auto second_packet = encoder.add(0, second.data(), second.size());
  const auto third_packet = encoder.add(1, third.data(), third.size());

  /* 26 + 3 octets are two symbols, 52 + 3 four, 103 + 3 seven: 13 symbols of 16 octets, the rows 0 to 12 of the figure */
  EXPECT_EQ(encoder.source_block_length(), 13u);
  const auto& block = encoder.source_block();
  ASSERT_EQ(block.size(), 13u * 16u);

  /* the flow identifier, the length in network byte order, the packet, then zeros up to the end of the symbol */
  EXPECT_EQ(block[0], 0);
  EXPECT_EQ(be16(block, 1), 26);
  EXPECT_TRUE(std::equal(first.begin(), first.end(), block.begin() + 3));
  EXPECT_TRUE(std::all_of(block.begin() + 3 + 26, block.begin() + 2 * 16, [](uint8_t b) { return b == 0; }));
  /* the second packet starts at the next symbol, symbol 2 */
  EXPECT_EQ(block[2 * 16], 0);
  EXPECT_EQ(be16(block, 2 * 16 + 1), 52);
  EXPECT_TRUE(std::equal(second.begin(), second.end(), block.begin() + 2 * 16 + 3));
  EXPECT_TRUE(std::all_of(block.begin() + 2 * 16 + 3 + 52, block.begin() + 6 * 16, [](uint8_t b) { return b == 0; }));
  /* the third, of the flow 1, at symbol 6, and its last symbol is padded to the end */
  EXPECT_EQ(block[6 * 16], 1);
  EXPECT_EQ(be16(block, 6 * 16 + 1), 103);
  EXPECT_TRUE(std::equal(third.begin(), third.end(), block.begin() + 6 * 16 + 3));
  EXPECT_TRUE(std::all_of(block.begin() + 6 * 16 + 3 + 103, block.end(), [](uint8_t b) { return b == 0; }));

  /* each FEC source packet is the original packet and the Source FEC Payload ID, format A: the SBN and the ESI of its first symbol, 16 bits each */
  ASSERT_EQ(first_packet.size(), 26u + 4u);
  EXPECT_TRUE(std::equal(first.begin(), first.end(), first_packet.begin()));
  EXPECT_EQ(be16(first_packet, 26), 0);
  EXPECT_EQ(be16(first_packet, 28), 0);
  ASSERT_EQ(second_packet.size(), 52u + 4u);
  EXPECT_EQ(be16(second_packet, 52), 0);
  EXPECT_EQ(be16(second_packet, 54), 2);
  ASSERT_EQ(third_packet.size(), 103u + 4u);
  EXPECT_EQ(be16(third_packet, 103), 0);
  EXPECT_EQ(be16(third_packet, 105), 6);
}

TEST(PacketFecSourceBlock, ABlockNeverHoldsMoreSymbolsThanTheMaximumSourceBlockLength) {
  Encoder encoder(Oti{16, 5});
  const auto packet = original_packet(0, 30);  // 33 octets: three symbols
  EXPECT_TRUE(encoder.fits(packet.size()));
  encoder.add(0, packet.data(), packet.size());
  EXPECT_FALSE(encoder.fits(packet.size()));  // 3 + 3 is more than 5
  EXPECT_THROW(encoder.add(0, packet.data(), packet.size()), std::length_error);
  EXPECT_EQ(encoder.source_block_length(), 3u);
  EXPECT_TRUE(encoder.fits(10));  // 13 octets, one symbol: 4
  const auto too_big = original_packet(1, 100);  // 103 octets: seven symbols, no block holds it
  Encoder empty_encoder(Oti{16, 5});
  EXPECT_FALSE(empty_encoder.fits(too_big.size()));
  EXPECT_THROW(empty_encoder.add(0, too_big.data(), too_big.size()), std::length_error);
}

TEST(PacketFecRepairPackets, TheyCarryTheRepairFecPayloadIdAndTheSymbolsOfRfc5053) {
  const Oti oti{32, 100};
  Encoder encoder(oti, 7);
  std::vector<std::vector<uint8_t>> sources;
  for (unsigned i = 0; i < 12; i++) {
    const auto packet = original_packet(i, 40 + i);
    sources.push_back(packet);
    encoder.add(static_cast<uint8_t>(i % 2), packet.data(), packet.size());
  }
  const uint32_t K = encoder.source_block_length();
  const std::vector<uint8_t> block = encoder.source_block();
  ASSERT_GE(K, 4u);
  const auto packets = encoder.finish(5, 2);

  /* 5 repair symbols, 2 to a packet: three packets, with 2, 2 and 1 symbols */
  ASSERT_EQ(packets.size(), 3u);
  EXPECT_EQ(packets[0].size(), 6u + 2u * 32u);
  EXPECT_EQ(packets[1].size(), 6u + 2u * 32u);
  EXPECT_EQ(packets[2].size(), 6u + 1u * 32u);
  /* the Repair FEC Payload ID, format A: the SBN, the ESI of the first repair symbol of the packet, the number of source symbols in the block */
  for (size_t p = 0; p < packets.size(); p++) {
    EXPECT_EQ(be16(packets[p], 0), 7);
    EXPECT_EQ(be16(packets[p], 2), K + 2 * p);
    EXPECT_EQ(be16(packets[p], 4), K);
  }

  /* the repair symbols are the encoding symbols of RFC 5053 clause 5.3.2, with the ESIs K, K+1 and on, of the block that was built */
  std::vector<std::vector<uint8_t>> source_symbols(K);
  for (uint32_t i = 0; i < K; i++) source_symbols[i].assign(block.begin() + i * 32, block.begin() + (i + 1) * 32);
  LibFlute::Raptor::RaptorCodec codec(K);
  const auto intermediate = codec.compute_intermediate_symbols(source_symbols);
  for (uint32_t i = 0; i < 5; i++) {
    const auto expected = codec.generate_encoding_symbol(K + i, intermediate);
    const auto& packet = packets[i / 2];
    const size_t at = 6 + (i % 2) * 32;
    EXPECT_TRUE(std::equal(expected.begin(), expected.end(), packet.begin() + at)) << "repair symbol " << i;
  }
}

TEST(PacketFecRepairPackets, SourceBlockNumbersAreSequentialAndWrapAfter65535) {
  Encoder encoder(Oti{16, 100}, 65534);
  const auto packet = original_packet(0, 60);
  std::vector<uint16_t> numbers;
  for (int block = 0; block < 4; block++) {
    const auto source_packet = encoder.add(0, packet.data(), packet.size());
    numbers.push_back(be16(source_packet, source_packet.size() - 4));
    EXPECT_EQ(encoder.source_block_number(), numbers.back());
    encoder.finish(3);
  }
  EXPECT_EQ(numbers, (std::vector<uint16_t>{65534, 65535, 0, 1}));
}

TEST(PacketFecRepairPackets, ABlockThatRaptorHasNoCodeForIsSentWithAnEmptyRepairPacket) {
  Encoder encoder(Oti{16, 100});
  const auto packet = original_packet(0, 20);  // two symbols, fewer than the four of a source block that can be protected
  encoder.add(0, packet.data(), packet.size());
  const auto repair = encoder.finish(4);
  ASSERT_EQ(repair.size(), 1u);
  ASSERT_EQ(repair[0].size(), 6u);  // the Repair FEC Payload ID and no symbol
  EXPECT_EQ(be16(repair[0], 0), 0);
  EXPECT_EQ(be16(repair[0], 4), 2);
  EXPECT_TRUE(encoder.empty());

  /* a block asked to have no repair symbols is not protected either, and says so in the same way */
  const auto longer = original_packet(1, 200);
  encoder.add(0, longer.data(), longer.size());
  const auto none = encoder.finish(0);
  ASSERT_EQ(none.size(), 1u);
  EXPECT_EQ(none[0].size(), 6u);
  EXPECT_EQ(be16(none[0], 0), 1);
}

namespace {

struct Stream {
  std::vector<std::vector<uint8_t>> originals;
  std::vector<uint8_t> flows;
  std::vector<std::vector<uint8_t>> source_packets;
  std::vector<std::vector<uint8_t>> repair_packets;
  std::vector<uint16_t> first_symbols;  // the ESI of each original packet
};

/* One source block of \p count packets of two flows, with \p repair_symbols repair symbols, \p per_packet to a packet. */
Stream make_stream(const Oti& oti, unsigned count, uint32_t repair_symbols, uint32_t per_packet) {
  Stream stream;
  Encoder encoder(oti, 40);
  for (unsigned i = 0; i < count; i++) {
    const size_t length = 20 + (i * 37) % 180;
    stream.originals.push_back(original_packet(i, length));
    stream.flows.push_back(static_cast<uint8_t>(i % 3 == 0 ? 5 : 9));
    stream.first_symbols.push_back(static_cast<uint16_t>(encoder.source_block_length()));
    stream.source_packets.push_back(encoder.add(stream.flows.back(), stream.originals.back().data(), stream.originals.back().size()));
  }
  stream.repair_packets = encoder.finish(repair_symbols, per_packet);
  return stream;
}

}  // namespace

TEST(PacketFecDecoder, LostPacketsAreRecoveredFromTheRepairPacketsInAnyOrder) {
  const Oti oti{32, 400};
  const Stream stream = make_stream(oti, 30, 80, 4);
  std::mt19937 random(1);

  /* ten of the thirty source packets and one of the repair packets are lost; what arrives comes in a mixed order, repair packets among the source packets */
  std::vector<size_t> order(stream.source_packets.size());
  for (size_t i = 0; i < order.size(); i++) order[i] = i;
  std::shuffle(order.begin(), order.end(), random);
  const std::vector<size_t> lost(order.begin(), order.begin() + 10);

  struct Arrival { bool repair; size_t index; };
  std::vector<Arrival> arrivals;
  for (size_t i = 0; i < stream.source_packets.size(); i++) {
    if (std::find(lost.begin(), lost.end(), i) == lost.end()) arrivals.push_back({false, i});
  }
  for (size_t i = 1; i < stream.repair_packets.size(); i++) arrivals.push_back({true, i});  // the first repair packet is lost
  std::shuffle(arrivals.begin(), arrivals.end(), random);

  Decoder decoder(oti);
  std::vector<Decoder::Recovered> recovered;
  for (const auto& arrival : arrivals) {
    const auto& packet = arrival.repair ? stream.repair_packets[arrival.index] : stream.source_packets[arrival.index];
    const auto now = arrival.repair ? decoder.add_repair_packet(packet.data(), packet.size())
                                    : decoder.add_source_packet(stream.flows[arrival.index], packet.data(), packet.size());
    recovered.insert(recovered.end(), now.begin(), now.end());
  }

  /* the packets that were lost are all given back, whole; a packet that is still to arrive when the block can be decoded may be given back too */
  std::map<size_t, const Decoder::Recovered*> by_packet;
  for (const auto& item : recovered) {
    const auto at = std::find(stream.first_symbols.begin(), stream.first_symbols.end(), item.encoding_symbol_id) - stream.first_symbols.begin();
    ASSERT_LT(static_cast<size_t>(at), stream.originals.size());
    EXPECT_EQ(item.source_block_number, 40);
    EXPECT_EQ(item.flow_id, stream.flows[at]);
    EXPECT_EQ(item.payload, stream.originals[at]);
    EXPECT_TRUE(by_packet.emplace(static_cast<size_t>(at), &item).second) << "a packet was given back twice";
  }
  for (const size_t index : lost) EXPECT_EQ(by_packet.count(index), 1u) << "packet " << index << " was not recovered";
}

TEST(PacketFecDecoder, RepairPacketsThatCameFirstAreUsedWhenTheSourcePacketsArrive) {
  const Oti oti{32, 400};
  const Stream stream = make_stream(oti, 20, 20, 5);
  Decoder decoder(oti);
  for (const auto& packet : stream.repair_packets) EXPECT_TRUE(decoder.add_repair_packet(packet.data(), packet.size()).empty());
  /* all source packets but the 3rd and the 9th follow */
  std::vector<Decoder::Recovered> recovered;
  for (size_t i = 0; i < stream.source_packets.size(); i++) {
    if (i == 3 || i == 9) continue;
    const auto now = decoder.add_source_packet(stream.flows[i], stream.source_packets[i].data(), stream.source_packets[i].size());
    recovered.insert(recovered.end(), now.begin(), now.end());
  }
  std::map<uint16_t, std::vector<uint8_t>> by_symbol;
  for (const auto& item : recovered) by_symbol[item.encoding_symbol_id] = item.payload;
  EXPECT_EQ(by_symbol[stream.first_symbols[3]], stream.originals[3]);
  EXPECT_EQ(by_symbol[stream.first_symbols[9]], stream.originals[9]);
}

TEST(PacketFecDecoder, ARepeatedPacketChangesNothing) {
  const Oti oti{32, 400};
  const Stream stream = make_stream(oti, 20, 20, 5);
  Decoder decoder(oti);
  size_t recovered = 0;
  for (size_t i = 0; i < stream.source_packets.size(); i++) {
    if (i == 4) continue;
    recovered += decoder.add_source_packet(stream.flows[i], stream.source_packets[i].data(), stream.source_packets[i].size()).size();
    recovered += decoder.add_source_packet(stream.flows[i], stream.source_packets[i].data(), stream.source_packets[i].size()).size();
  }
  for (const auto& packet : stream.repair_packets) {
    recovered += decoder.add_repair_packet(packet.data(), packet.size()).size();
    recovered += decoder.add_repair_packet(packet.data(), packet.size()).size();
  }
  EXPECT_EQ(recovered, 1u);
}

TEST(PacketFecDecoder, WithTooFewSymbolsNothingIsRecoveredAndNothingIsInvented) {
  const Oti oti{32, 400};
  const Stream stream = make_stream(oti, 30, 6, 2);
  Decoder decoder(oti);
  /* twelve source packets lost, the repair symbols are six */
  size_t recovered = 0;
  for (size_t i = 0; i < stream.source_packets.size(); i++) {
    if (i % 5 < 2) continue;
    recovered += decoder.add_source_packet(stream.flows[i], stream.source_packets[i].data(), stream.source_packets[i].size()).size();
  }
  for (const auto& packet : stream.repair_packets) recovered += decoder.add_repair_packet(packet.data(), packet.size()).size();
  EXPECT_EQ(recovered, 0u);
}

TEST(PacketFecDecoder, WhenNothingWasLostNothingIsGivenBack) {
  const Oti oti{32, 400};
  const Stream stream = make_stream(oti, 15, 10, 2);
  Decoder decoder(oti);
  size_t recovered = 0;
  for (size_t i = 0; i < stream.source_packets.size(); i++) {
    recovered += decoder.add_source_packet(stream.flows[i], stream.source_packets[i].data(), stream.source_packets[i].size()).size();
  }
  for (const auto& packet : stream.repair_packets) recovered += decoder.add_repair_packet(packet.data(), packet.size()).size();
  EXPECT_EQ(recovered, 0u);
}

TEST(PacketFecDecoder, ABlockThatWasSentWithoutProtectionGivesNothingAndIsNotAnError) {
  const Oti oti{16, 100};
  Encoder encoder(oti);
  const auto packet = original_packet(0, 20);
  const auto source = encoder.add(3, packet.data(), packet.size());
  const auto repair = encoder.finish(4);
  Decoder decoder(oti);
  EXPECT_TRUE(decoder.add_repair_packet(repair[0].data(), repair[0].size()).empty());
  EXPECT_TRUE(decoder.add_source_packet(3, source.data(), source.size()).empty());
}

TEST(PacketFecDecoder, PacketsThatTheSchemeDoesNotAllowAreDropped) {
  const Oti oti{32, 400};
  const Stream stream = make_stream(oti, 30, 40, 4);

  /* a receiver whose maximum source block length is smaller than the length of the block that the packets give drops the repair packets */
  Decoder small(Oti{32, 20});
  size_t recovered = 0;
  for (size_t i = 0; i < stream.source_packets.size(); i++) {
    if (i < 5) continue;
    recovered += small.add_source_packet(stream.flows[i], stream.source_packets[i].data(), stream.source_packets[i].size()).size();
  }
  for (const auto& packet : stream.repair_packets) recovered += small.add_repair_packet(packet.data(), packet.size()).size();
  EXPECT_EQ(recovered, 0u);

  Decoder decoder(oti);
  const std::vector<uint8_t> shorter(5, 0);
  EXPECT_TRUE(decoder.add_repair_packet(shorter.data(), shorter.size()).empty());
  EXPECT_TRUE(decoder.add_source_packet(0, shorter.data(), 3).empty());
  /* a repair packet whose symbols are not whole */
  auto truncated = stream.repair_packets[0];
  truncated.pop_back();
  EXPECT_TRUE(decoder.add_repair_packet(truncated.data(), truncated.size()).empty());
  /* a repair packet whose first Encoding Symbol ID is that of a source symbol */
  auto source_esi = stream.repair_packets[0];
  source_esi[2] = 0;
  source_esi[3] = 1;
  EXPECT_TRUE(decoder.add_repair_packet(source_esi.data(), source_esi.size()).empty());
}

TEST(PacketFecDecoder, ASourceBlockThatIsNeverCompletedDoesNotKeepTheDecoderGrowing) {
  const Oti oti{32, 400};
  Decoder decoder(oti, 2);
  Encoder encoder(oti, 0);
  std::vector<std::vector<uint8_t>> first_sources;
  for (int block = 0; block < 4; block++) {
    std::vector<std::vector<uint8_t>> sources;
    for (unsigned i = 0; i < 12; i++) {
      const auto packet = original_packet(i, 50);
      sources.push_back(encoder.add(1, packet.data(), packet.size()));
    }
    const auto repair = encoder.finish(8, 4);
    if (block == 0) {
      /* the first block is begun, and two blocks later it is dropped: the packets that come for it afterwards start it again, from nothing */
      for (size_t i = 2; i < sources.size(); i++) decoder.add_source_packet(1, sources[i].data(), sources[i].size());
      first_sources = repair;
    } else {
      for (const auto& packet : sources) decoder.add_source_packet(1, packet.data(), packet.size());
    }
  }
  size_t recovered = 0;
  for (const auto& packet : first_sources) recovered += decoder.add_repair_packet(packet.data(), packet.size()).size();
  EXPECT_EQ(recovered, 0u);
}
