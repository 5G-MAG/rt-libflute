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
// The symbols that an MBS Client asks an object repair server for when a Raptor object is incomplete: the minimal set of
// source symbols that, combined with the symbols already received, lets the FEC decoder recover the file, and the
// recovery of the file from them. Case c5d650eecf62 of board card 297 (MBS User Services: Object repair).
//
// TS 26.517 V19.3.0 clause 6.2.4.5: "The MBS Client shall identify a minimal set of source symbols identified by a list of Encoding Symbol Identifiers (ESIs) that, combined with the already received symbols, allows the FEC decoder to recover the file as follows:"
// TS 26.517 V19.3.0 clause 6.2.4.5: "When the Raptor FEC scheme is used (i.e., if the FDT parameter @FEC-OTI-FEC-Encoding-ID is set to 1), the MBS Client shall consider already received source and repair symbols when making the determination of the repair byte range required. In particular, the MBS Client shall identify a minimal set of source symbols that, combined with the already received symbols, allows the Raptor FEC decoder to recover the file."
// TS 26.517 V19.3.0 clause 6.2.4.5: "However, any set of symbols that has the same number of necessary source symbols as the set determined according to clause 6.1.3.1 of [35] may be considered a minimal set."
// TS 26.517 V19.3.0 clause 6.2.4.6: "Apply FEC decoding using the originally received symbols and those recovered from the MBS AS."
//
// The size of the minimal set is the number of independent symbols that the decoder still lacks, which a Raptor decoder
// of its own reports (RaptorCodec::symbols_needed()); a set of that size that completes the file is minimal, and so is
// one from which no symbol can be left out. The tests hold the File to both.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <random>
#include <set>
#include <vector>

#include "File.h"
#include "fec/RaptorCodec.h"

using namespace LibFlute;

namespace {

constexpr uint32_t kSymbolLength = 256;

struct Scenario {
  std::vector<char> data;
  FecOti oti;
  std::unique_ptr<File> encoder;
  std::vector<EncodingSymbol> symbols;

  Scenario(size_t data_len, uint32_t max_source_block_length, uint32_t max_encoding_symbols, uint32_t seed) : data(data_len)
  {
    std::mt19937 rng(seed);
    for (auto& b : data) b = static_cast<char>(rng());
    oti = FecOti{
        .encoding_id = FecScheme::Raptor,
        .encoding_symbol_length = kSymbolLength,
        .max_source_block_length = max_source_block_length,
        .max_number_of_encoding_symbols = max_encoding_symbols,
    };
    encoder = std::make_unique<File>(1, oti, "test.bin", "application/octet-stream", 0, data.data(), data_len, true);
    symbols = encoder->get_next_symbols(1024 * 1024);
  }

  /// The number of source symbols of source block `sbn`, from the partitioning of RFC 5053 clause 4.2: Kt = ceil(F/T) source
  /// symbols in Z blocks, the first Kt - floor(Kt/Z)*Z of them with ceil(Kt/Z) symbols and the others with floor(Kt/Z).
  uint32_t source_symbols_in_block(uint32_t sbn) const
  {
    const uint32_t kt = static_cast<uint32_t>((data.size() + kSymbolLength - 1) / kSymbolLength);
    const uint32_t z = encoder->fec_oti().nof_source_blocks;
    const uint32_t large = (kt + z - 1) / z;
    const uint32_t small = kt / z;
    const uint32_t large_blocks = kt - small * z;
    return sbn < large_blocks ? large : small;
  }

  /// A decoder that has received every source symbol except those in `dropped` (flat ESIs) and the first `repair_per_block`
  /// repair symbols of every block.
  std::unique_ptr<File> decoder_with(const std::set<uint32_t>& dropped, uint32_t repair_per_block) const
  {
    auto decoder = std::make_unique<File>(encoder->meta());
    std::vector<uint32_t> base;  // flat ESI of the first symbol of each block
    uint32_t next_base = 0;
    for (uint32_t sbn = 0; sbn < encoder->fec_oti().nof_source_blocks; sbn++) {
      base.push_back(next_base);
      next_base += source_symbols_in_block(sbn);
    }
    std::vector<uint32_t> repair_given(base.size(), 0);
    for (const auto& symbol : symbols) {
      const uint32_t sbn = symbol.source_block_number();
      const uint32_t k = source_symbols_in_block(sbn);
      if (symbol.id() < k) {
        if (dropped.count(base[sbn] + symbol.id())) continue;
      } else {
        if (repair_given[sbn] >= repair_per_block) continue;
        repair_given[sbn]++;
      }
      decoder->put_symbol(symbol);
    }
    return decoder;
  }

  /// The bytes the repair server holds for the source symbol with flat ESI `esi`.
  std::vector<uint8_t> repair_bytes(uint32_t esi) const
  {
    const size_t start = static_cast<size_t>(esi) * kSymbolLength;
    const size_t end = std::min(data.size(), start + kSymbolLength);
    return std::vector<uint8_t>(data.begin() + start, data.begin() + end);
  }

  void recover(File& decoder, const std::vector<uint32_t>& esis) const
  {
    for (uint32_t esi : esis) {
      decoder.put_recovered_bytes(static_cast<uint64_t>(esi) * kSymbolLength, repair_bytes(esi));
    }
  }
};

}  // namespace

TEST(RaptorRepairSet_c5d650eecf62, TheMinimalSetIsAsLargeAsTheNumberOfIndependentSymbolsTheDecoderLacks)
{
  // One source block of K = 79 symbols whose last symbol is a partial one (20000 bytes, 256 per symbol).
  Scenario scenario(20000, 200, 150, 11);
  ASSERT_EQ(scenario.encoder->fec_oti().nof_source_blocks, 1u);
  const uint32_t k = scenario.source_symbols_in_block(0);
  ASSERT_EQ(k, 79u);

  const std::set<uint32_t> dropped{3, 4, 5, 20, 33, 34, 50, 60, 61, 78};
  const uint32_t repair_received = 6;
  auto decoder = scenario.decoder_with(dropped, repair_received);
  ASSERT_FALSE(decoder->complete());

  // The oracle: a Raptor decoder of its own fed with the same symbols says how many independent ones are still lacking.
  Raptor::RaptorCodec oracle(k);
  {
    std::vector<uint32_t> repair_seen(1, 0);
    for (const auto& symbol : scenario.symbols) {
      if (symbol.id() < k) {
        if (dropped.count(symbol.id())) continue;
      } else if (repair_seen[0]++ >= repair_received) {
        continue;
      }
      std::vector<uint8_t> bytes(symbol.len());
      symbol.decode_to(reinterpret_cast<char*>(bytes.data()), bytes.size());
      bytes.resize(kSymbolLength, 0);
      oracle.add_received_symbol(symbol.id(), bytes);
    }
  }
  const uint32_t lacking = oracle.symbols_needed();
  ASSERT_GT(lacking, 0u);
  ASSERT_LT(lacking, dropped.size()) << "the repair symbols received did not reduce what is needed; the case tests nothing";

  const auto esis = decoder->missing_symbol_esis();
  EXPECT_EQ(esis.size(), lacking) << "the client would ask for " << esis.size() << " source symbols and " << lacking
                                  << " are enough";
  EXPECT_TRUE(std::is_sorted(esis.begin(), esis.end()));
  for (uint32_t esi : esis) EXPECT_TRUE(dropped.count(esi)) << "ESI " << esi << " was received";

  // Recovered, they complete the file with the right bytes, the symbols that were not asked for coming out of the decoder.
  scenario.recover(*decoder, esis);
  ASSERT_TRUE(decoder->complete());
  ASSERT_EQ(decoder->length(), scenario.data.size());
  EXPECT_EQ(0, memcmp(decoder->buffer(), scenario.data.data(), scenario.data.size()));
  EXPECT_TRUE(decoder->missing_symbol_esis().empty());
}

TEST(RaptorRepairSet_c5d650eecf62, NoSymbolOfTheMinimalSetCanBeLeftOut)
{
  Scenario scenario(20000, 200, 150, 12);
  const std::set<uint32_t> dropped{1, 2, 10, 11, 12, 40, 41, 77, 78};
  auto reference = scenario.decoder_with(dropped, 5);
  const auto esis = reference->missing_symbol_esis();
  ASSERT_FALSE(esis.empty());
  ASSERT_LT(esis.size(), dropped.size());

  for (size_t left_out = 0; left_out < esis.size(); ++left_out) {
    auto decoder = scenario.decoder_with(dropped, 5);
    std::vector<uint32_t> others;
    for (size_t i = 0; i < esis.size(); ++i) {
      if (i != left_out) others.push_back(esis[i]);
    }
    scenario.recover(*decoder, others);
    EXPECT_FALSE(decoder->complete()) << "the file was recovered without ESI " << esis[left_out] << ", so the set was not minimal";
  }
}

TEST(RaptorRepairSet_c5d650eecf62, ABlockThatReceivedNoRepairSymbolNeedsEveryMissingSourceSymbol)
{
  Scenario scenario(20000, 200, 150, 13);
  const std::set<uint32_t> dropped{7, 8, 30, 55, 78};
  auto decoder = scenario.decoder_with(dropped, 0);
  const auto esis = decoder->missing_symbol_esis();
  EXPECT_EQ(std::set<uint32_t>(esis.begin(), esis.end()), dropped);
  scenario.recover(*decoder, esis);
  ASSERT_TRUE(decoder->complete());
  EXPECT_EQ(0, memcmp(decoder->buffer(), scenario.data.data(), scenario.data.size()));
}

TEST(RaptorRepairSet_c5d650eecf62, EachSourceBlockOfAFileGetsItsOwnMinimalSetInFlatEsis)
{
  // Four source blocks of about 20 symbols each; symbols are dropped from every block and each block is given repair
  // symbols, so each has fewer needed than missing. The ESIs of the list are flat across the file.
  Scenario scenario(20000, 20, 32, 14);
  const uint32_t blocks = scenario.encoder->fec_oti().nof_source_blocks;
  ASSERT_GT(blocks, 1u);
  std::set<uint32_t> dropped;
  uint32_t base = 0;
  for (uint32_t sbn = 0; sbn < blocks; ++sbn) {
    for (uint32_t i : {2u, 3u, 9u}) dropped.insert(base + i);
    base += scenario.source_symbols_in_block(sbn);
  }
  auto decoder = scenario.decoder_with(dropped, 2);
  ASSERT_FALSE(decoder->complete());

  const auto esis = decoder->missing_symbol_esis();
  ASSERT_FALSE(esis.empty());
  EXPECT_LT(esis.size(), dropped.size());
  EXPECT_TRUE(std::is_sorted(esis.begin(), esis.end()));
  for (uint32_t esi : esis) EXPECT_TRUE(dropped.count(esi)) << "ESI " << esi << " was received";

  // Recovered together as ranges in the order and with the offsets a client uses (esi * T), they complete the file.
  scenario.recover(*decoder, esis);
  ASSERT_TRUE(decoder->complete());
  EXPECT_EQ(0, memcmp(decoder->buffer(), scenario.data.data(), scenario.data.size()));

  // And no block could do with one symbol fewer.
  for (size_t left_out = 0; left_out < esis.size(); ++left_out) {
    auto partial = scenario.decoder_with(dropped, 2);
    std::vector<uint32_t> others;
    for (size_t i = 0; i < esis.size(); ++i) {
      if (i != left_out) others.push_back(esis[i]);
    }
    scenario.recover(*partial, others);
    EXPECT_FALSE(partial->complete()) << "the file was recovered without ESI " << esis[left_out];
  }
}
