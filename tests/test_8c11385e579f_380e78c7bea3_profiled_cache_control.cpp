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
// The names under which the Cache-Control element is written and read in the FDT Instance of the profiled schema.
// Cases 8c11385e579f (Cache-Control written, board card 280) and 380e78c7bea3 (Cache-Control read, card 429).
//
// The profiled schema of TS 26.346 V19.3.0 (clause L.6.1, listing L.6.1-1) has the target namespace urn:3GPP:metadata:2022:FLUTE:FDT and
// elementFormDefault qualified: its FileType declares the element Cache-Control of CacheControlType, and the child elements no-cache,
// max-stale and Expires, all in the profile namespace. Clause L.6.4, listing L.6.4-1 writes the element unprefixed under a root element of the
// profile namespace: <Cache-Control><Expires>331129630</Expires></Cache-Control>.
//
// TS 26.346 V19.3.0 clause L.6.2: “The child elements of the Cache-Control element are defined in clause 7.2.13.”
//
// TS 26.346 V19.3.0 clause L.4.4: “The following element may be carried in the FDT sent by the FLUTE sender, and shall be supported by the FLUTE receiver:”
// and the element that the list names is mbms2007:Cache-Control, the name that the extended schema of clause 7.2.10 gives it. The two clauses of the
// same annex differ in the name; the schema and its example agree with each other, so the writer follows them under the profiled schema and the
// reader takes either name.

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "FileDeliveryTable.h"

namespace
{
    using LibFlute::FileDeliveryTable;
    using LibFlute::FecOti;
    using LibFlute::FecScheme;

    const std::string PROFILED_NS = "urn:3GPP:metadata:2022:FLUTE:FDT";
    const std::string MBMS2007_NS = "urn:3GPP:metadata:2007:MBMS:FLUTE:FDT";

    FecOti make_fec_oti()
    {
        FecOti oti{};
        oti.encoding_id = FecScheme::CompactNoCode;
        oti.instance_id = 0;
        oti.transfer_length = 4096;
        oti.encoding_symbol_length = 1400;
        oti.max_source_block_length = 64;
        oti.max_number_of_encoding_symbols = 0;
        return oti;
    }

    FileDeliveryTable::FileEntry make_entry(const FecOti& oti)
    {
        FileDeliveryTable::FileEntry e{};
        e.toi = 1;
        e.content_location = "http://example.invalid/seg1.m4s";
        e.content_length = 4096;
        e.content_type = "video/mp4";
        e.expires = 0;
        e.fec_oti = oti;
        e.cache_control.no_cache = false;
        return e;
    }

    /// An FDT Instance of the namespace given with one File, which has the entity tag and the cache directives given, as written.
    std::string emit(FileDeliveryTable::FdtNamespace ns, const std::string& etag, bool no_cache, std::optional<uint64_t> cache_expires)
    {
        auto oti = make_fec_oti();
        FileDeliveryTable fdt(1, oti, ns);
        auto e = make_entry(oti);
        e.etag = etag;
        e.cache_control.no_cache = no_cache;
        e.cache_control.cache_expires = cache_expires;
        fdt.add(e);
        return fdt.to_string();
    }

    FileDeliveryTable::FileEntry only_entry(const std::string& xml)
    {
        std::vector<char> buf(xml.begin(), xml.end());
        FileDeliveryTable fdt(1, buf.data(), buf.size());
        EXPECT_EQ(fdt.file_entries().size(), 1U);
        return fdt.file_entries().at(0);
    }

    /// An FDT Instance of the profiled schema with one File, whose attributes and content are the ones given.
    std::string profiled(const std::string& file_attributes, const std::string& file_content)
    {
        return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
               "<FDT-Instance xmlns=\"" + PROFILED_NS + "\" Expires=\"3900000000\">"
               "<File TOI=\"1\" Content-Location=\"http://example.invalid/a\" Content-Length=\"100\" " + file_attributes + ">" +
               file_content +
               "</File><schemaVersion>3</schemaVersion></FDT-Instance>";
    }

    bool contains(const std::string& haystack, const std::string& needle)
    {
        return haystack.find(needle) != std::string::npos;
    }
} // namespace
TEST(ProfiledCacheControlTest, ExpiresIsWrittenInTheProfileNamespace)
{
    const auto xml = emit(FileDeliveryTable::FDT_NS_3GPP_CONSOLIDATED_V2, "", false, 331129630);
    EXPECT_TRUE(contains(xml, "<Cache-Control>")) << xml;
    EXPECT_TRUE(contains(xml, "<Expires>331129630</Expires>")) << xml;
    EXPECT_FALSE(contains(xml, "mbms2007:Cache-Control")) << xml;
    EXPECT_FALSE(contains(xml, "mbms2007:Expires")) << xml;
}

TEST(ProfiledCacheControlTest, NoCacheIsWrittenInTheProfileNamespace)
{
    const auto xml = emit(FileDeliveryTable::FDT_NS_3GPP_CONSOLIDATED_V2, "", true, std::nullopt);
    EXPECT_TRUE(contains(xml, "<Cache-Control>")) << xml;
    EXPECT_TRUE(contains(xml, "<no-cache>true</no-cache>")) << xml;
    EXPECT_FALSE(contains(xml, "mbms2007:")) << xml;
}

TEST(ProfiledCacheControlTest, WrittenUnderTheProfiledSchemaIsReadBack)
{
    const auto expires = only_entry(emit(FileDeliveryTable::FDT_NS_3GPP_CONSOLIDATED_V2, "", false, 331129630));
    EXPECT_EQ(expires.cache_control.cache_expires, std::optional<uint64_t>(331129630));
    EXPECT_FALSE(expires.cache_control.no_cache);

    const auto no_cache = only_entry(emit(FileDeliveryTable::FDT_NS_3GPP_CONSOLIDATED_V2, "", true, std::nullopt));
    EXPECT_TRUE(no_cache.cache_control.no_cache);
    EXPECT_FALSE(no_cache.cache_control.cache_expires.has_value());
}

TEST(ProfiledCacheControlTest, WrittenUnderTheExtendedSchemaKeepsTheMbms2007Names)
{
    const auto xml = emit(FileDeliveryTable::FDT_NS_DRAFT_2005, "", false, 331129630);
    EXPECT_TRUE(contains(xml, "<mbms2007:Cache-Control>")) << xml;
    EXPECT_TRUE(contains(xml, "<mbms2007:Expires>331129630</mbms2007:Expires>")) << xml;
    EXPECT_EQ(only_entry(xml).cache_control.cache_expires, std::optional<uint64_t>(331129630));
}

TEST(ProfiledCacheControlTest, ReadAsTheExampleOfTheSpecificationWritesIt)
{
    const auto entry = only_entry(profiled("", "<Cache-Control><Expires>331129630</Expires></Cache-Control>"));
    EXPECT_EQ(entry.cache_control.cache_expires, std::optional<uint64_t>(331129630));
    EXPECT_FALSE(entry.cache_control.no_cache);
}

TEST(ProfiledCacheControlTest, NoCacheOfTheProfileNamespaceIsRead)
{
    const auto entry = only_entry(profiled("", "<Cache-Control><no-cache>true</no-cache></Cache-Control>"));
    EXPECT_TRUE(entry.cache_control.no_cache);
}

TEST(ProfiledCacheControlTest, Mbms2007NamesUnderTheProfiledRootAreStillRead)
{
    const auto entry = only_entry(profiled("", "<mbms2007:Cache-Control xmlns:mbms2007=\"" + MBMS2007_NS +
                                               "\"><mbms2007:Expires>331129630</mbms2007:Expires></mbms2007:Cache-Control>"));
    EXPECT_EQ(entry.cache_control.cache_expires, std::optional<uint64_t>(331129630));

    const auto no_cache = only_entry(profiled("", "<mbms2007:Cache-Control xmlns:mbms2007=\"" + MBMS2007_NS +
                                                  "\"><mbms2007:no-cache>true</mbms2007:no-cache></mbms2007:Cache-Control>"));
    EXPECT_TRUE(no_cache.cache_control.no_cache);
}

TEST(ProfiledCacheControlTest, NoDirectiveGivesNoCacheControl)
{
    const auto entry = only_entry(profiled("", ""));
    EXPECT_FALSE(entry.cache_control.no_cache);
    EXPECT_FALSE(entry.cache_control.cache_expires.has_value());
}
