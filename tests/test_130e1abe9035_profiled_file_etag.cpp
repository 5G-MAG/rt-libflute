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
// The name under which the File-ETag attribute is written in the FDT Instance of the profiled schema.
// Case 130e1abe9035 (File-ETag, board card 280).
//
// The profiled schema of TS 26.346 V19.3.0 (clause L.6.1, listing L.6.1-1) has the target namespace urn:3GPP:metadata:2022:FLUTE:FDT and
// elementFormDefault qualified, and its FileType declares the attribute File-ETag of type xs:string without a namespace (the attribute
// form default is unqualified).
//
// TS 26.346 V19.3.0 clause L.6.2: “The File-ETag represents the value of the entity tag as specified in section 8.8.3 of RFC 9110 [155] which may also serve as the version identifier of the file object described by the FDT Instance.”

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
    const std::string MBMS2012_NS = "urn:3GPP:metadata:2012:MBMS:FLUTE:FDT";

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
TEST(ProfiledFileEtagTest, WrittenWithoutANamespace)
{
    const auto xml = emit(FileDeliveryTable::FDT_NS_3GPP_CONSOLIDATED_V2, "\"v1\"", false, std::nullopt);
    EXPECT_TRUE(contains(xml, " File-ETag=\"&quot;v1&quot;\"")) << xml;
    EXPECT_FALSE(contains(xml, "mbms2012:File-ETag")) << xml;
}

TEST(ProfiledFileEtagTest, WrittenUnderTheProfiledSchemaIsReadBack)
{
    const auto entry = only_entry(emit(FileDeliveryTable::FDT_NS_3GPP_CONSOLIDATED_V2, "\"v1\"", false, std::nullopt));
    EXPECT_EQ(entry.etag, "\"v1\"");
}

TEST(ProfiledFileEtagTest, WrittenUnderTheExtendedSchemaKeepsTheMbms2012Name)
{
    const auto xml = emit(FileDeliveryTable::FDT_NS_DRAFT_2005, "v1", false, std::nullopt);
    EXPECT_TRUE(contains(xml, "mbms2012:File-ETag=\"v1\"")) << xml;
    EXPECT_EQ(only_entry(xml).etag, "v1");
}

TEST(ProfiledFileEtagTest, BothWaysOfWritingTheAttributeAreRead)
{
    EXPECT_EQ(only_entry(profiled("File-ETag=\"abc\"", "")).etag, "abc");
    EXPECT_EQ(only_entry(profiled("xmlns:mbms2012=\"" + MBMS2012_NS + "\" mbms2012:File-ETag=\"abc\"", "")).etag, "abc");
}
