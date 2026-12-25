// Fuzz harness for what bro.office reads from outside: zip, tar and gzipped tar
// archives, the XML of the parts, worksheets with their formulas, and CSV.
// The first byte says which; the rest is the file.

#include "fuzz_driver.h"

#include "office/archive.h"
#include "office/formula.h"
#include "office/sheet_book.h"
#include "office/xml.h"

#include <string>
#include <string_view>
#include <vector>

using namespace bro::office;

namespace {

void archive(const uint8_t* data, size_t size) {
    ArchiveLimits limits;
    limits.maxEntries = 1000;
    limits.maxEntryBytes = 1 << 20;
    limits.maxTotalBytes = 4 << 20;
    std::string err;
    const auto a = openArchive(memorySource({data, data + size}), limits, err);
    if (!a) return;
    (void)a->comment();
    const size_t n = a->entries().size() < 64 ? a->entries().size() : 64;
    for (size_t i = 0; i < n; ++i) {
        const ArchiveEntry& e = a->entries()[i];
        (void)unsafeEntryName(e.name);
        (void)a->find(e.name);
        std::vector<uint8_t> out;
        if (a->readAll(i, out, err)) {
            XmlReader xml(std::string_view(reinterpret_cast<const char*>(out.data()), out.size()));
            for (auto event = xml.next(); event != XmlReader::Event::Eof && event != XmlReader::Event::Error;)
                event = xml.next();
        }
    }
}

void xml(std::string_view text) {
    const std::string doc = xmlText({text.begin(), text.end()});
    XmlReader in(doc);
    std::string all;
    for (auto e = in.next(); e != XmlReader::Event::Eof && e != XmlReader::Event::Error; e = in.next()) {
        if (e == XmlReader::Event::Text) in.appendText(all);
        for (const XmlAttr& a : in.attrs()) all += xmlDecode(a.raw, true);
        (void)in.attr("r");
    }
    std::string back;
    xmlEscape(back, all);
}

void sheet(std::string_view text) {
    Book book;
    for (const char* name : {"One", "Two"}) {
        book.sheets.push_back(std::make_unique<Sheet>());
        book.sheets.back()->name = name;
    }
    std::vector<uint32_t> ids;
    std::string rest, err;
    const size_t strings = text.find("<sst");
    if (strings != std::string_view::npos) {
        (void)readSharedStrings(book, text.substr(strings), ids, err);
        text = text.substr(0, strings);
    }
    (void)readSheet(book, 0, text, ids, rest, err);
    (void)calculate(book, 46000.5);
    SheetWriter writer(book);
    std::string out;
    writer.sheetData(0, out);
    (void)writer.sharedStrings();
}

void csv(std::string_view text) {
    Book book;
    book.sheets.push_back(std::make_unique<Sheet>());
    book.sheets.back()->name = "One";
    std::string err;
    (void)readCsv(book, 0, text, {}, err);
    Area used;
    if (book.sheets[0]->used(used)) (void)writeCsv(book, 0, used, {});
}

// A formula, and behind a line feed the format its value is shown in.
void formula(std::string_view text) {
    const size_t line = text.find('\n');
    std::string err;
    (void)parseFormula(text.substr(0, line), err);
    Book book;
    book.sheets.push_back(std::make_unique<Sheet>());
    book.sheets.back()->name = "One";
    for (uint32_t r = 1; r < 6; ++r) {
        book.setNumber(0, r, 0, r * 1.5);
        book.setText(0, r, 1, r % 2 ? "odd" : "even");
    }
    if (!book.setFormula(0, 0, 0, text.substr(0, line), nullptr).empty()) return;
    (void)calculate(book, 46000.5);
    if (line == std::string_view::npos) return;
    const std::string_view code = text.substr(line + 1);
    for (const double v : {0.0, -1234.5678, 46000.75, 1e300}) (void)formatNumber(v, code, false);
    (void)formatText("text", code);
    (void)formatDateKind(code);
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size < 2 || size > (1 << 18)) return 0;
    const std::string_view text(reinterpret_cast<const char*>(data) + 1, size - 1);
    switch (data[0] % 5) {
        case 0: archive(data + 1, size - 1); break;
        case 1: xml(text); break;
        case 2: sheet(text); break;
        case 3: csv(text); break;
        default: formula(text); break;
    }
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    using bro::fuzz::lit;
    const std::vector<std::string> seeds = {
        lit("\x00PK\x03\x04\x14\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x00\x01\x00\x00\x00\x01\x00\x00\x00"
            "ax"
            "PK\x01\x02\x14\x00\x14\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x00\x01\x00\x00\x00\x01\x00\x00\x00"
            "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
            "aPK\x05\x06\x00\x00\x00\x00\x01\x00\x01\x00\x2f\x00\x00\x00\x20\x00\x00\x00\x00\x00"),
        "\x01<?xml version=\"1.0\"?><w:p a='1 &amp; &#x41;'><!-- c --><![CDATA[x<y]]>t&lt;</w:p>",
        "\x02<worksheet><sheetData><row r=\"1\"><c r=\"A1\"><f>SUM(B1:B3)*2</f><v>4</v></c><c r=\"B1\" t=\"s\"><v>0</v></c>"
        "<c r=\"C1\" t=\"b\"><v>1</v></c></row></sheetData></worksheet><sst><si><t>one</t></si></sst>",
        "\x03" "a;b;c\r\n1;2.5;\"x\"\"y\"\n2026-12-24;TRUE;",
        "\x04SUMPRODUCT((A2:A6>2)*A2:A6)+VLOOKUP(3,A2:B6,2,FALSE)&TEXT(TODAY(),\"yyyy\")\n#,##0.00;[Red]-0.0%;\"none\"",
        "\x04LET(x,SEQUENCE(3,2),FILTER(x,x>1,\"\"))\n[h]:mm:ss.00",
    };
    return bro::fuzz::runStandalone("bro_fuzz_office", argc, argv, seeds, 3000, 4096);
}
#endif
