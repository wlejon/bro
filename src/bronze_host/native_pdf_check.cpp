// `bro.pdf.validate` (docs/pdf-api.js), over pdf/check/check.h.

#include "bronze_host/host_access.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_values.h"
#include "pdf/check/check.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

namespace chk = pdf::check;

constexpr uintmax_t kLargestFile = uintmax_t{2} << 30;

struct Named {
    const char* name;
    uint8_t standard;
};
constexpr Named kStandards[] = {
    {"PDF/A-2b", chk::kA2b}, {"PDF/A-2u", chk::kA2u}, {"PDF/A-2a", chk::kA2a}, {"PDF/UA-1", chk::kUa1}};

std::shared_ptr<const pdf::read::Bytes> fileOf(Value source) {
    auto out = std::make_shared<pdf::read::Bytes>();
    if (ev::isString(source)) {
        const std::string name = ev::toUtf8(source), path = readableAssetPath(name);
        const std::filesystem::path p(std::u8string(path.begin(), path.end()));
        std::error_code ec;
        const uintmax_t size = std::filesystem::file_size(p, ec);
        if (ec) ev::throwError("bro.pdf.validate: '" + name + "' cannot be read");
        if (size > kLargestFile) ev::throwRangeError("bro.pdf.validate: '" + name + "' is larger than 2 GB");
        out->resize(static_cast<size_t>(size));
        std::ifstream in(p, std::ios::binary);
        if (!in || (size && !in.read(reinterpret_cast<char*>(out->data()), static_cast<std::streamsize>(size))))
            ev::throwError("bro.pdf.validate: '" + name + "' cannot be read");
        return out;
    }
    const uint8_t* data = nullptr;
    size_t size = 0, each = 0;
    if (!bufferBytes(source, &data, &size, &each)) ev::throwTypeError("bro.pdf.validate: a path, a typed array or an ArrayBuffer is needed");
    out->assign(data, data + size);
    return out;
}

uint8_t standardOf(Value v) {
    const std::string name = ev::isString(v) ? ev::toUtf8(v) : std::string();
    for (const Named& s : kStandards)
        if (name == s.name) return s.standard;
    ev::throwTypeError("bro.pdf.validate: a standard is 'PDF/A-2b', 'PDF/A-2u', 'PDF/A-2a' or 'PDF/UA-1'");
}

Value namesOf(uint8_t standards) {
    ArrayBuilder out;
    for (const Named& s : kStandards)
        if (standards & s.standard) out.push(s.name);
    return out.get();
}

// A rule as each standard asked for has it: one of PDF/A-2, and one of PDF/UA-1.
template <typename Give>
void clausesOf(const chk::Rule& rule, uint8_t asked, Give&& give) {
    if (rule.standards & asked & chk::kLevelB) give("PDF/A-2", rule.archive);
    if (rule.standards & asked & chk::kUa1) give("PDF/UA-1", rule.access);
}

Value validateFn(Value, std::span<const Value> args) {
    uint8_t asked = 0;
    std::string password;
    if (const Value given = argAt(args, 1); ev::isObject(given)) {
        const ev::Persistent options(given);
        if (const Value p = ev::getProperty(options.get(), "password"); ev::isString(p)) password = ev::toUtf8(p);
        const ev::Persistent as(ev::getProperty(options.get(), "as"));
        if (hostIsArray(as.get())) {
            const double n = ev::toDouble(ev::getProperty(as.get(), "length"));
            for (uint32_t i = 0; i < n && i < 16; ++i) asked = static_cast<uint8_t>(asked | standardOf(ev::getElement(as.get(), i)));
        } else if (!ev::isUndefined(as.get())) {
            asked = standardOf(as.get());
        }
    }
    const std::shared_ptr<const pdf::read::Bytes> file = fileOf(argAt(args, 0));
    std::string why;
    bool locked = false;
    const std::unique_ptr<pdf::read::Document> doc = pdf::read::Document::open(file, password, why, locked);
    if (!doc) ev::throwError("bro.pdf.validate: " + why);
    const chk::Report report = chk::check(*doc, asked);

    ObjectBuilder out;
    out.set("valid", report.complete && report.findings.empty());
    out.set("complete", report.complete);
    out.set("standards", namesOf(report.asked));
    out.set("claims", namesOf(report.claimed));
    ArrayBuilder problems;
    for (const chk::Finding& f : report.findings)
        clausesOf(*f.rule, report.asked, [&](const char* standard, const char* clause) {
            ObjectBuilder p;
            p.set("standard", standard);
            p.set("clause", clause);
            p.set("rule", f.rule->text);
            p.set("detail", f.detail);
            if (f.page < 0) p.setNull("page");
            else p.set("page", f.page + 1);
            if (f.object <= 0) p.setNull("object");
            else p.set("object", f.object);
            p.set("count", f.count);
            problems.push(p.get());
        });
    out.set("problems", problems.get());
    ArrayBuilder checked;
    for (const chk::Rule& rule : chk::rules())
        clausesOf(rule, report.asked, [&](const char* standard, const char* clause) {
            ObjectBuilder r;
            r.set("standard", standard);
            r.set("clause", clause);
            r.set("rule", rule.text);
            checked.push(r.get());
        });
    out.set("checked", checked.get());
    return out.get();
}

} // namespace

void installPdfCheckApi(Value broRoot) {
    const ev::Persistent bro(broRoot);
    const Value there = ev::getProperty(bro.get(), "pdf");
    const bool made = !ev::isObject(there);
    ObjectBuilder pdf(made ? ev::createObject() : there);
    pdf.def("validate", 2, validateFn);
    if (made) ev::setProperty(bro.get(), "pdf", pdf.get());
}

} // namespace bro::bronze_host
