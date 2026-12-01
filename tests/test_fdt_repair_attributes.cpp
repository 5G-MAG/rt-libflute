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
// The File attributes Repair-Start and Repair-Limit-Percentage of Release 19.
//
// TS 26.346 V19.3.0 clause 7.2.9: "Repair-Start: the earliest date–time at which unicast repair may be started for the
// file object described by the FDT Instance." The extended schema of clause 7.2.10.1 imports them as
// mbms2025:Repair-Start and mbms2025:Repair-Limit-Percentage (clause 7.2.10.2, namespace
// urn:3GPP:metadata:2025:MBMS:FLUTE:FDT); the profiled schema of clause L.6.1 declares them on FileType without a
// namespace. Types: xs:dateTime and xs:unsignedInt. The epoch values below were computed outside the library.

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <vector>

#include "File.h"
#include "FileDeliveryTable.h"

namespace
{
    using LibFlute::FileDeliveryTable;
    using LibFlute::Profile;
    using Clock = std::chrono::system_clock;

    const std::string PROFILED_NS = "urn:3GPP:metadata:2022:FLUTE:FDT";
    const std::string EXTENDED_NS = "urn:IETF:metadata:2005:FLUTE:FDT";
    const std::string MBMS2025_NS = "urn:3GPP:metadata:2025:MBMS:FLUTE:FDT";

    Clock::time_point at(int64_t unix_seconds, int64_t nanoseconds = 0)
    {
        return Clock::time_point(std::chrono::duration_cast<Clock::duration>(std::chrono::seconds(unix_seconds) +
                                                                             std::chrono::nanoseconds(nanoseconds)));
    }

    FileDeliveryTable::FileEntry only_entry(const std::string& xml)
    {
        std::vector<char> buf(xml.begin(), xml.end());
        FileDeliveryTable fdt(1, buf.data(), buf.size());
        EXPECT_EQ(fdt.file_entries().size(), 1U);
        return fdt.file_entries().at(0);
    }

    /// A profiled-schema FDT Instance whose one File carries the given attributes.
    std::string profiled(const std::string& file_attributes)
    {
        return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
               "<FDT-Instance xmlns=\"" + PROFILED_NS + "\" Expires=\"3900000000\">"
               "<File TOI=\"1\" Content-Location=\"http://example.invalid/a\" Content-Length=\"100\" " +
               file_attributes +
               "/><schemaVersion>3</schemaVersion></FDT-Instance>";
    }

    /// An extended-schema FDT Instance (the namespace of RFC 3926 with the 3GPP prefixes declared).
    std::string extended(const std::string& file_attributes, const std::string& prefix_ns = MBMS2025_NS,
                         const std::string& prefix = "mbms2025")
    {
        return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
               "<FDT-Instance xmlns=\"" + EXTENDED_NS + "\" xmlns:" + prefix + "=\"" + prefix_ns +
               "\" Expires=\"3900000000\">"
               "<File TOI=\"1\" Content-Location=\"http://example.invalid/a\" Content-Length=\"100\" " +
               file_attributes + "/></FDT-Instance>";
    }

    std::optional<Clock::time_point> start_of(const std::string& value)
    {
        return only_entry(profiled("Repair-Start=\"" + value + "\"")).repair_start;
    }

    std::optional<uint32_t> limit_of(const std::string& value)
    {
        return only_entry(profiled("Repair-Limit-Percentage=\"" + value + "\"")).repair_limit_percentage;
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

    FileDeliveryTable::FileEntry entry_with_repair()
    {
        FileDeliveryTable::FileEntry e{};
        e.toi = 1;
        e.content_location = "http://example.invalid/seg1.m4s";
        e.content_length = 4096;
        e.content_type = "video/mp4";
        e.fec_oti = oti();
        e.repair_start = at(1796126400, 250000000);
        e.repair_limit_percentage = 10;
        return e;
    }

    std::string emit(const FileDeliveryTable::FileEntry& e, Profile profile)
    {
        FileDeliveryTable fdt(1, oti(), FileDeliveryTable::FDT_NS_RFC3926, profile);
        fdt.add(e);
        return fdt.to_string();
    }
} // namespace

TEST(RepairAttributeTest, ProfiledSchemaCarriesThemWithoutANamespace)
{
    auto e = only_entry(profiled("Repair-Start=\"2026-12-01T12:00:00Z\" Repair-Limit-Percentage=\"10\""));
    ASSERT_TRUE(e.repair_start.has_value());
    EXPECT_EQ(*e.repair_start, at(1796126400));
    ASSERT_TRUE(e.repair_limit_percentage.has_value());
    EXPECT_EQ(*e.repair_limit_percentage, 10U);
}

TEST(RepairAttributeTest, ExtendedSchemaCarriesThemInTheRelease19Namespace)
{
    auto e = only_entry(extended("mbms2025:Repair-Start=\"2026-12-01T12:00:00Z\" mbms2025:Repair-Limit-Percentage=\"25\""));
    ASSERT_TRUE(e.repair_start.has_value());
    EXPECT_EQ(*e.repair_start, at(1796126400));
    ASSERT_TRUE(e.repair_limit_percentage.has_value());
    EXPECT_EQ(*e.repair_limit_percentage, 25U);
}

TEST(RepairAttributeTest, AnyPrefixForTheNamespaceWillDo)
{
    auto e = only_entry(extended("r19:Repair-Limit-Percentage=\"7\"", MBMS2025_NS, "r19"));
    ASSERT_TRUE(e.repair_limit_percentage.has_value());
    EXPECT_EQ(*e.repair_limit_percentage, 7U);
}

TEST(RepairAttributeTest, TheAttributeOfAnotherNamespaceIsNotTheRepairAttribute)
{
    // The same local name in the Release 11 namespace is not what clause 7.2.10.2 declares.
    auto e = only_entry(extended("m:Repair-Start=\"2026-12-01T12:00:00Z\" m:Repair-Limit-Percentage=\"7\"",
                                 "urn:3GPP:metadata:2012:MBMS:FLUTE:FDT", "m"));
    EXPECT_FALSE(e.repair_start.has_value());
    EXPECT_FALSE(e.repair_limit_percentage.has_value());
}

TEST(RepairAttributeTest, AbsentWhenNotCarried)
{
    auto e = only_entry(profiled(""));
    EXPECT_FALSE(e.repair_start.has_value());
    EXPECT_FALSE(e.repair_limit_percentage.has_value());
}

TEST(RepairAttributeTest, DateTimeWithAnOffsetIsTheSameInstant)
{
    EXPECT_EQ(start_of("2026-12-01T13:00:00+01:00"), at(1796126400));
    EXPECT_EQ(start_of("2026-12-01T06:30:00-05:30"), at(1796126400));
}

TEST(RepairAttributeTest, DateTimeKeepsItsFraction)
{
    EXPECT_EQ(start_of("2026-12-01T12:00:00.25Z"), at(1796126400, 250000000));
    EXPECT_EQ(start_of("2026-12-01T12:00:00.123456789Z"), at(1796126400, 123456789));
    // Digits beyond the ninth are dropped.
    EXPECT_EQ(start_of("2026-12-01T12:00:00.1234567891Z"), at(1796126400, 123456789));
}

TEST(RepairAttributeTest, DateTimeAcrossTheCalendarsEdges)
{
    EXPECT_EQ(start_of("1970-01-01T00:00:00Z"), at(0));
    EXPECT_EQ(start_of("1969-12-31T23:59:59Z"), at(-1));
    EXPECT_EQ(start_of("2024-02-29T23:59:59Z"), at(1709251199));   // a leap day
    EXPECT_EQ(start_of("2100-03-01T00:00:00Z"), at(4107542400));   // 2100 is not a leap year
}

TEST(RepairAttributeTest, TwentyFourHoursIsTheEndOfTheDay)
{
    // XML Schema Part 2: 24:00:00 is the same instant as 00:00:00 of the next day.
    EXPECT_EQ(start_of("2026-12-01T24:00:00Z"), at(1796126400 - 43200 + 86400));
    EXPECT_EQ(start_of("2026-12-01T24:00:00Z"), start_of("2026-12-02T00:00:00Z"));
    EXPECT_EQ(start_of("2026-12-31T24:00:00Z"), start_of("2027-01-01T00:00:00Z"));
    EXPECT_FALSE(start_of("2026-12-01T24:00:01Z").has_value());
    EXPECT_FALSE(start_of("2026-12-01T24:01:00Z").has_value());
    EXPECT_FALSE(start_of("2026-12-01T24:00:00.5Z").has_value());
}

TEST(RepairAttributeTest, AnInstantTheClockCannotRepresentIsIgnoredNotWrapped)
{
    EXPECT_FALSE(start_of("2300-01-01T00:00:00Z").has_value());
    EXPECT_FALSE(start_of("1600-01-01T00:00:00Z").has_value());
    EXPECT_FALSE(start_of("12345-01-01T00:00:00Z").has_value());
    EXPECT_FALSE(start_of("-0001-01-01T00:00:00Z").has_value());
    EXPECT_TRUE(start_of("2260-01-01T00:00:00Z").has_value());   // inside a nanosecond clock
}

TEST(RepairAttributeTest, DateTimeThatIsNotAnXsDateTimeWithAZoneIsIgnored)
{
    EXPECT_FALSE(start_of("2026-12-01T12:00:00").has_value());      // no time zone: the instant is undetermined
    EXPECT_FALSE(start_of("2026-12-01 12:00:00Z").has_value());
    EXPECT_FALSE(start_of("2026-12-01").has_value());
    EXPECT_FALSE(start_of("2026-13-01T12:00:00Z").has_value());     // month
    EXPECT_FALSE(start_of("2026-02-29T12:00:00Z").has_value());     // not a leap year
    EXPECT_FALSE(start_of("2100-02-29T12:00:00Z").has_value());
    EXPECT_FALSE(start_of("2026-12-01T12:60:00Z").has_value());
    EXPECT_FALSE(start_of("2026-12-01T12:00:60Z").has_value());
    EXPECT_FALSE(start_of("2026-12-01T12:00:00.Z").has_value());    // a point without digits
    EXPECT_FALSE(start_of("2026-12-01T12:00:00+15:00").has_value()); // beyond +14:00
    EXPECT_FALSE(start_of("2026-12-01T12:00:00Zjunk").has_value());
    EXPECT_FALSE(start_of("").has_value());
    EXPECT_FALSE(start_of("soon").has_value());
}

TEST(RepairAttributeTest, UnsignedIntLimits)
{
    EXPECT_EQ(limit_of("0"), 0U);
    EXPECT_EQ(limit_of("100"), 100U);
    EXPECT_EQ(limit_of("4294967295"), 4294967295U);
    EXPECT_FALSE(limit_of("4294967296").has_value());   // beyond xs:unsignedInt
    EXPECT_FALSE(limit_of("1.5").has_value());
    EXPECT_FALSE(limit_of("10%").has_value());
    EXPECT_FALSE(limit_of("-1").has_value());
    EXPECT_FALSE(limit_of("-00001").has_value());
    EXPECT_FALSE(limit_of("+").has_value());
    EXPECT_FALSE(limit_of("").has_value());
    // The lexical form of xs:unsignedInt allows a plus sign and leading zeros.
    EXPECT_EQ(limit_of("+7"), 7U);
    EXPECT_EQ(limit_of("-0"), 0U);      // the lexical form of zero with a minus sign
    EXPECT_EQ(limit_of("+0"), 0U);
    EXPECT_EQ(limit_of("-000"), 0U);
    EXPECT_EQ(limit_of("00000000001"), 1U);
    EXPECT_EQ(limit_of("0000"), 0U);
    EXPECT_EQ(limit_of("004294967295"), 4294967295U);
    EXPECT_FALSE(limit_of("004294967296").has_value());
}

TEST(RepairAttributeTest, ProfiledSchemaIsWrittenWithoutANamespace)
{
    auto out = emit(entry_with_repair(), Profile::MBS);
    EXPECT_NE(out.find(PROFILED_NS), std::string::npos) << out;
    EXPECT_NE(out.find(" Repair-Start=\"2026-12-01T12:00:00.25Z\""), std::string::npos) << out;
    EXPECT_NE(out.find(" Repair-Limit-Percentage=\"10\""), std::string::npos) << out;
    EXPECT_EQ(out.find("mbms2025"), std::string::npos) << out;
}

TEST(RepairAttributeTest, ExtendedSchemaIsWrittenInTheRelease19Namespace)
{
    auto out = emit(entry_with_repair(), Profile::MBMS::Download);
    EXPECT_NE(out.find(EXTENDED_NS), std::string::npos) << out;
    EXPECT_NE(out.find("xmlns:mbms2025=\"" + MBMS2025_NS + "\""), std::string::npos) << out;
    EXPECT_NE(out.find(" mbms2025:Repair-Start=\"2026-12-01T12:00:00.25Z\""), std::string::npos) << out;
    EXPECT_NE(out.find(" mbms2025:Repair-Limit-Percentage=\"10\""), std::string::npos) << out;
}

TEST(RepairAttributeTest, NothingIsWrittenWhenNothingIsSet)
{
    auto e = entry_with_repair();
    e.repair_start.reset();
    e.repair_limit_percentage.reset();
    for (auto profile : {Profile::MBS, Profile::MBMS::Download, Profile::None}) {
        auto out = emit(e, profile);
        EXPECT_EQ(out.find("Repair"), std::string::npos) << out;
        EXPECT_EQ(out.find("mbms2025"), std::string::npos) << out;
    }
}

TEST(RepairAttributeTest, OneAttributeAloneIsWrittenAlone)
{
    auto e = entry_with_repair();
    e.repair_start.reset();
    auto out = emit(e, Profile::MBS);
    EXPECT_EQ(out.find("Repair-Start"), std::string::npos) << out;
    EXPECT_NE(out.find(" Repair-Limit-Percentage=\"10\""), std::string::npos) << out;
}

TEST(RepairAttributeTest, WhatIsWrittenIsReadBack)
{
    for (auto profile : {Profile::MBS, Profile::MBMS::Download, Profile::None}) {
        auto sent = entry_with_repair();
        auto received = only_entry(emit(sent, profile));
        EXPECT_EQ(received.repair_start, sent.repair_start);
        EXPECT_EQ(received.repair_limit_percentage, sent.repair_limit_percentage);
    }
}

TEST(RepairAttributeTest, EntriesThatDifferInThemAreNotEqual)
{
    auto a = entry_with_repair();
    auto b = a;
    EXPECT_EQ(a, b);
    b.repair_limit_percentage = 11;
    EXPECT_NE(a, b);
    b = a;
    b.repair_start = at(1796126401);
    EXPECT_NE(a, b);
    b = a;
    b.repair_start.reset();
    EXPECT_NE(a, b);
}

TEST(RepairAttributeTest, AFileKeepsThemWhenItAdoptsTheFdtEntry)
{
    // Reception can start from EXT_FTI, before any FDT Instance: the entry the file is made from carries no repair
    // signalling, and the FDT Instance that arrives later supplies it.
    auto bootstrap = entry_with_repair();
    bootstrap.repair_start.reset();
    bootstrap.repair_limit_percentage.reset();
    LibFlute::File file(bootstrap);
    EXPECT_FALSE(file.meta().repair_start.has_value());

    file.adopt_fdt_metadata(entry_with_repair());
    EXPECT_EQ(file.meta().repair_start, entry_with_repair().repair_start);
    EXPECT_EQ(file.meta().repair_limit_percentage, entry_with_repair().repair_limit_percentage);
}
