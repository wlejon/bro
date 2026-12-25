#include "pdf/write/archive.h"

#include "pdf/write/doc.h"
#include "pdf/write/print.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <string_view>
#include <utility>
#include <vector>

namespace bro::pdf::write {

namespace {

// Text in XML; what XML cannot hold is left out.
std::string xml(std::string_view text) {
    std::string out;
    for (const char c : text) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (static_cast<unsigned char>(c) >= 0x20 || c == '\n' || c == '\t') out += c;
    }
    return out;
}

// "D:20261224120000Z" as "2026-12-24T12:00:00Z"; empty when it is not one.
std::string isoDate(const std::string& pdf) {
    if (pdf.size() < 16 || pdf.compare(0, 2, "D:") != 0) return {};
    const auto part = [&](size_t at, size_t n) { return pdf.substr(at, n); };
    return part(2, 4) + "-" + part(6, 2) + "-" + part(8, 2) + "T" + part(10, 2) + ":" + part(12, 2) + ":" + part(14, 2) + "Z";
}

void put32(std::string& out, uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8) out += char(v >> shift & 0xFF);
}

void put16(std::string& out, uint32_t v) {
    out += char(v >> 8 & 0xFF);
    out += char(v & 0xFF);
}

std::string xyz(uint32_t x, uint32_t y, uint32_t z) {
    std::string out = "XYZ ";
    for (const uint32_t v : {0u, x, y, z}) put32(out, v);
    return out;
}

// PDF/A-2 has every schema it does not know described: that of PDF/UA's claim.
constexpr std::string_view kAccessSchema =
    "<rdf:Description rdf:about=\"\" xmlns:pdfuaid=\"http://www.aiim.org/pdfua/ns/id/\">\n"
    "<pdfuaid:part>1</pdfuaid:part>\n"
    "</rdf:Description>\n"
    "<rdf:Description rdf:about=\"\" xmlns:pdfaExtension=\"http://www.aiim.org/pdfa/ns/extension/\""
    " xmlns:pdfaSchema=\"http://www.aiim.org/pdfa/ns/schema#\" xmlns:pdfaProperty=\"http://www.aiim.org/pdfa/ns/property#\">\n"
    "<pdfaExtension:schemas><rdf:Bag><rdf:li rdf:parseType=\"Resource\">\n"
    "<pdfaSchema:schema>PDF/UA identification schema</pdfaSchema:schema>\n"
    "<pdfaSchema:namespaceURI>http://www.aiim.org/pdfua/ns/id/</pdfaSchema:namespaceURI>\n"
    "<pdfaSchema:prefix>pdfuaid</pdfaSchema:prefix>\n"
    "<pdfaSchema:property><rdf:Seq><rdf:li rdf:parseType=\"Resource\">\n"
    "<pdfaProperty:name>part</pdfaProperty:name>\n"
    "<pdfaProperty:valueType>Integer</pdfaProperty:valueType>\n"
    "<pdfaProperty:category>internal</pdfaProperty:category>\n"
    "<pdfaProperty:description>The part of ISO 14289 the file follows</pdfaProperty:description>\n"
    "</rdf:li></rdf:Seq></pdfaSchema:property>\n"
    "</rdf:li></rdf:Bag></pdfaExtension:schemas>\n"
    "</rdf:Description>\n";

} // namespace

int addMetadata(Doc& doc, const PrintOptions& o, const std::string& title, char conformance, bool accessible) {
    std::string x =
        "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
        "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
        "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\""
        " xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" xmlns:pdf=\"http://ns.adobe.com/pdf/1.3/\""
        " xmlns:pdfaid=\"http://www.aiim.org/pdfa/ns/id/\">\n"
        "<dc:format>application/pdf</dc:format>\n";
    const auto said = [&](const char* name, const std::string& value) {
        if (!value.empty()) x += std::string("<") + name + ">" + xml(value) + "</" + name + ">\n";
    };
    const auto inDefault = [&](const char* name, const std::string& value) {
        if (!value.empty())
            x += std::string("<") + name + "><rdf:Alt><rdf:li xml:lang=\"x-default\">" + xml(value) + "</rdf:li></rdf:Alt></" +
                 name + ">\n";
    };
    inDefault("dc:title", title);
    if (!o.author.empty()) x += "<dc:creator><rdf:Seq><rdf:li>" + xml(o.author) + "</rdf:li></rdf:Seq></dc:creator>\n";
    inDefault("dc:description", o.subject);
    said("pdf:Keywords", o.keywords);
    said("pdf:Producer", "bro");
    said("xmp:CreatorTool", o.creator);
    said("xmp:CreateDate", isoDate(o.created));
    if (conformance != 0) {
        said("pdfaid:part", "2");
        said("pdfaid:conformance", std::string(1, conformance));
    }
    x += "</rdf:Description>\n";
    if (accessible) x += kAccessSchema;
    x += "</rdf:RDF>\n</x:xmpmeta>\n<?xpacket end=\"w\"?>";
    // Not deflated, so that what does not read PDF can find it.
    return doc.addStream("/Type /Metadata /Subtype /XML", x, false);
}

std::string outputIntent(Doc& doc) {
    const int profile = doc.addStream("/N 3 /Alternate /DeviceRGB", srgbProfile());
    return "<< /Type /OutputIntent /S /GTS_PDFA1 /OutputConditionIdentifier (sRGB IEC61966-2.1) /Info (sRGB IEC61966-2.1)"
           " /RegistryName (http://www.color.org) /DestOutputProfile " + Doc::ref(profile) + " >>";
}

std::string srgbProfile() {
    static constexpr std::string_view kName = "sRGB IEC61966-2.1";

    std::string description = "desc";
    put32(description, 0);
    put32(description, uint32_t(kName.size() + 1));
    description += kName;
    description.append(1 + 4 + 4 + 2 + 1 + 67, '\0');   // its end, and no names in other scripts

    std::string copyright = "text";
    put32(copyright, 0);
    copyright += "No copyright, use freely";
    copyright += '\0';

    std::string curve = "curv";
    put32(curve, 0);
    put32(curve, 1024);
    for (int i = 0; i < 1024; ++i) {
        const double v = i / 1023.0;
        const double linear = v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
        put16(curve, uint32_t(std::lround(linear * 65535)));
    }

    // The primaries and white, adapted to D50, in 16.16.
    const std::vector<std::pair<const char*, std::string>> tags = {
        {"desc", description},
        {"cprt", copyright},
        {"wtpt", xyz(0xF6D6, 0x10000, 0xD32D)},
        {"rXYZ", xyz(0x6FA2, 0x38F5, 0x0390)},
        {"gXYZ", xyz(0x6299, 0xB785, 0x18DA)},
        {"bXYZ", xyz(0x24A0, 0x0F84, 0xB6CF)},
        {"rTRC", curve},
        {"gTRC", curve},
        {"bTRC", curve},
    };
    const size_t begin = 128 + 4 + tags.size() * 12;
    std::string table, data;
    put32(table, uint32_t(tags.size()));
    size_t shared = 0;   // where the one curve is
    for (const auto& [name, body] : tags) {
        size_t at = begin + data.size();
        const bool isCurve = std::string_view(name).substr(1) == "TRC";
        if (isCurve && shared != 0) {
            at = shared;
        } else {
            if (isCurve) shared = at;
            data += body;
            while (data.size() % 4 != 0) data += '\0';
        }
        table += name;
        put32(table, uint32_t(at));
        put32(table, uint32_t(body.size()));
    }

    std::string out;
    put32(out, uint32_t(begin + data.size()));
    put32(out, 0);
    put32(out, 0x02100000);
    out += "mntrRGB XYZ ";
    for (const uint32_t v : {2000u, 1u, 1u, 0u, 0u, 0u}) put16(out, v);
    out += "acsp";
    out.append(4 + 4 + 4 + 4 + 8 + 4, '\0');   // platform to rendering intent
    for (const uint32_t v : {0xF6D6u, 0x10000u, 0xD32Du}) put32(out, v);
    out.append(4 + 44, '\0');
    return out + table + data;
}

} // namespace bro::pdf::write
