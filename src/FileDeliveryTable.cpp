// libflute - FLUTE/ALC library
//
// Copyright (C) 2021 Klaus Kühnhammer (Österreichische Rundfunksender GmbH & Co KG)
//               2025 British Broadcasting Corporation (David Waring <david.waring2@bbc.co.uk>)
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
#include <stdexcept>
#include "FileDeliveryTable.h"
#include "WallClock.h"
#include "tinyxml2.h"
#include <chrono>
#include <cstdio>
#include <limits>
#include <iostream>
#include <string>
#include <string_view>
#include <map>
#include "spdlog/spdlog.h"
#include "base64.h"

namespace {

/* The Raptor scheme-specific FEC Object Transmission Information, carried in the FDT as one
   base64 attribute rather than as separate fields.

   RFC 5053 clause 3.2.3: "a 4-octet field consisting of the parameters Z (2 octets), N (1 octet),
   and Al (1 octet)"

   The FDT attribute that carries it is FEC-OTI-Scheme-Specific-Info, typed xs:base64Binary by the
   TS 26.346 annex L.6.1 profiled schema at both the FDT-Instance and File levels.

   Compact No-Code has no scheme-specific OTI to carry: RFC 3695 clause 3 specifies a FEC Payload
   ID for it and defines no scheme-specific element, and the schema makes the attribute
   use="optional", so it is simply omitted for that scheme. */
std::string encode_raptor_scheme_specific(uint16_t z, uint8_t n, uint8_t al)
{
  std::string raw;
  raw.push_back(static_cast<char>((z >> 8) & 0xFF));
  raw.push_back(static_cast<char>(z & 0xFF));
  raw.push_back(static_cast<char>(n));
  raw.push_back(static_cast<char>(al));
  return base64_encode(raw);
}

// Returns false when the attribute is not a well-formed 4-octet field.
bool decode_raptor_scheme_specific(const std::string &b64, uint16_t &z, uint8_t &n, uint8_t &al)
{
  const auto raw = base64_decode(b64);
  if (raw.size() != 4) return false;
  z  = static_cast<uint16_t>((static_cast<uint8_t>(raw[0]) << 8) | static_cast<uint8_t>(raw[1]));
  n  = static_cast<uint8_t>(raw[2]);
  al = static_cast<uint8_t>(raw[3]);
  return true;
}

}  // namespace


namespace {
  class XMLNamespaces {
  public:
    XMLNamespaces() :_default_ns() ,_prefix_to_ns_map() {};
    XMLNamespaces(const XMLNamespaces &to_copy) :_default_ns(to_copy._default_ns) ,_prefix_to_ns_map(to_copy._prefix_to_ns_map) {};
    XMLNamespaces(XMLNamespaces &&to_move) :_default_ns(std::move(to_move._default_ns)) ,_prefix_to_ns_map(std::move(to_move._prefix_to_ns_map)) {};
    XMLNamespaces(const tinyxml2::XMLElement *element, const XMLNamespaces &parent_ns = XMLNamespaces());

    const tinyxml2::XMLElement *findChildElement(const tinyxml2::XMLElement *element, const std::string &name, const std::string &ns = std::string()) const;
    const tinyxml2::XMLElement *findSiblingElement(const tinyxml2::XMLElement *child_elem, const std::string &name, const std::string &ns = std::string()) const;
    const tinyxml2::XMLAttribute *findAttribute(const tinyxml2::XMLElement *element, const std::string &name, const std::string &ns = std::string()) const;
    bool matches(const std::string &prefixed_name, const std::string &name, const std::string &ns = std::string()) const;
    const std::string &elementNamespace(const tinyxml2::XMLElement *element) const;

  private:
    std::string _default_ns;   // namespace given for "xmlns=..."
    std::map<std::string, std::string> _prefix_to_ns_map; // namespaces given for "xmlns:prefix=..."
  };

  XMLNamespaces::XMLNamespaces(const tinyxml2::XMLElement *element, const XMLNamespaces &parent_ns)
    :_default_ns(parent_ns._default_ns)
    ,_prefix_to_ns_map(parent_ns._prefix_to_ns_map)
  {
    if (!element) return;
    for (auto attr_ptr = element->FirstAttribute(); attr_ptr; attr_ptr = attr_ptr->Next()) {
      std::string attr_name = attr_ptr->Name();
      if (attr_name == "xmlns") {
        _default_ns = std::string(attr_ptr->Value());
      } else if (attr_name.substr(0,6) == "xmlns:") {
        _prefix_to_ns_map.insert(std::make_pair(attr_name.substr(6), std::string(attr_ptr->Value())));
      }
    }
  }

  const tinyxml2::XMLElement *XMLNamespaces::findChildElement(const tinyxml2::XMLElement *element, const std::string &name, const std::string &ns) const
  {
    if (!element) return nullptr;
    auto elem_ptr = element->FirstChildElement();
    if (!elem_ptr) return nullptr;
    XMLNamespaces child_ns(elem_ptr, *this);
    if (child_ns.matches(elem_ptr->Name(), name, ns)) return elem_ptr;
    return findSiblingElement(elem_ptr, name, ns);
  }

  const tinyxml2::XMLElement *XMLNamespaces::findSiblingElement(const tinyxml2::XMLElement *child_elem, const std::string &name, const std::string &ns) const
  {
    if (!child_elem) return nullptr;
    for (auto elem_ptr = child_elem->NextSiblingElement(); elem_ptr; elem_ptr = elem_ptr->NextSiblingElement()) {
      XMLNamespaces child_ns(elem_ptr, *this);
      if (child_ns.matches(elem_ptr->Name(), name, ns)) return elem_ptr;
    }
    return nullptr;
  }

  const tinyxml2::XMLAttribute *XMLNamespaces::findAttribute(const tinyxml2::XMLElement *element, const std::string &name, const std::string &ns) const
  {
    const std::string &elem_ns = elementNamespace(element);
    for (auto attr_ptr = element->FirstAttribute(); attr_ptr; attr_ptr = attr_ptr->Next()) {
      XMLNamespaces attr_ns(*this);
      attr_ns._default_ns = elem_ns;
      if (attr_ns.matches(attr_ptr->Name(), name, ns)) return attr_ptr;
    }
    return nullptr;
  }

  bool XMLNamespaces::matches(const std::string &prefixed_name, const std::string &name, const std::string &ns) const
  {
    std::string match_ns(_default_ns);
    std::string match_name(prefixed_name);
    auto pos = match_name.find_first_of(':');
    if (pos != std::string::npos) {
      auto prefix = match_name.substr(0,pos);
      match_name.erase(0,pos+1);
      auto it = _prefix_to_ns_map.find(prefix);
      if (it != _prefix_to_ns_map.end()) {
        match_ns = _prefix_to_ns_map.at(prefix);
      } else {
        match_ns = prefix;
      }
    }
    return name == match_name && ns == match_ns;
  }

  const std::string &XMLNamespaces::elementNamespace(const tinyxml2::XMLElement *element) const
  {
    std::string elem_name(element->Name());
    auto pos = elem_name.find_first_of(':');
    if (pos != std::string::npos) {
      auto elem_prefix = elem_name.substr(0,pos);
      auto it = _prefix_to_ns_map.find(elem_prefix);
      if (it != _prefix_to_ns_map.end()) {
        return _prefix_to_ns_map.at(elem_prefix);
      } else {
        static const std::string unknown("<Unknown>");
        return unknown;
      }
    }
    return _default_ns;
  }
}

namespace {

  /* Days from 1970-01-01 to a date of the proleptic Gregorian calendar, and back. */
  int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
  {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
  }

  void civil_from_days(int64_t z, int64_t &y, unsigned &m, unsigned &d)
  {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = static_cast<int64_t>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
  }

  bool is_leap_year(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

  /* An xs:dateTime that carries a time zone: CCYY-MM-DDThh:mm:ss[.s+](Z|(+|-)hh:mm), the form of the
     Repair-Start attribute of TS 26.346 V19.3.0 clauses 7.2.10.2 and L.6.1 ("type="xs:dateTime"").

     Read as XML Schema Part 2 defines the type: 24:00:00 is the end of the day (the same instant as 00:00:00 of the next),
     a fraction may have any number of digits (those beyond the ninth are dropped), and an offset runs to 14:00.

     Not read: a value without a time zone. It is a valid xs:dateTime, but XML Schema leaves its instant undetermined
     (it cannot be ordered against the clock to within 14 hours), TS 26.346 says nothing about it, and reading it as UTC
     would be a guess about when repair may start; it is ignored like an absent attribute (DEFECTS S49 of the records).
     Not read either: a year other than four digits, or one that the system clock cannot represent (before 1678 or after
     2261 with a nanosecond clock): such an instant is ignored, not clamped, so that no wrapped value is ever used. */
  std::optional<std::chrono::system_clock::time_point> parse_xs_datetime(const std::string &text)
  {
    size_t i = 0;
    const size_t n = text.size();
    auto digits = [&](size_t count, int &out) -> bool {
      if (i + count > n) return false;
      int v = 0;
      for (size_t k = 0; k < count; k++) {
        const char c = text[i + k];
        if (c < '0' || c > '9') return false;
        v = v * 10 + (c - '0');
      }
      i += count;
      out = v;
      return true;
    };
    auto literal = [&](char c) -> bool {
      if (i < n && text[i] == c) { i++; return true; }
      return false;
    };

    int year, month, day, hour, minute, second;
    if (!digits(4, year) || !literal('-') || !digits(2, month) || !literal('-') || !digits(2, day) ||
        !literal('T') || !digits(2, hour) || !literal(':') || !digits(2, minute) || !literal(':') ||
        !digits(2, second)) {
      return std::nullopt;
    }

    int64_t fraction_ns = 0;
    if (literal('.')) {
      const size_t first = i;
      int64_t scale = 100000000;
      while (i < n && text[i] >= '0' && text[i] <= '9') {
        if (scale > 0) {
          fraction_ns += (text[i] - '0') * scale;
          scale /= 10;
        }
        i++;
      }
      if (i == first) return std::nullopt;
    }

    int64_t offset_s = 0;
    if (literal('Z')) {
      // UTC
    } else if (i < n && (text[i] == '+' || text[i] == '-')) {
      const int sign = text[i] == '-' ? -1 : 1;
      i++;
      int offset_h, offset_m;
      if (!digits(2, offset_h) || !literal(':') || !digits(2, offset_m)) return std::nullopt;
      if (offset_h > 14 || offset_m > 59 || (offset_h == 14 && offset_m > 0)) return std::nullopt;
      offset_s = sign * (offset_h * 3600 + offset_m * 60);
    } else {
      return std::nullopt;
    }
    if (i != n) return std::nullopt;

    static const unsigned days_in_month[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    // 24:00:00 is the end of the day, and only with no minutes, seconds or fraction after it.
    int extra_day_s = 0;
    if (hour == 24) {
        if (minute != 0 || second != 0 || fraction_ns != 0) return std::nullopt;
        hour = 0;
        extra_day_s = 86400;
    }
    if (month < 1 || month > 12 || hour > 23 || minute > 59 || second > 59) return std::nullopt;
    const unsigned last_day = days_in_month[month - 1] + ((month == 2 && is_leap_year(year)) ? 1 : 0);
    if (day < 1 || static_cast<unsigned>(day) > last_day) return std::nullopt;

    const int64_t seconds = days_from_civil(year, month, day) * 86400 + hour * 3600 + minute * 60 + second - offset_s + extra_day_s;
    // The seconds and the fraction have to fit the clock's duration; one that does not is refused, never wrapped.
    using Rep = std::chrono::system_clock::duration;
    const int64_t per_second = std::chrono::duration_cast<Rep>(std::chrono::seconds(1)).count();
    const int64_t limit = std::numeric_limits<Rep::rep>::max() / per_second - 1;
    if (seconds > limit || seconds < -limit) return std::nullopt;
    return std::chrono::system_clock::time_point(
        std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::seconds(seconds) +
                                                                        std::chrono::nanoseconds(fraction_ns)));
  }

  /* The same form, in UTC, with a fraction only when there is one. */
  std::string format_xs_datetime(const std::chrono::system_clock::time_point &tp)
  {
    const int64_t ns_total =
        std::chrono::duration_cast<std::chrono::nanoseconds>(tp.time_since_epoch()).count();
    int64_t seconds = ns_total / 1000000000;
    int64_t fraction_ns = ns_total % 1000000000;
    if (fraction_ns < 0) { fraction_ns += 1000000000; seconds -= 1; }
    int64_t days = seconds / 86400;
    int64_t in_day = seconds % 86400;
    if (in_day < 0) { in_day += 86400; days -= 1; }
    int64_t year;
    unsigned month, day;
    civil_from_days(days, year, month, day);

    char buffer[64];
    snprintf(buffer, sizeof(buffer), "%04lld-%02u-%02uT%02lld:%02lld:%02lld", static_cast<long long>(year), month,
             day, static_cast<long long>(in_day / 3600), static_cast<long long>((in_day % 3600) / 60),
             static_cast<long long>(in_day % 60));
    std::string out(buffer);
    if (fraction_ns != 0) {
      char fraction[16];
      snprintf(fraction, sizeof(fraction), ".%09lld", static_cast<long long>(fraction_ns));
      std::string f(fraction);
      while (f.back() == '0') f.pop_back();
      out += f;
    }
    return out + "Z";
  }

  /* An xs:unsignedInt, the type of Repair-Limit-Percentage: decimal digits, optionally preceded by a sign and by any number of
     zeros, with a value up to 4294967295. A minus sign is valid for zero only ("-0" is the lexical form of 0). */
  std::optional<uint32_t> parse_xs_unsigned_int(const std::string &text)
  {
    size_t i = 0;
    const bool minus = !text.empty() && text[0] == '-';
    if (i < text.size() && (text[i] == '+' || text[i] == '-')) i++;
    if (i == text.size()) return std::nullopt;
    for (size_t k = i; k < text.size(); k++) {
      if (text[k] < '0' || text[k] > '9') return std::nullopt;
    }
    while (i + 1 < text.size() && text[i] == '0') i++;
    if (text.size() - i > 10) return std::nullopt;
    uint64_t v = 0;
    for (; i < text.size(); i++) v = v * 10 + static_cast<uint64_t>(text[i] - '0');
    if (v > 0xFFFFFFFFULL || (minus && v != 0)) return std::nullopt;
    return static_cast<uint32_t>(v);
  }

}  // namespace

bool LibFlute::FileDeliveryTable::FileEntry::operator==(const LibFlute::FileDeliveryTable::FileEntry &other) const
{
  return toi == other.toi && content_length == other.content_length && expires == other.expires &&
         cache_control.no_cache == other.cache_control.no_cache && fec_oti == other.fec_oti &&
         cache_control.cache_expires == other.cache_control.cache_expires && content_location == other.content_location &&
         content_md5 == other.content_md5 && content_type == other.content_type && content_encoding == other.content_encoding &&
         etag == other.etag && repair_start == other.repair_start &&
         repair_limit_percentage == other.repair_limit_percentage && fec_redundancy_level == other.fec_redundancy_level;
}

LibFlute::FileDeliveryTable::FileDeliveryTable(uint32_t instance_id, FecOti fec_oti, FdtNamespace fdt_namespace,
                                               Profile profile)
  : _instance_id( instance_id )
  , _instance_id_sent( instance_id - 1 )
  , _profile( profile )
  , _global_fec_oti( fec_oti )
  , _fdt_namespace( fdt_namespace )
{
  /* Each 3GPP profile fixes the FDT schema, so the namespace is taken from the profile rather than
     from a separate argument that could disagree with it.

     TS 26.517 V18.6.0 clause 6.2.1, for Profile::MBS: "The MBSTF shall use the Profiled FDT Schema
     according to clause L.6 of TS 26.346 [7] to describe the object list currently being
     transmitted in the MBS Distribution Session."

     TS 26.346 V18.2.0 clause 7.2.9, for Profile::MBMS::Download: "The extended FLUTE FDT instance schema
     defined in clause 7.2.10.1 (based on the one in RFC 3926 [9]) shall be used."

     General FLUTE keeps whatever the caller asked for, RFC 3926 fixing no namespace. */
  /* TS 26.346 V18.2.0 clause 7.2.9: "When the FEC Encoding ID indicates the "Compact No-Code FEC
     scheme", the value of this data element shall not exceed 65535, consistent with the 16-bit
     constraint on the Encoding Symbol ID". Refused at construction rather than clamped: clamping
     would silently repartition the object and leave the operator's configuration unexplained. */
  if (is_3gpp(_profile) && _global_fec_oti.encoding_id == FecScheme::CompactNoCode &&
      _global_fec_oti.max_source_block_length > 65535) {
    throw std::runtime_error(
        "FEC-OTI-Maximum-Source-Block-Length exceeds the 65535 the 3GPP profiles allow for the "
        "Compact No-Code FEC scheme");
  }

  if (_profile == Profile::MBS) {
    _fdt_namespace = FDT_NS_3GPP_CONSOLIDATED_V2;
  } else if (_profile == Profile::MBMS::Download) {
    _fdt_namespace = FDT_NS_DRAFT_2005;
  }
}

LibFlute::FileDeliveryTable::FileDeliveryTable(uint32_t instance_id, char* buffer, size_t len) 
  : _instance_id( instance_id )
  , _instance_id_sent( instance_id - 1 )
  , _global_fec_oti()
{
  static const std::string mbms2007_ns("urn:3GPP:metadata:2007:MBMS:FLUTE:FDT"); // 3GPP TS 26.346 Clause 7.2.10.2
  static const std::string mbms2012_ns("urn:3GPP:metadata:2012:MBMS:FLUTE:FDT"); // 3GPP TS 26.346 Clause 7.2.10.2
  static const std::string mbms2025_ns("urn:3GPP:metadata:2025:MBMS:FLUTE:FDT"); // 3GPP TS 26.346 V19.3.0 Clause 7.2.10.2
  tinyxml2::XMLDocument doc(true, tinyxml2::COLLAPSE_WHITESPACE);
  doc.Parse(buffer, len);
  auto fdt_instance = doc.RootElement();
  // A malformed / truncated FDT buffer leaves no root element; every access
  // below (elementNamespace, Name(), ...) would then dereference null and crash
  // the receiver. Throw instead so Receiver::handle_receive_from's
  // catch(std::exception&) drops the bad FDT and keeps the client alive.
  if (doc.Error() || fdt_instance == nullptr) {
    spdlog::warn("FDT parse failed ({}) at line {}, len={}",
                 doc.ErrorName() ? doc.ErrorName() : "?", doc.ErrorLineNum(), len);
    throw std::runtime_error(std::string("FDT XML parse failed: ") +
                             (doc.ErrorName() ? doc.ErrorName() : "no root element"));
  }
  XMLNamespaces root_ns(fdt_instance);
  auto fdt_ns = root_ns.elementNamespace(fdt_instance);
  if (!root_ns.matches(fdt_instance->Name(), "FDT-Instance", fdt_ns)) {
    throw std::runtime_error("Root element is not FDT-Instance");
  }

  if (fdt_ns == "") {
    _fdt_namespace = FDT_NS_NONE;
  } else if (fdt_ns == "http://www.example.com/flute") { // RFC 3926 Section 3.4.2
    _fdt_namespace = FDT_NS_RFC3926;
  } else if (fdt_ns == "urn:IETF:metadata:2005:FLUTE:FDT") { // 3GPP TS 26.346 Clause 7.2.10.1
    _fdt_namespace = FDT_NS_DRAFT_2005;
//  } else if (fdt_ns == "urn:ietf:params:xml:ns:fdt") { // RFC 6726 - FLUTEv2 - needs more work
//    _fdt_namespace = FDT_NS_RFC6726;
  } else if (fdt_ns == "urn:3GPP:metadata:2022:FLUTE:FDT") { // 3GPP TS 26.346 Clause L.6.1
    _fdt_namespace = FDT_NS_3GPP_CONSOLIDATED_V2;
  } else {
    throw std::runtime_error("FDT namespace not recognised");
  }

  _expires = std::stoull(root_ns.findAttribute(fdt_instance, "Expires", fdt_ns)->Value());

  auto complete_attr = root_ns.findAttribute(fdt_instance, "Complete", fdt_ns);
  if (complete_attr != nullptr) {
    std::string val(complete_attr->Value());
    _complete = (val == "true" || val == "1");
  }

  /* Bounded by the length the caller passed, not by a terminator. The buffer is the bytes taken
     off the wire and nothing guarantees a NUL within len, so formatting it as a C string reads
     past the object. See 5G-MAG/rt-libflute#111. */
  spdlog::debug("Received new FDT with instance ID {}: {}", instance_id,
                std::string_view(buffer, len));

  auto val = root_ns.findAttribute(fdt_instance, "FEC-OTI-FEC-Encoding-ID", fdt_ns);
  if (val != nullptr) {
    /* Refuse an identifier naming no scheme this library implements, rather than casting it into
       the enumeration and discovering it several layers down. A sender under either 3GPP profile
       may not use one (TS 26.346 V18.2.0 clause L.4.7 names the admissible schemes), and an
       unprofiled sender using one this library cannot decode is equally undeliverable. */
    auto scheme = fec_scheme_from_encoding_id(strtoul(val->Value(), nullptr, 0));
    if (!scheme) {
      throw std::runtime_error(
          std::string("FDT-Instance FEC-OTI-FEC-Encoding-ID names no FEC scheme this library "
                      "implements: ") + val->Value());
    }
    _global_fec_oti.encoding_id = *scheme;
  }

  val = root_ns.findAttribute(fdt_instance, "FEC-OTI-FEC-Instance-ID", fdt_ns);
  if (val != nullptr) {
    _global_fec_oti.instance_id = strtoul(val->Value(), nullptr, 0);
  }

  val = root_ns.findAttribute(fdt_instance, "FEC-OTI-Maximum-Source-Block-Length", fdt_ns);
  if (val != nullptr) {
    _global_fec_oti.max_source_block_length = strtoul(val->Value(), nullptr, 0);
  }

  val = root_ns.findAttribute(fdt_instance, "FEC-OTI-Encoding-Symbol-Length", fdt_ns);
  if (val != nullptr) {
    _global_fec_oti.encoding_symbol_length = strtoul(val->Value(), nullptr, 0);
  }

  val = root_ns.findAttribute(fdt_instance, "FEC-OTI-Max-Number-of-Encoding-Symbols", fdt_ns);
  if (val != nullptr) {
    _global_fec_oti.max_number_of_encoding_symbols = strtoul(val->Value(), nullptr, 0);
  }

  // Raptor scheme-specific OTI, read from the one attribute the schema defines for it. A
  // malformed value is ignored rather than fatal: the Common FEC OTI alone is enough to receive
  // a Compact No-Code session, and refusing the whole FDT would be worse than losing one scheme's
  // parameters.
  val = root_ns.findAttribute(fdt_instance, "FEC-OTI-Scheme-Specific-Info", fdt_ns);
  if (val != nullptr) {
    uint16_t z = 0; uint8_t n = 0, al = 0;
    if (decode_raptor_scheme_specific(val->Value(), z, n, al)) {
      _global_fec_oti.nof_source_blocks = z;
      _global_fec_oti.nof_sub_blocks = n;
      _global_fec_oti.symbol_alignment = al;
    } else {
      spdlog::warn("Ignoring malformed FEC-OTI-Scheme-Specific-Info on the FDT-Instance");
    }
  }

  /* The schema version of the instance, a child element of FDT-Instance. */
  if (auto sv = root_ns.findChildElement(fdt_instance, "schemaVersion", fdt_ns); sv != nullptr && sv->GetText() != nullptr) {
    _schema_version = static_cast<unsigned>(strtoul(sv->GetText(), nullptr, 10));
  }
  spdlog::debug("FDT instance {}: schemaVersion {}, parsed with schema version {}", instance_id, _schema_version,
                effective_schema_version());

  /* Content-Type and Content-Encoding are defined at both the FDT-Instance and the File level, and the value of a File
     element takes precedence over the one of the FDT-Instance.

     TS 26.346 V19.3.0 clause L.4.2: "The following FDT attributes, defined at both the FDT-Instance and File levels,
     shall be carried in the FDT sent by the FLUTE sender, under either the File-Instance or File element, and shall be
     supported by the FLUTE receiver:" (Content-Type first), and the same for Content-Encoding set to 'gzip', which
     "may be carried". */
  std::string instance_content_type;
  val = root_ns.findAttribute(fdt_instance, "Content-Type", fdt_ns);
  if (val != nullptr) {
    instance_content_type = val->Value();
  }

  std::string instance_content_encoding;
  val = root_ns.findAttribute(fdt_instance, "Content-Encoding", fdt_ns);
  if (val != nullptr) {
    instance_content_encoding = val->Value();
  }

  for (auto file = root_ns.findChildElement(fdt_instance, "File", fdt_ns);
      file != nullptr; file = root_ns.findSiblingElement(file, "File", fdt_ns)) {

    XMLNamespaces file_ns(file, root_ns);

    // File required attributes
    auto toi_str = file_ns.findAttribute(file, "TOI", fdt_ns);
    if (toi_str == nullptr) {
      throw std::runtime_error("Missing TOI attribute on File element");
    }
    uint32_t toi = strtoull(toi_str->Value(), nullptr, 0);

    auto content_location = file_ns.findAttribute(file, "Content-Location", fdt_ns);
    if (content_location == nullptr) {
      throw std::runtime_error("Missing Content-Location attribute on File element");
    }

    // File optional attributes
    uint32_t content_length = 0;
    val = file_ns.findAttribute(file, "Content-Length", fdt_ns);
    if (val != nullptr) {
      content_length = strtoull(val->Value(), nullptr, 0);
    }

    /* Parsed before the transfer length below, which depends on whether an encoding is applied. */
    auto content_encoding = instance_content_encoding;
    val = file_ns.findAttribute(file, "Content-Encoding", fdt_ns);
    if (val != nullptr) {
      content_encoding = val->Value();
    }

    uint32_t transfer_length = 0;
    /* Content-Length is the transfer length only when the object is NOT content encoded. With an
       encoding applied the two are different quantities, and using one for the other feeds the
       decompressor a wrong input size.

       RFC 3926 clause 3.4.2: "If the file is not content encoded before transport (and thus the
       "Content-Encoding" attribute is not used) then the transfer length is the length of the
       original file, and in this case the "Content-Length" is also the transfer length."

       So the fallback is applied only in that case. When an encoding IS applied and no
       Transfer-Length was carried, the transfer length is genuinely unknown from this FDT and is
       left at 0 rather than guessed; the decode path then fails with a message naming the cause
       instead of silently truncating its input. See the register entry on the profile conflict
       this exposes. */
    val = file_ns.findAttribute(file, "Transfer-Length", fdt_ns);
    if (val != nullptr) {
      transfer_length = strtoull(val->Value(), nullptr, 0);
    } else if (content_encoding.empty()) {
      transfer_length = content_length;
    } else {
      transfer_length = 0;
      spdlog::warn("File TOI {} is content encoded ({}) but carries no Transfer-Length; its "
                   "transfer length is not derivable from this FDT", toi, content_encoding);
    }

    auto content_md5 = std::string();
    val = file_ns.findAttribute(file, "Content-MD5", fdt_ns);
    if (val != nullptr) {
      content_md5 = val->Value();
    }

    auto content_type = instance_content_type;
    val = file_ns.findAttribute(file, "Content-Type", fdt_ns);
    if (val != nullptr) {
      content_type = val->Value();
    }

    auto encoding_id = _global_fec_oti.encoding_id;
    val = file_ns.findAttribute(file, "FEC-OTI-FEC-Encoding-ID", fdt_ns);
    if (val != nullptr) {
      // Same check as at the FDT-Instance level above; the File level may override it.
      auto scheme = fec_scheme_from_encoding_id(strtoul(val->Value(), nullptr, 0));
      if (!scheme) {
        throw std::runtime_error(
            std::string("File FEC-OTI-FEC-Encoding-ID names no FEC scheme this library "
                        "implements: ") + val->Value());
      }
      encoding_id = *scheme;
    }

    auto fec_instance_id = _global_fec_oti.instance_id;
    val = file_ns.findAttribute(file, "FEC-OTI-FEC-Instance-ID", fdt_ns);
    if (val != nullptr) {
      fec_instance_id = strtoul(val->Value(), nullptr, 0);
    }

    auto max_source_block_length = _global_fec_oti.max_source_block_length;
    val = file_ns.findAttribute(file, "FEC-OTI-Maximum-Source-Block-Length", fdt_ns);
    if (val != nullptr) {
      max_source_block_length = strtoul(val->Value(), nullptr, 0);
    }

    auto encoding_symbol_length = _global_fec_oti.encoding_symbol_length;
    val = file_ns.findAttribute(file, "FEC-OTI-Encoding-Symbol-Length", fdt_ns);
    if (val != nullptr) {
      encoding_symbol_length = strtoul(val->Value(), nullptr, 0);
    }

    auto max_number_of_encoding_symbols = _global_fec_oti.max_number_of_encoding_symbols;
    val = file_ns.findAttribute(file, "FEC-OTI-Max-Number-of-Encoding-Symbols", fdt_ns);
    if (val != nullptr) {
      max_number_of_encoding_symbols = strtoul(val->Value(), nullptr, 0);
    }

    // Same single attribute at the File level, overriding the FDT-Instance value when present.
    auto nof_source_blocks = _global_fec_oti.nof_source_blocks;
    auto nof_sub_blocks = _global_fec_oti.nof_sub_blocks;
    auto symbol_alignment = _global_fec_oti.symbol_alignment;
    val = file_ns.findAttribute(file, "FEC-OTI-Scheme-Specific-Info", fdt_ns);
    if (val != nullptr) {
      uint16_t z = 0; uint8_t n = 0, al = 0;
      if (decode_raptor_scheme_specific(val->Value(), z, n, al)) {
        nof_source_blocks = z;
        nof_sub_blocks = n;
        symbol_alignment = al;
      } else {
        spdlog::warn("Ignoring malformed FEC-OTI-Scheme-Specific-Info on File TOI {}", toi);
      }
    }

    /* File-ETag is written in one of two ways. The profiled schema of TS 26.346 clause L.6.1 declares it on FileType
       without a namespace (xs:attribute name="File-ETag"), so it is read as an attribute of the FDT namespace; the
       extended schema of clause 7.2.10 imports it as mbms2012:File-ETag. Both are the same attribute, which "represents
       the value of the entity tag as specified in section 8.8.3 of RFC 9110" (clause L.6.2, V19.3.0). */
    auto mbms2012_file_etag = "";
    val = file_ns.findAttribute(file, "File-ETag", mbms2012_ns);
    if (val == nullptr) {
      val = file_ns.findAttribute(file, "File-ETag", fdt_ns);
    }
    if (val != nullptr) {
      mbms2012_file_etag = val->Value();
    }

    /* Repair-Start and Repair-Limit-Percentage, TS 26.346 V19.3.0 clause 7.2.9. The extended schema of clause 7.2.10.1
       imports them as mbms2025:Repair-Start and mbms2025:Repair-Limit-Percentage (clause 7.2.10.2); the profiled schema
       of clause L.6.1 declares them on FileType without a namespace. Read both ways, as File-ETag above. A value that
       is not an xs:dateTime with a time zone (Repair-Start) or an xs:unsignedInt (Repair-Limit-Percentage) is ignored
       with a warning: the attribute is optional, and the file is then handled as one that did not carry it. */
    std::optional<std::chrono::system_clock::time_point> repair_start;
    val = file_ns.findAttribute(file, "Repair-Start", mbms2025_ns);
    if (val == nullptr) {
      val = file_ns.findAttribute(file, "Repair-Start", fdt_ns);
    }
    if (val != nullptr) {
      repair_start = parse_xs_datetime(val->Value());
      if (!repair_start) {
        spdlog::warn("Ignoring Repair-Start \"{}\" on File TOI {}: not an xs:dateTime with a time zone, or an instant the system clock cannot represent", val->Value(), toi);
      }
    }

    std::optional<uint32_t> repair_limit_percentage;
    val = file_ns.findAttribute(file, "Repair-Limit-Percentage", mbms2025_ns);
    if (val == nullptr) {
      val = file_ns.findAttribute(file, "Repair-Limit-Percentage", fdt_ns);
    }
    if (val != nullptr) {
      repair_limit_percentage = parse_xs_unsigned_int(val->Value());
      if (!repair_limit_percentage) {
        spdlog::warn("Ignoring Repair-Limit-Percentage \"{}\" on File TOI {}: not an xs:unsignedInt", val->Value(), toi);
      }
    }

    /* FEC-Redundancy-Level, TS 26.346 V19.3.0 clause 7.2.16: an xs:unsignedInt of the mbms2012 namespace (clause 7.2.10.2). A value that is
       not one is ignored with a warning, like the repair attributes above. */
    std::optional<uint32_t> fec_redundancy_level;
    val = file_ns.findAttribute(file, "FEC-Redundancy-Level", mbms2012_ns);
    if (val == nullptr) {
      val = file_ns.findAttribute(file, "FEC-Redundancy-Level", fdt_ns);
    }
    if (val != nullptr) {
      fec_redundancy_level = parse_xs_unsigned_int(val->Value());
      if (!fec_redundancy_level) {
        spdlog::warn("Ignoring FEC-Redundancy-Level \"{}\" on File TOI {}: not an xs:unsignedInt", val->Value(), toi);
      }
    }

    // File optional elements

    bool no_cache = false;
    //bool max_stale = false;
    /* The File element's own Expires attribute, read into its own member. Previously this was
       left at whatever the cache directive said, which made the two indistinguishable on a round
       trip and hid the emit-side defect. */
    uint64_t file_expires = 0;
    auto file_expires_attr = file_ns.findAttribute(file, "Expires", fdt_ns);
    if (file_expires_attr != nullptr) {
      /* TS 26.346 V18.2.0 annex L: "When the optional File@Expires attribute is provided, its value
         shall take precedence over that of the FDT@Expires attribute." Recorded on the entry; the
         effective expiry accessor below applies the precedence so every caller gets it. */
      file_expires = strtoull(file_expires_attr->Value(), nullptr, 0);
    }

    std::optional<uint64_t> cache_expires = std::nullopt;
    /* The profiled schema declares Cache-Control and its children in the namespace of the FDT Instance, the extended schema as mbms2007:, so both are read.
       Basis: 3GPP TS 26.346 V19.3.0, clause L.6.1. */
    auto cc = file_ns.findChildElement(file, "Cache-Control", mbms2007_ns);
    if (cc == nullptr) {
      cc = file_ns.findChildElement(file, "Cache-Control", fdt_ns);
    }
    if (cc) {
      XMLNamespaces cc_ns(cc, file_ns);
      auto cc_child = [&](const std::string &name) {
        auto child = cc_ns.findChildElement(cc, name, mbms2007_ns);
        return child != nullptr ? child : cc_ns.findChildElement(cc, name, fdt_ns);
      };

      // Cache-Control optional elements

      auto no_cache_elem = cc_child("no-cache");
      if (no_cache_elem) {
        no_cache = true;
      }

      //auto max_stale_elem = cc_child("max-stale");
      //if (max_stale_elem) {
      //  max_stale = true;
      //}

      auto expires_elem = cc_child("Expires");
      if (expires_elem && expires_elem->GetText() != nullptr) {
        cache_expires = strtoul(expires_elem->GetText(), nullptr, 0);
      }
    }

    FecOti fec_oti{
      .encoding_id = (FecScheme)encoding_id,
      .instance_id = fec_instance_id,
      .transfer_length = transfer_length,
      .encoding_symbol_length = encoding_symbol_length,
      .max_source_block_length = max_source_block_length,
      .max_number_of_encoding_symbols = max_number_of_encoding_symbols,
      .nof_source_blocks = nof_source_blocks,
      .nof_sub_blocks = nof_sub_blocks,
      .symbol_alignment = symbol_alignment
    };

    FileEntry fe{
      toi,
      std::string(content_location->Value()),
      content_length,
      content_md5,
      content_type,
      file_expires,
      fec_oti,
      {
        no_cache,
        cache_expires
      },
      content_encoding,
      mbms2012_file_etag,
      repair_start,
      repair_limit_percentage,
      fec_redundancy_level
    };
    _file_entries.push_back(fe);
  }
}

namespace {
  /* The wallclock the application installed, the host clock by default (see WallClock): the time that the Expires of an FDT
     Instance is judged against, as Receiver::ntp_seconds_now() and Transmitter::seconds_since_epoch() read it.
     Basis: 3GPP TS 26.502 V19.6.0, clause 4.2.7. */
  auto ntp_seconds_since_epoch() -> uint64_t
  {
    return LibFlute::WallClock::ntp_seconds_now();
  }
}

void LibFlute::FileDeliveryTable::set_expires(uint64_t exp)
{
  /* RFC 3926 clause 3.3: "A sender MUST use an expiry time in the future upon creation of an FDT
     Instance relative to its Sender Current Time (SCT)." An instance created already expired can
     never be used to interpret anything, and a receiver following clause 7.2.9 discards it on
     arrival, so this is refused rather than sent. */
  const auto now = ntp_seconds_since_epoch();
  if (exp <= now) {
    throw std::runtime_error(
        "FDT Instance expiry must be in the future. A receiver discards an instance that has "
        "already expired, so such a session delivers nothing. See the citation at this check.");
  }
  _expires = exp;
}

uint32_t LibFlute::FileDeliveryTable::next_instance_id(uint32_t current, uint64_t current_expires,
                                                        uint64_t now,
                                                        std::map<uint32_t, uint64_t>& expired_instance_ids)
{
  /* RFC 3926 clause 3.4.1: "After reaching the maximum value (2^20-1), the numbering starts again
     from '0'."

     That is the whole sequence, and it has no failure case. The same clause recommends, but does
     not require, that a sender wait for the previous instance carrying a wraparound ID to expire,
     so a reuse that is still live is warned about rather than replaced with a different ID or
     turned into an error. RFC 6726 clause 3.4.1 does make that a prohibition, but this library
     implements RFC 3926, which TS 26.346 clause L.4.1 references as its FLUTE specification. */
  expired_instance_ids[current] = current_expires;

  if (current < kMaxFdtInstanceId) {
    return current + 1;
  }

  const auto previous = expired_instance_ids.find(0);
  if (previous != expired_instance_ids.cend() && previous->second >= now) {
    spdlog::warn("FDT Instance ID wrapping to 0 while the previous instance using it has not yet "
                 "expired (Expires {}, now {})", previous->second, now);
  }
  expired_instance_ids.erase(0);
  return 0;
}

auto LibFlute::FileDeliveryTable::advance_instance_id() -> void
{
  _instance_id = next_instance_id(_instance_id, _expires, ntp_seconds_since_epoch(),
                                  _expired_instance_ids);
}

void LibFlute::FileDeliveryTable::renew()
{
  if (_instance_id == _instance_id_sent) advance_instance_id();
}

auto LibFlute::FileDeliveryTable::add(const FileEntry& fe) -> bool
{
  /* The MBMS Download Profile permits exactly one content encoding, and forbids every other.
     TS 26.346 V18.2.0 clause L.4.2, second list: "The following FDT attribute, defined at both
     the FDT-Instance and File levels, may be carried in the FDT sent by the FLUTE sender, under
     either the File-Instance or File element, and shall be supported by the FLUTE receiver:"
     the single item there is Content-Encoding set to 'gzip'. The third list of the same clause
     then prohibits the attribute "set to a value other than 'gzip'".

     Refused here rather than silently dropped from the emitted FDT. Dropping the attribute would
     leave the payload encoded and the receiver with nothing saying so, which is undecodable
     content rather than a conformant session; RULES.md rule 12 prefers failing loudly over
     quietly adjusting away a caller's misconfiguration. Absent is fine: the attribute is a may. */
  if (is_3gpp(_profile) && !fe.content_encoding.empty() && fe.content_encoding != "gzip") {
    throw std::invalid_argument(
        "Content-Encoding must be absent or gzip in the MBMS Download Profile, got: " +
        fe.content_encoding + ". Use Profile::None for a non-3GPP session.");
  }
  /* Content-Type is required of the sender under either 3GPP profile, so an entry that carries
     none cannot be described conformantly and is refused rather than emitted without it.

     TS 26.346 V18.2.0 clause L.4.2, first list: "The following FDT attributes, defined at both the
     FDT-Instance and File levels, shall be carried in the FDT sent by the FLUTE sender, under
     either the File-Instance or File element, and shall be supported by the FLUTE receiver:"
     Content-Type is its first item.

     The obligation reaches both 3GPP profiles by different routes, and reaches neither of them the
     way it reaches plain FLUTE:

       - MBMS::Download, the MBMS Download Profile, is bound by clause L.4.2 directly.
       - MBS, 5G MBS object distribution, inherits it. TS 26.517 V18.6.0 clause 6.2.1: "If
         FLUTE [12] is used to realise the Object Distribution Method, the MBS Distribution Session
         shall conform to the MBMS Download Profile as defined in clause L.4 of TS 26.346 [7] with
         the additional requirements in clause 6.2 of the present document."
       - None is plain FLUTE and is deliberately left alone. RFC 3926 clause 3.4.2: "Each
         "File" element MUST contain at least two attributes "TOI" and "Content-Location"."
         Content-Type is not among them; the same clause lists it under what a File element "MAY
         contain".

     Refused rather than defaulted. Substituting application/octet-stream would make the FDT
     conformant by asserting a media type nobody established: RFC 9110 clause 8.3 offers that value
     to a recipient that received no Content-Type, not to a sender inventing one, so there is no
     source for the substitution. A caller with genuinely typeless octets says so explicitly with
     set_content_type("application/octet-stream"), which records that it was a decision. */
  if (is_3gpp(_profile) && fe.content_type.empty()) {
    throw std::invalid_argument(
        "Content-Type must be set in the MBMS Download Profile; TOI " + std::to_string(fe.toi) +
        " (" + fe.content_location + ") has none. Set one, or use Profile::None for a "
        "non-3GPP session.");
  }

  /* One entry per TOI: a TOI identifies exactly one transport object within a session, so a second
     entry for the same TOI would describe the same object twice in one FDT Instance. Re-adding an
     already-described TOI is a normal event for a repeating sender (a carousel re-sends an object
     under its existing TOI), so replace in place rather than appending a duplicate, and report
     whether anything actually changed so a caller need not reissue an identical instance. */
  for (auto &existing : _file_entries) {
    if (existing.toi == fe.toi) {
      if (existing == fe) return false;
      existing = fe;
      if (_instance_id == _instance_id_sent) advance_instance_id();
      return true;
    }
  }
  if (_instance_id == _instance_id_sent) advance_instance_id();
  _file_entries.push_back(fe);
  return true;
}

auto LibFlute::FileDeliveryTable::remove(uint32_t toi) -> void
{
  for (auto it = _file_entries.cbegin(); it != _file_entries.cend();) {
    if (it->toi == toi) {
      it = _file_entries.erase(it);
    } else {
      ++it;
    }
  }
  if (_instance_id == _instance_id_sent) advance_instance_id();
}

auto LibFlute::FileDeliveryTable::effective_schema_version() const -> unsigned {
  unsigned known = 0;
  if (_fdt_namespace == FDT_NS_3GPP_CONSOLIDATED_V2) {
    known = PROFILED_SCHEMA_VERSION;
  } else if (_fdt_namespace == FDT_NS_DRAFT_2005) {
    known = EXTENDED_SCHEMA_VERSION;
  }
  return (_schema_version != 0 && _schema_version < known) ? _schema_version : known;
}

auto LibFlute::FileDeliveryTable::to_string() const -> std::string {
  tinyxml2::XMLDocument doc;
  doc.InsertFirstChild( doc.NewDeclaration() );
  auto root = doc.NewElement("FDT-Instance");
  switch (_fdt_namespace) {
    case FDT_NS_RFC3926:
      // RFC 3926 Section 3.4.2
      root->SetAttribute("xmlns", "http://www.example.com/flute");
      break;
    case FDT_NS_DRAFT_2005:
      // 3GPP TS 26.346 Clause 7.2.10.1
      root->SetAttribute("xmlns", "urn:IETF:metadata:2005:FLUTE:FDT");
      break;
//    case FDT_NS_RFC6726:  // FLUTE v2 - Will need other things implementing to use this
//      // RFC 6726
//      root->SetAttribute("xmlns", "urn:ietf:params:xml:ns:fdt");
//      break;
    case FDT_NS_3GPP_CONSOLIDATED_V2:
      // 3GPP TS 26.346 Clause L.6.1
      root->SetAttribute("xmlns", "urn:3GPP:metadata:2022:FLUTE:FDT");
      break;
    default:
      break;
  }
  root->SetAttribute("Expires", std::to_string(_expires).c_str());
  /* The Complete attribute is permitted by RFC 3926 clause 3.4.2, which makes it optional on the
     FDT-Instance element, but the MBMS Download Profile forbids a sender using it.
     TS 26.346 V18.2.0 clause L.4.3: "The following parameters, defined at the FDT-Instance level,
     shall not be used by the FLUTE sender:"
     Complete is the first item of that list.

     Sender-only. The parser above is deliberately untouched, because the same clause's NOTE makes
     receiver support for this one mandatory: "With the exception of Complete, which is mandatory,
     these parameters are optional to support by the FLUTE receiver." Reading the prohibition as
     binding both directions would break reception from a conformant peer. */
  if (_complete && !is_3gpp(_profile)) root->SetAttribute("Complete", "true");
  root->SetAttribute("FEC-OTI-FEC-Encoding-ID", (unsigned)_global_fec_oti.encoding_id);
  /* The existing guard is on the value, not on the profile: it withholds the attribute only when
     the instance ID happens to be 0. The MBMS Download Profile forbids it outright, at both
     levels, whatever the value.
     TS 26.346 V18.2.0 clause L.4.2, third list: "The following FDT parameters, defined at both
     the FDT-Instance and File levels, shall not be used by the FLUTE sender, in either the
     File-Instance or File element:"
     FEC-OTI-FEC-Instance-ID is the second item, annotated there as not applicable to the
     Release 9 FEC schemes. Sender-only: that clause's NOTE 2 leaves these "optional to support
     by the FLUTE receiver", so both parsers stay. */
  /* Stricter than the profile: the FEC building block forbids this element outright for the
     schemes this library implements, so it is withheld in both profiles rather than only under
     the 3GPP one.
     RFC 5052 clause 6.2.4: "The FEC Instance ID MUST be used by all Under-Specified FEC schemes
     and MUST NOT be used by Fully-Specified FEC Schemes."

     Both schemes here are Fully-Specified, stated by their own defining documents.
     RFC 3695: "This document also describes the Fully-Specified FEC scheme corresponding to FEC
     Encoding ID 0."
     RFC 5053: "The Raptor FEC Scheme is a Fully-Specified FEC Scheme corresponding to FEC
     Encoding ID 1."

     The 3GPP profile forbids it too, so this satisfies that as well.
     TS 26.346 V18.2.0 clause L.4.2, third list: "The following FDT parameters, defined at both
     the FDT-Instance and File levels, shall not be used by the FLUTE sender, in either the
     File-Instance or File element:"
     FEC-OTI-FEC-Instance-ID is the second item, annotated there as not applicable to the
     Release 9 FEC schemes.

     Sender-only, so both parsers stay. The member is kept rather than removed because an
     Under-Specified scheme would need it, and removing it would erase the reason it exists
     (rule 14).
     TS 26.346 V18.2.0 clause L.4.2, NOTE 2: "These parameters are optional to support by the
     FLUTE receiver." */
  (void)_global_fec_oti.instance_id;  // never emitted: see above
  root->SetAttribute("FEC-OTI-Maximum-Source-Block-Length", (unsigned)_global_fec_oti.max_source_block_length);
  root->SetAttribute("FEC-OTI-Encoding-Symbol-Length", (unsigned)_global_fec_oti.encoding_symbol_length);
  if (_global_fec_oti.encoding_id == FecScheme::Raptor) {
    // Raptor scheme-specific OTI (RFC 5053 §3.2.3)
    /* One base64 attribute, not three invented ones. The names previously emitted here,
       FEC-OTI-Number-Of-Source-Blocks, FEC-OTI-Number-Of-Sub-Blocks and
       FEC-OTI-Symbol-Alignment-Parameter, appear in no specification: zero occurrences in
       TS 26.346, and RFC 5053 defines no FDT mapping of its own. See the helper above. */
    root->SetAttribute("FEC-OTI-Scheme-Specific-Info",
                       encode_raptor_scheme_specific(_global_fec_oti.nof_source_blocks,
                                                     _global_fec_oti.nof_sub_blocks,
                                                     _global_fec_oti.symbol_alignment).c_str());
  }
  root->SetAttribute("xmlns:mbms2007", "urn:3GPP:metadata:2007:MBMS:FLUTE:FDT"); // 3GPP TS 26.346 Clause 7.2.10.2
  root->SetAttribute("xmlns:mbms2012", "urn:3GPP:metadata:2012:MBMS:FLUTE:FDT"); // 3GPP TS 26.346 Clause 7.2.10.2
  /* Under the profiled schema the repair attributes are declared without a namespace; under any other they are
     the mbms2025 attributes of clause 7.2.10.2 of V19.3.0, and the prefix is declared only when one is written. */
  const bool profiled_schema = _fdt_namespace == FDT_NS_3GPP_CONSOLIDATED_V2;
  if (!profiled_schema) {
    for (const auto& file : _file_entries) {
      if (file.repair_start || file.repair_limit_percentage) {
        root->SetAttribute("xmlns:mbms2025", "urn:3GPP:metadata:2025:MBMS:FLUTE:FDT"); // 3GPP TS 26.346 Clause 7.2.10.2
        break;
      }
    }
  }
  doc.InsertEndChild(root);

  for (const auto& file : _file_entries) {
    auto f = doc.NewElement("File");
    f->SetAttribute("TOI", file.toi);
    f->SetAttribute("Content-Location", file.content_location.c_str());
    f->SetAttribute("Content-Length", file.content_length);
    /* TS 26.346 V18.2.0 clause L.4.4, on the File-level attributes, fourth list:
       "The following attributes shall not be carried in the FDT sent by the FLUTE sender:"
       Transfer-Length is the first item of that list.

       The prohibition binds a sender operating the MBMS Download Profile, which is what
       Profile::MBS selects. Under Profile::None the session is plain RFC 3926, where
       the attribute is permitted, so it is kept. Keyed on the profile rather than on the FDT
       namespace because the namespace says which schema is emitted, not which obligations apply.

       The parser below is deliberately unchanged, because the same clause's NOTE keeps this one
       mandatory for receivers: "With the exception of Transfer-Length, which is mandatory, these
       parameters are optional to support by the FLUTE receiver."

       The receive path substitutes Content-Length for the absent attribute, which is correct only
       where no content encoding was applied (RFC 3926 clause 3.4.2). A content-encoded object has
       no carrier for its transfer length at all under this profile, clause 7.2.8 closing the other
       one:

       TS 26.346 V18.2.0 clause 7.2.8: "FLUTE packets carrying symbols of files (not FDT Instances)
       shall not include an EXT_FTI."

       Raised as 5G-MAG/Standards#212. */
    if (!is_3gpp(_profile) && file.fec_oti.transfer_length)
      f->SetAttribute("Transfer-Length", file.fec_oti.transfer_length);
    if (!file.content_md5.empty()) f->SetAttribute("Content-MD5", file.content_md5.c_str());
    if (!file.content_encoding.empty()) f->SetAttribute("Content-Encoding", file.content_encoding.c_str());
    if (!file.content_type.empty()) f->SetAttribute("Content-Type", file.content_type.c_str());
    if (file.fec_oti.encoding_id != _global_fec_oti.encoding_id)
      f->SetAttribute("FEC-OTI-FEC-Encoding-ID", (unsigned)file.fec_oti.encoding_id);
    // Same RFC 5052 clause 6.2.4 prohibition as at the FDT-Instance level above, and the same
    // clause L.4.2 one, applied at the File level. Never emitted for a Fully-Specified scheme.
    if (file.fec_oti.max_source_block_length != 0 &&
        file.fec_oti.max_source_block_length != _global_fec_oti.max_source_block_length)
      f->SetAttribute("FEC-OTI-Maximum-Source-Block-Length", (unsigned)file.fec_oti.max_source_block_length);
    if (file.fec_oti.encoding_symbol_length != 0 &&
        file.fec_oti.encoding_symbol_length != _global_fec_oti.encoding_symbol_length)
      f->SetAttribute("FEC-OTI-Encoding-Symbol-Length", (unsigned)file.fec_oti.encoding_symbol_length);
    if (file.fec_oti.encoding_id == FecScheme::Raptor) {
      if (file.fec_oti.nof_source_blocks != _global_fec_oti.nof_source_blocks)
        f->SetAttribute("FEC-OTI-Scheme-Specific-Info",
                        encode_raptor_scheme_specific(file.fec_oti.nof_source_blocks,
                                                      file.fec_oti.nof_sub_blocks,
                                                      file.fec_oti.symbol_alignment).c_str());
    }
    /* The profiled schema declares File-ETag as an attribute without a namespace, so it is written without the mbms2012: prefix there.
       Basis: 3GPP TS 26.346 V19.3.0, clause L.6.1. */
    if (!file.etag.empty()) f->SetAttribute(profiled_schema ? "File-ETag" : "mbms2012:File-ETag", file.etag.c_str());
    if (file.repair_start) {
      f->SetAttribute(profiled_schema ? "Repair-Start" : "mbms2025:Repair-Start",
                      format_xs_datetime(*file.repair_start).c_str());
    }
    if (file.repair_limit_percentage) {
      f->SetAttribute(profiled_schema ? "Repair-Limit-Percentage" : "mbms2025:Repair-Limit-Percentage",
                      static_cast<unsigned>(*file.repair_limit_percentage));
    }
    /* The profile that clause L.4.4 describes keeps FEC-Redundancy-Level out of the FDT, so only a session outside it carries the level of
       FEC redundancy of an object. Basis: 3GPP TS 26.346 V19.3.0, clauses L.4.4 and 7.2.16. */
    if (file.fec_redundancy_level && !is_3gpp(_profile)) {
      f->SetAttribute("mbms2012:FEC-Redundancy-Level", static_cast<unsigned>(*file.fec_redundancy_level));
    }
    /* FileType's own Expires attribute, use="optional" in the annex L.6.1 profiled schema, so it
       is emitted only when the caller set one and omitted otherwise. It was never emitted before,
       which meant a File-level expiry could be set through the API and silently not reach the
       wire. Distinct from the cache directive below. */
    if (file.expires) f->SetAttribute("Expires", std::to_string(file.expires).c_str());
    if (file.cache_control.no_cache || file.cache_control.cache_expires) {
      /* The profiled schema declares Cache-Control and its children in the namespace of the FDT Instance, so they are written unprefixed there.
         Basis: 3GPP TS 26.346 V19.3.0, clause L.6.1. */
      auto cc = doc.NewElement(profiled_schema ? "Cache-Control" : "mbms2007:Cache-Control");
      if (file.cache_control.no_cache) {
        auto noc = doc.NewElement(profiled_schema ? "no-cache" : "mbms2007:no-cache");
        noc->SetText("true");
        cc->InsertEndChild(noc);
      } else {
        /* From the cache-control member, not from the File element's own Expires. The two are
           different things: CacheControlType in the annex L.6.1 profiled schema is an xs:choice
           of no-cache, max-stale and Expires, and its Expires is a caching directive, while
           FileType's Expires attribute says when the file itself stops being valid. Taking this
           from file.expires made the emitted directive whatever the file expiry happened to be. */
        auto exp = doc.NewElement(profiled_schema ? "Expires" : "mbms2007:Expires");
        exp->SetText(std::to_string(file.cache_control.cache_expires.value()).c_str());
        cc->InsertEndChild(exp);
      }
      f->InsertEndChild(cc);
    }
    root->InsertEndChild(f);
  }


  /* Both 3GPP schemas make schemaVersion a mandatory child element of FDT-Instance, placed after
     the File elements, and each fixes its own value. Omitting it, or emitting the other schema's
     value, produces a document that does not validate against the schema it declares.

     Keyed on the FDT namespace, because this belongs to the schema being emitted and is meaningless
     in a document that declares neither.

     TS 26.346 V19.3.0 clause L.6.3, for the annex L.6.1 profiled schema: "The BM-SC shall set the
     schemaVersion element to 3 in all instance documents that comply with the FDT schema specified
     in clause 6.1."

     TS 26.346 V19.3.0 clause 7.2.10.1, for the extended schema of that clause: "In this version of
     the present document the network shall set the content of the schemaVersion element, defined as
     a child of the FDT-Instance element, to the value 5."

     (V18.2.0 said 2 and 4.)

     The delimiter element is deliberately not emitted: neither schema's sequence contains one. */
  if (_fdt_namespace == FDT_NS_3GPP_CONSOLIDATED_V2 || _fdt_namespace == FDT_NS_DRAFT_2005) {
    auto sv = doc.NewElement("schemaVersion");
    sv->SetText(_fdt_namespace == FDT_NS_3GPP_CONSOLIDATED_V2 ? PROFILED_SCHEMA_VERSION : EXTENDED_SCHEMA_VERSION);
    root->InsertEndChild(sv);
  }

  tinyxml2::XMLPrinter printer;
  doc.Print(&printer);
  return std::string(printer.CStr());
}
