#include "pdf/check/check.h"

#include "pdf/check/checker.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <initializer_list>

namespace bro::pdf::check {

namespace {

constexpr double kSeconds = 120;
constexpr uint64_t kBytes = uint64_t{4} << 30;

bool isUtf8(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        const auto c = static_cast<uint8_t>(s[i]);
        const size_t more = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : 9;
        if (more == 9 || i + more >= s.size()) return false;
        for (size_t k = 1; k <= more; ++k)
            if ((static_cast<uint8_t>(s[i + k]) & 0xC0) != 0x80) return false;
        i += more + 1;
    }
    return true;
}

bool oneOf(const std::string& s, std::initializer_list<std::string_view> all) {
    return std::find(all.begin(), all.end(), std::string_view(s)) != all.end();
}

uint32_t u32(const read::Bytes& b, size_t at) {
    return at + 4 <= b.size() ? uint32_t(b[at]) << 24 | uint32_t(b[at + 1]) << 16 | uint32_t(b[at + 2]) << 8 | b[at + 3] : 0;
}

} // namespace

Report check(read::Document& doc, uint8_t standards) { return Checker(doc, standards).run(); }

void Checker::fail(R rule, const std::string& detail, int object, int page) {
    if (!asks(rule)) return;
    const auto [it, fresh] = found_.try_emplace(rule, report_.findings.size());
    if (!fresh) {
        ++report_.findings[it->second].count;
        return;
    }
    report_.findings.push_back({&rules()[static_cast<size_t>(rule)], detail, page, object, 1});
}

Report Checker::run() {
    doc_.budget.begin(kSeconds, kBytes);
    metadata();
    if (report_.asked == 0) report_.asked = report_.claimed ? report_.claimed : uint8_t{kA2b};

    const size_t pages = doc_.pages().size();
    outputIntents();
    structure();
    for (size_t i = 0; i < pages && !doc_.budget.spent(); ++i) {
        contents(static_cast<int>(i));
        annotations(static_cast<int>(i));
    }
    fonts();
    fields();
    for (const auto& [num, times] : drawn_) {
        if (times < 2) continue;
        const auto first = marks_.lower_bound({num, -1});
        if (first != marks_.end() && first->first == num) fail(R::FormOnce, {}, num);
    }
    catalog();
    layers();
    objects();
    file();   // last: a file is only known to be broken once it has been read

    report_.complete = !doc_.budget.spent();
    std::sort(report_.findings.begin(), report_.findings.end(), [](const Finding& a, const Finding& b) { return a.rule < b.rule; });
    return std::move(report_);
}

// ---- What it says of itself ------------------------------------------------

void Checker::metadata() {
    const Object m = at(doc_.catalog(), "Metadata");
    if (!m.isStream()) {
        xmpWrong_ = "there is none";
        return;
    }
    const read::Bytes b = doc_.bytes(m);
    xmpRead_ = readXmp({reinterpret_cast<const char*>(b.data()), b.size()}, xmp_, xmpWrong_);
    if (!xmpRead_) return;
    if (xmp_.of(kArchiveId, "part") == "2") {
        const std::string& level = xmp_.of(kArchiveId, "conformance");
        if (level == "A") report_.claimed |= kA2a;
        else if (level == "U") report_.claimed |= kA2u;
        else if (level == "B") report_.claimed |= kA2b;
    }
    if (xmp_.of(kAccessId, "part") == "1") report_.claimed |= kUa1;
}

// ---- The file --------------------------------------------------------------

void Checker::file() {
    const std::span<const uint8_t> f = doc_.file();
    const auto letter = [&](size_t i) { return i < f.size() ? static_cast<int>(f[i]) : -1; };
    size_t i = 0;
    bool good = f.size() > 16 && !std::memcmp(f.data(), "%PDF-1.", 7) && letter(7) >= '0' && letter(7) <= '7';
    for (i = 8; good && (letter(i) == '\r' || letter(i) == '\n'); ++i) {}
    if (good) good = i > 8 && letter(i) == '%' && letter(i + 1) > 127 && letter(i + 2) > 127 && letter(i + 3) > 127 && letter(i + 4) > 127;
    if (!good) fail(R::Header);

    static constexpr std::string_view kEnd = "%%EOF";
    const std::string_view all(reinterpret_cast<const char*>(f.data()), f.size());
    const size_t end = all.rfind(kEnd);
    const std::string_view after = end == std::string_view::npos ? std::string_view() : all.substr(end + kEnd.size());
    if (end == std::string_view::npos) fail(R::AfterEnd, "there is no %%EOF");
    else if (!after.empty() && after != "\n" && after != "\r" && after != "\r\n") fail(R::AfterEnd, std::to_string(after.size()) + " bytes follow");

    if (doc_.repaired()) fail(R::Xref);
    if (doc_.list(doc_.trailer()["ID"]).size() < 2) fail(R::FileId);
    if (doc_.trailer().has("Encrypt")) {
        fail(R::Encrypted);
        // Bit 10: taking text out for the sake of accessibility.
        const Object seal = doc_.at(doc_.trailer(), "Encrypt");
        if (!(at(seal, "P").integer() & 512)) fail(R::Security);
    }
}

void Checker::stream(const Object& o, int num) {
    const read::StreamBody& b = *o.stream();
    for (const char* key : {"F", "FFilter", "FDecodeParms"})
        if (b.dict.has(key)) fail(R::StreamFile, key, num);
    std::vector<Object> filters = doc_.list(b.dict["Filter"]);
    if (const Object one = at(o, "Filter"); one.isName()) filters = {one};
    for (const Object& f : filters)
        if (!oneOf(f.text(), {"ASCIIHexDecode", "ASCII85Decode", "FlateDecode", "RunLengthDecode", "CCITTFaxDecode", "JBIG2Decode", "DCTDecode",
                              "JPXDecode"}))
            fail(R::StreamFilter, f.text(), num);

    // As it lies in the file.
    const std::span<const uint8_t> f = doc_.file();
    if (b.own || b.data < f.data() || b.data > f.data() + f.size()) return;
    const size_t from = static_cast<size_t>(b.data - f.data()), to = from + b.size;
    if (at(o, "Length").number(-1) != static_cast<double>(b.size)) fail(R::StreamLength, {}, num);
    if (from < 7 || f[from - 1] != '\n' || f[from - (f[from - 2] == '\r' ? 3 : 2)] != 'm') fail(R::StreamLines, "stream", num);
    size_t p = to;
    if (p < f.size() && f[p] == '\r') ++p;
    if (p < f.size() && f[p] == '\n') ++p;
    if (p == to || f.size() - p < 9 || std::memcmp(f.data() + p, "endstream", 9) != 0) fail(R::StreamLines, "endstream", num);
}

// Every object that can be reached from the trailer.
void Checker::objects() {
    struct Next {
        Object o;
        int num;
        std::string via;
        int depth;
    };
    std::vector<Next> next;
    std::set<int> seen;
    for (const auto& [key, value] : doc_.trailer().entries())
        if (key != "Encrypt" && key != "Prev") next.push_back({value, 0, key, 0});
    while (!next.empty() && !doc_.budget.spent()) {
        Next n = std::move(next.back());
        next.pop_back();
        if (n.o.isRef()) {
            const int num = n.o.ref().num;
            if (!seen.insert(num).second) continue;
            if (num > 8388607) fail(R::Limits, "an object's number", num);
            n = {doc_.load(n.o.ref()), num, std::move(n.via), 0};
        }
        if (n.depth > 60) continue;
        object(n.o, n.num, n.via);
        for (const Object& item : n.o.items()) next.push_back({item, n.num, n.via, n.depth + 1});
        // What an additional action is for says what follows is an action.
        for (const auto& [key, value] : n.o.dict().entries()) next.push_back({value, n.num, n.via == "AA" ? "A" : key, n.depth + 1});
    }
}

void Checker::object(const Object& o, int num, std::string_view via) {
    if (o.isString() && o.text().size() > 32767) fail(R::Limits, "a string of more than 32767 bytes", num);
    if (o.isInt() && std::fabs(o.number()) > 2147483648.0) fail(R::Limits, "a whole number too large", num);
    if (o.isName() && o.text().size() > 127) fail(R::Limits, "a name of more than 127 bytes", num);
    if (o.isName() && (via == "BaseFont" || via == "FontName" || via == "RoleMap" || via == "S") && !isUtf8(o.text())) fail(R::NameText, o.text(), num);
    for (const auto& [key, value] : o.dict().entries()) {
        if (key.size() > 127) fail(R::Limits, "a name of more than 127 bytes", num);
        if ((via == "RoleMap" || via == "Colorants") && !isUtf8(key)) fail(R::NameText, key, num);
    }
    if (o.isStream()) stream(o, num);
    if (o.isDict() && (via == "A" || via == "OpenAction" || via == "Next") && at(o, "S").isName()) action(o, num);
    if (o.isDict() && (at(o, "Type").isName("Filespec") || via == "FS")) {
        if (o.dict().has("EF") && !(at(o, "F").isString() && at(o, "UF").isString())) fail(R::FileNames, {}, num);
    }
}

void Checker::action(const Object& a, int num) {
    const std::string kind = at(a, "S").text();
    if (oneOf(kind, {"GoTo", "GoToR", "GoToE", "Thread", "URI", "SubmitForm"})) return;
    if (kind == "Named") {
        const std::string name = at(a, "N").text();
        if (!oneOf(name, {"NextPage", "PrevPage", "FirstPage", "LastPage"})) fail(R::Action, "Named " + name, num);
        return;
    }
    // Structure attributes and page groups have an S as well, but are not reached as actions.
    fail(R::Action, kind, num);
}

// ---- The catalog -----------------------------------------------------------

void Checker::catalog() {
    const Object& c = doc_.catalog();
    if (!xmpRead_) {
        fail(R::Metadata, xmpWrong_);
    } else {
        for (const std::string& space : xmp_.spaces)
            if (!isKnownSchema(space) && !xmp_.described.count(space)) fail(R::MetadataSchema, space);
    }
    const uint32_t level = std::bit_floor(uint32_t(report_.claimed & kLevelB));
    const uint32_t asked = std::bit_floor(uint32_t(report_.asked & kLevelB));
    // A higher level than was asked for is one as well.
    if (asked && level < asked) fail(R::ArchiveClaim, level ? "it says a lower level" : "it says none of PDF/A-2");
    if (!(report_.claimed & kUa1)) fail(R::AccessClaim);
    if (xmp_.of(kDublinCore, "title").empty()) fail(R::Title);
    if (!at(at(c, "ViewerPreferences"), "DisplayDocTitle").boolean()) fail(R::ShowTitle);

    const Object marked = at(c, "MarkInfo");
    if (!at(marked, "Marked").boolean()) fail(R::Marked);
    if (at(marked, "Suspects").boolean()) fail(R::Suspects);

    const Object permissions = at(c, "Perms");
    for (const auto& [key, value] : permissions.dict().entries())
        if (key != "UR3" && key != "DocMDP") fail(R::Permissions, key);
    if (c.dict().has("AA")) fail(R::Trigger, "the document");
    if (c.dict().has("Requirements")) fail(R::Requirements);
    if (at(at(c, "Names"), "AlternatePresentations").isDict()) fail(R::Presentations, "AlternatePresentations");
    if (at(c, "NeedsRendering").boolean()) {
        fail(R::Xfa, "NeedsRendering");
        fail(R::DynamicForm);
    }

    const std::vector<read::Page>& pages = doc_.pages();
    for (size_t i = 0; i < pages.size(); ++i) {
        const read::Page& p = pages[i];
        const int page = static_cast<int>(i);
        if (p.dict.dict().has("AA")) fail(R::Trigger, "a page", p.ref.num, page);
        if (p.dict.dict().has("PresSteps")) fail(R::Presentations, "PresSteps", p.ref.num, page);
        for (const char* key : {"MediaBox", "CropBox", "TrimBox", "ArtBox", "BleedBox"}) {
            const std::vector<double> b = doc_.numbers(p.dict.dict()[key]);
            if (b.size() < 4) continue;
            const double w = std::fabs(b[2] - b[0]), h = std::fabs(b[3] - b[1]);
            if (w < 3 || h < 3 || w > 14400 || h > 14400) fail(R::Limits, std::string("the page's ") + key, p.ref.num, page);
        }
    }
}

bool Checker::goodProfile(const Object& s, int components, bool output, std::string& why) {
    const read::Bytes b = doc_.bytes(s);
    if (b.size() < 128 || std::memcmp(b.data() + 36, "acsp", 4) != 0 || u32(b, 0) > b.size()) {
        why = "it is not an ICC profile";
        return false;
    }
    const std::string kind(b.begin() + 12, b.begin() + 16), space(b.begin() + 16, b.begin() + 20);
    if (b[8] >= 5) why = "its version is " + std::to_string(b[8]);
    else if (output ? !oneOf(kind, {"prtr", "mntr"}) : !oneOf(kind, {"prtr", "mntr", "scnr", "spac"})) why = "it is of the class " + kind;
    else if (!oneOf(space, {"RGB ", "GRAY", "CMYK"}) && (output || space != "Lab ")) why = "its colours are " + space;
    else if (components != (space == "GRAY" ? 1 : space == "CMYK" ? 4 : 3)) why = "N is " + std::to_string(components) + ", and its colours are " + space;
    return why.empty();
}

void Checker::outputIntents() {
    int profile = 0;
    for (const Object& i : doc_.list(doc_.catalog().dict()["OutputIntents"])) {
        const Object& raw = i.dict()["DestOutputProfile"];
        const Object p = doc_.resolve(raw);
        if (!p.isStream()) continue;
        if (profile && raw.ref().num != profile) fail(R::OutputProfile, "there are several", raw.ref().num);
        profile = raw.ref().num;
        const int n = at(p, "N").integer();
        std::string why;
        if (!goodProfile(p, n, true, why)) fail(R::OutputProfile, why, profile);
        else if (at(i, "S").isName("GTS_PDFA1") && !intentComponents_) intentComponents_ = n;
    }
}

void Checker::layers() {
    const Object all = at(doc_.catalog(), "OCProperties");
    if (!all.isDict()) return;
    std::set<std::string> names;
    std::vector<Object> configs = doc_.list(all.dict()["Configs"]);
    configs.insert(configs.begin(), at(all, "D"));
    for (const Object& c : configs) {
        const std::string name = at(c, "Name").text();
        if (name.empty()) fail(R::LayerNames, "one has no Name");
        else if (!names.insert(name).second) fail(R::LayerNames, "two have the Name " + read::textString(name));
        if (c.dict().has("AS")) fail(R::LayerNames, "AS");
    }
}

} // namespace bro::pdf::check
