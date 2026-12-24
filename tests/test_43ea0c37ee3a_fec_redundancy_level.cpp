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
// File@FEC-Redundancy-Level of the FDT Instance, and what a receiver makes of it. Case 43ea0c37ee3a of board card 302
// (MBS User Services: Object repair).
//
// TS 26.346 V19.3.0 clause 7.2.16: “An MBMS download service may indicate FEC redundancy level for individual FLUTE Transport Objects in a FLUTE FDT Instance.”
//
// TS 26.346 V19.3.0 clause 7.2.16: “The attribute "FEC-Redundancy-Level" is included within the "File" element of the FDT Instance to indicate the FEC redundancy level for the file.”
//
// TS 26.346 V19.3.0 clause L.4.4: “The following attributes shall not be carried in the FDT sent by the FLUTE sender:”
//
// TS 26.517 V19.3.0 clause 6.2.4.3.4: “In addition, if the attribute File@FEC-Redundancy-Level is included within the File element of the FDT Instance to indicate the FEC redundancy level for the file, and together with the information in the File@FEC-Content-Length, the object delivery client may determine that the number of packets received is insufficient to recover the object.”
//
// The attribute is the xs:unsignedInt of the mbms2012 namespace (clause 7.2.10.2). The profile of clause L.4.4 lists it among the attributes that
// a sender of that profile does not carry, so the library writes it only outside the 3GPP profile, and reads it in any FDT Instance. A receiver
// that has it knows how many symbols the sender sends for a Raptor source block of k source symbols, k and k * level / 100 rounded up repair
// symbols, and so whether the independent symbols a block still lacks can still come: File::recovery_impossible(). Clause 6.2.4.3.4 names a
// File@FEC-Content-Length that no clause of TS 26.346 defines; the size of the object that the receiver goes by is File@Content-Length.

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "File.h"
#include "FileDeliveryTable.h"

namespace
{
    using LibFlute::File;
    using LibFlute::FileDeliveryTable;
    using LibFlute::Profile;

    const std::string EXTENDED_NS = "urn:IETF:metadata:2005:FLUTE:FDT";
    const std::string MBMS2012_NS = "urn:3GPP:metadata:2012:MBMS:FLUTE:FDT";

    FileDeliveryTable::FileEntry only_entry(const std::string& file_attributes)
    {
        const std::string xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                                "<FDT-Instance xmlns=\"" + EXTENDED_NS + "\" xmlns:mbms2012=\"" + MBMS2012_NS + "\" Expires=\"3900000000\">"
                                "<File TOI=\"1\" Content-Location=\"http://example.invalid/a\" Content-Length=\"100\" " + file_attributes +
                                "/></FDT-Instance>";
        std::vector<char> buf(xml.begin(), xml.end());
        FileDeliveryTable fdt(1, buf.data(), buf.size());
        EXPECT_EQ(fdt.file_entries().size(), 1U);
        return fdt.file_entries().at(0);
    }

    LibFlute::FecOti oti()
    {
        LibFlute::FecOti o{};
        o.encoding_id = LibFlute::FecScheme::CompactNoCode;
        o.transfer_length = 4096;
        o.encoding_symbol_length = 1400;
        o.max_source_block_length = 64;
        return o;
    }

    std::string emit(Profile profile)
    {
        FileDeliveryTable::FileEntry e{};
        e.toi = 1;
        e.content_location = "http://example.invalid/seg1.m4s";
        e.content_length = 4096;
        e.content_type = "video/mp4";
        e.fec_oti = oti();
        e.fec_redundancy_level = 25;
        FileDeliveryTable fdt(1, oti(), FileDeliveryTable::FDT_NS_RFC3926, profile);
        fdt.add(e);
        return fdt.to_string();
    }

    constexpr uint32_t kSymbolLength = 256;
    constexpr uint32_t kLevel = 25;

    /// One Raptor source block of K = 80 symbols, sent with 25 percent redundancy: 80 source symbols and 20 repair symbols, ESIs 0 to 99.
    struct Transmission {
        std::vector<char> data = std::vector<char>(80 * kSymbolLength);
        std::unique_ptr<File> encoder;
        std::vector<LibFlute::EncodingSymbol> symbols;

        Transmission()
        {
            std::mt19937 rng(5);
            for (auto& b : data) b = static_cast<char>(rng());
            LibFlute::FecOti o{};
            o.encoding_id = LibFlute::FecScheme::Raptor;
            o.encoding_symbol_length = kSymbolLength;
            o.max_source_block_length = 200;
            encoder = std::make_unique<File>(1, o, "test.bin", "application/octet-stream", 0, data.data(), data.size(), true);
            encoder->set_fec_redundancy_level(kLevel);
            symbols = encoder->get_next_symbols(1024 * 1024);
        }

        /// A receiver that was told the level (or not), given the symbols of the transmission up to the ESI `last` but not those in `lost`.
        std::unique_ptr<File> receive(bool told, uint32_t last, const std::vector<uint32_t>& lost) const
        {
            auto meta = encoder->meta();
            if (told) meta.fec_redundancy_level = kLevel;
            auto receiver = std::make_unique<File>(meta);
            for (const auto& symbol : symbols) {
                if (symbol.id() > last) continue;
                if (std::find(lost.begin(), lost.end(), symbol.id()) != lost.end()) continue;
                receiver->put_symbol(symbol);
            }
            return receiver;
        }
    };

    std::vector<uint32_t> first(uint32_t n)
    {
        std::vector<uint32_t> v;
        for (uint32_t i = 0; i < n; i++) v.push_back(i);
        return v;
    }
} // namespace

TEST(FecRedundancyLevel, IsReadFromTheMbms2012Namespace)
{
    auto e = only_entry("mbms2012:FEC-Redundancy-Level=\"25\"");
    ASSERT_TRUE(e.fec_redundancy_level.has_value());
    EXPECT_EQ(*e.fec_redundancy_level, 25U);
}

TEST(FecRedundancyLevel, IsAbsentWhenNotCarriedOrNotAnUnsignedInt)
{
    EXPECT_FALSE(only_entry("").fec_redundancy_level.has_value());
    EXPECT_FALSE(only_entry("mbms2012:FEC-Redundancy-Level=\"a quarter\"").fec_redundancy_level.has_value());
    EXPECT_FALSE(only_entry("mbms2012:FEC-Redundancy-Level=\"-5\"").fec_redundancy_level.has_value());
}

TEST(FecRedundancyLevel, IsWrittenOutsideTheProfileOnly)
{
    const std::string outside = emit(Profile::None);
    EXPECT_NE(outside.find("FEC-Redundancy-Level=\"25\""), std::string::npos) << outside;
    for (auto profile : {Profile::MBS, Profile::MBMS::Download}) {
        EXPECT_EQ(emit(profile).find("FEC-Redundancy-Level"), std::string::npos);
    }
}

TEST(FecRedundancyLevel, WhatIsWrittenIsRead)
{
    std::string xml = emit(Profile::None);
    std::vector<char> buf(xml.begin(), xml.end());
    FileDeliveryTable fdt(1, buf.data(), buf.size());
    ASSERT_EQ(fdt.file_entries().size(), 1U);
    ASSERT_TRUE(fdt.file_entries().at(0).fec_redundancy_level.has_value());
    EXPECT_EQ(*fdt.file_entries().at(0).fec_redundancy_level, 25U);
}

TEST(FecRedundancyLevel, AnObjectThatLostMoreThanTheRedundancyCannotBeRecoveredOnceItsSymbolsHaveBeenSent)
{
    Transmission transmission;
    ASSERT_EQ(transmission.symbols.size(), 100U);
    // 21 symbols lost out of the 100 that are sent: 79 arrive for the 80 that the block needs.
    auto receiver = transmission.receive(true, 99, first(21));
    EXPECT_FALSE(receiver->complete());
    EXPECT_TRUE(receiver->recovery_impossible());
}

TEST(FecRedundancyLevel, AnObjectThatLostLessThanTheRedundancyIsRecovered)
{
    Transmission transmission;
    // 85 of the 100 symbols arrive; a Raptor decoder needs a few more than the 80 source symbols, not exactly 80.
    auto receiver = transmission.receive(true, 99, first(15));
    EXPECT_TRUE(receiver->complete());
    EXPECT_FALSE(receiver->recovery_impossible());
}

TEST(FecRedundancyLevel, TheLossIsFoundBeforeTheEndOfTheTransmissionOnceFewerSymbolsAreToComeThanAreLacking)
{
    Transmission transmission;
    // Symbols up to ESI 59 have been sent, 40 are still to come; 30 of the 60 that were sent were lost, so 50 lack and only 40 can come.
    auto receiver = transmission.receive(true, 59, first(30));
    EXPECT_TRUE(receiver->recovery_impossible());
    // With 15 lost the block lacks 35 and 40 can still come: nothing is declared.
    auto possible = transmission.receive(true, 59, first(15));
    EXPECT_FALSE(possible->recovery_impossible());
}

TEST(FecRedundancyLevel, NothingIsDeclaredWithoutTheLevel)
{
    Transmission transmission;
    auto receiver = transmission.receive(false, 99, first(40));
    EXPECT_FALSE(receiver->complete());
    EXPECT_FALSE(receiver->recovery_impossible());
}
