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
// An object received in full from the object repair server replaces what was received over FLUTE for it.
// Case f3a52c4e7ab0 of board card 302 (MBS User Services: Object repair), library part.
//
// TS 26.517 V19.3.0 clause 6.2.4.3.3: "use the complete received object via unicast and dismiss the received data in the FLUTE Session for this transmission object."
//
// File::put_recovered_bytes() fills the symbols that were not received and leaves the others as they are, which is the
// first of the two ways of the clause. File::put_complete_object() is the second: every symbol comes from the copy that
// the repair server returned. The tests give a File symbols of another version of the object (the same size and symbol
// length, other content), so that a copy that only fills gaps and one that replaces what was received differ.

#define OPENSSL_SUPPRESS_DEPRECATED 1
#include <gtest/gtest.h>

#include <openssl/md5.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <vector>

#include "../utils/base64.h"
#include "File.h"

using namespace LibFlute;

namespace {

constexpr uint32_t kSymbolLength = 256;

std::vector<char> random_object(size_t octets, uint32_t seed)
{
  std::mt19937 rng(seed);
  std::vector<char> data(octets);
  for (auto& b : data) b = static_cast<char>(rng());
  return data;
}

FecOti oti_of(FecScheme scheme, uint32_t max_source_block_length, uint32_t max_encoding_symbols)
{
  return FecOti{
      .encoding_id = scheme,
      .encoding_symbol_length = kSymbolLength,
      .max_source_block_length = max_source_block_length,
      .max_number_of_encoding_symbols = max_encoding_symbols,
  };
}

std::string md5_of(const std::vector<char>& data)
{
  unsigned char md5[MD5_DIGEST_LENGTH];
  MD5(reinterpret_cast<const unsigned char*>(data.data()), data.size(), md5);
  return base64_encode(md5, sizeof(md5));
}

/// A File that is being received and holds symbols of the stale version of an object, and the fresh version that the
/// repair server holds.
struct Scenario {
  FecScheme scheme;
  std::vector<char> stale;
  std::vector<char> fresh;
  std::unique_ptr<File> fresh_encoder;
  std::unique_ptr<File> stale_encoder;
  // What the encoder of the stale version sends, taken once: the encoder hands each symbol out only once.
  std::vector<EncodingSymbol> stale_symbols;

  Scenario(FecScheme scheme_, size_t octets, uint32_t max_source_block_length, uint32_t max_encoding_symbols)
      : scheme(scheme_), stale(random_object(octets, 1)), fresh(random_object(octets, 2))
  {
    const FecOti oti = oti_of(scheme, max_source_block_length, max_encoding_symbols);
    stale_encoder = std::make_unique<File>(1, oti, "o.bin", "application/octet-stream", 0, stale.data(), stale.size(), true);
    fresh_encoder = std::make_unique<File>(1, oti, "o.bin", "application/octet-stream", 0, fresh.data(), fresh.size(), true);
    stale_symbols = stale_encoder->get_next_symbols(1024 * 1024);
  }

  /// The number of source symbols of source block `sbn` of a Raptor object, from the partitioning of RFC 5053 clause 4.2.
  uint32_t source_symbols_in_block(uint32_t sbn) const
  {
    const uint32_t kt = static_cast<uint32_t>((fresh.size() + kSymbolLength - 1) / kSymbolLength);
    const uint32_t z = fresh_encoder->fec_oti().nof_source_blocks;
    const uint32_t large = (kt + z - 1) / z;
    const uint32_t small = kt / z;
    return sbn < kt - small * z ? large : small;
  }

  /// The object receiver: described by the FDT entry of the fresh version, with the symbols of the stale version received,
  /// every `step`th source symbol left out and `repair_per_block` repair symbols of every block given (Raptor), so that the
  /// file is not complete.
  std::unique_ptr<File> receiver(size_t step, uint32_t repair_per_block, const std::string& content_md5 = "") const
  {
    auto meta = fresh_encoder->meta();
    meta.content_md5 = content_md5;
    auto file = std::make_unique<File>(meta);
    size_t sources = 0;
    std::map<uint32_t, uint32_t> repair_given;
    for (const auto& symbol : stale_symbols) {
      const uint32_t sbn = symbol.source_block_number();
      const bool source = scheme != FecScheme::Raptor || symbol.id() < source_symbols_in_block(sbn);
      if (source ? sources++ % step == 0 : repair_given[sbn]++ >= repair_per_block) continue;
      file->put_symbol(symbol);
    }
    return file;
  }

  std::vector<uint8_t> fresh_bytes() const { return std::vector<uint8_t>(fresh.begin(), fresh.end()); }

  static bool holds(const File& file, const std::vector<char>& data)
  {
    return file.complete() && std::memcmp(file.buffer(), data.data(), data.size()) == 0;
  }
};

}  // namespace

TEST(UnicastObject_f3a52c4e7ab0, TheCopyFromTheRepairServerReplacesTheSymbolsReceivedOverFluteOfACompactNoCodeObject)
{
  Scenario scenario(FecScheme::CompactNoCode, 20000, 64, 0);

  // The first way of the clause: the symbols received are used, and the copy fills what is missing. The mix of the two
  // versions is what a client that prefers one source does not want.
  auto filled = scenario.receiver(3, 0);
  ASSERT_FALSE(filled->complete());
  filled->put_recovered_bytes(0, scenario.fresh_bytes());
  EXPECT_TRUE(filled->complete());
  EXPECT_FALSE(Scenario::holds(*filled, scenario.fresh)) << "the symbols received were replaced, which this call does not do";

  auto replaced = scenario.receiver(3, 0);
  ASSERT_FALSE(replaced->complete());
  EXPECT_TRUE(replaced->put_complete_object(scenario.fresh_bytes()));
  EXPECT_TRUE(Scenario::holds(*replaced, scenario.fresh)) << "a symbol received over FLUTE was kept";
  EXPECT_TRUE(replaced->missing_symbol_esis().empty());
}

TEST(UnicastObject_f3a52c4e7ab0, TheCopyFromTheRepairServerReplacesTheSymbolsReceivedOverFluteOfARaptorObjectOfTwoBlocks)
{
  // 40000 octets: 157 source symbols in two source blocks, with repair symbols.
  Scenario scenario(FecScheme::Raptor, 40000, 100, 250);
  ASSERT_GE(scenario.fresh_encoder->fec_oti().nof_source_blocks, 2u);

  // Symbols of the stale version, repair symbols among them, are in the decoders of both blocks.
  auto replaced = scenario.receiver(4, 3);
  ASSERT_FALSE(replaced->complete());
  EXPECT_TRUE(replaced->put_complete_object(scenario.fresh_bytes()));
  EXPECT_TRUE(Scenario::holds(*replaced, scenario.fresh)) << "a symbol received over FLUTE was kept";
  EXPECT_TRUE(replaced->missing_symbol_esis().empty());
}

TEST(UnicastObject_f3a52c4e7ab0, ACopyOfTheWrongLengthChangesNothing)
{
  Scenario scenario(FecScheme::CompactNoCode, 20000, 64, 0);
  auto file = scenario.receiver(3, 0);
  const auto missing = file->missing_symbol_esis();
  ASSERT_FALSE(missing.empty());
  const std::vector<char> before(file->buffer(), file->buffer() + scenario.stale.size());

  auto shorter = scenario.fresh_bytes();
  shorter.pop_back();
  EXPECT_FALSE(file->put_complete_object(shorter));
  auto longer = scenario.fresh_bytes();
  longer.push_back(0);
  EXPECT_FALSE(file->put_complete_object(longer));
  EXPECT_FALSE(file->put_complete_object({}));

  EXPECT_FALSE(file->complete());
  EXPECT_EQ(file->missing_symbol_esis(), missing) << "the symbols received were dismissed by a copy that was refused";
  EXPECT_EQ(std::memcmp(file->buffer(), before.data(), before.size()), 0);
}

TEST(UnicastObject_f3a52c4e7ab0, ACopyThatHoldsTheContentMd5CompletesTheObjectAndOneThatDoesNotLeavesItToBeReceivedAgain)
{
  Scenario scenario(FecScheme::CompactNoCode, 20000, 64, 0);

  auto good = scenario.receiver(3, 0, md5_of(scenario.fresh));
  EXPECT_TRUE(good->put_complete_object(scenario.fresh_bytes()));
  EXPECT_TRUE(Scenario::holds(*good, scenario.fresh));

  // The copy is not the object the FDT describes: the check of the FDT fails, and the object is received again, from no
  // symbol, as an object received over FLUTE that fails its Content-MD5 is.
  auto bad = scenario.receiver(3, 0, md5_of(scenario.stale));
  EXPECT_FALSE(bad->put_complete_object(scenario.fresh_bytes()));
  EXPECT_FALSE(bad->complete());
  EXPECT_EQ(bad->missing_symbol_esis().size(), static_cast<size_t>((20000 + kSymbolLength - 1) / kSymbolLength));
}

TEST(UnicastObject_f3a52c4e7ab0, ARaptorObjectThatFailsItsContentMd5BeginsAgainWithNothingDismissedStillInItsDecoders)
{
  Scenario scenario(FecScheme::Raptor, 40000, 100, 250);
  auto bad = scenario.receiver(4, 3, md5_of(scenario.stale));
  EXPECT_FALSE(bad->put_complete_object(scenario.fresh_bytes()));
  EXPECT_FALSE(bad->complete());
  // Every source symbol is missing again. Were the repair symbols received before still in the decoders, the minimal set that
  // the repair server is asked for would be smaller than the object: they would be decoded with what arrives next.
  EXPECT_EQ(bad->missing_symbol_esis().size(), static_cast<size_t>((40000 + kSymbolLength - 1) / kSymbolLength));
}
