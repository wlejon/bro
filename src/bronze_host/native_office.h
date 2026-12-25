#pragma once

// bro.zip (native_zip.cpp), and what the script modules bro.sheet, bro.doc and
// bro.slides (js/office_*.js) are built on: `__bro_office` (native_office.cpp)
// with its XML and HTML readers and the sheet store (native_sheet_book.cpp).

#include "bronze_host/host_builder.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bro::bronze_host {

void installZipApi(Value broRoot);

/// `__bro_office`, registered before the script modules run.
void installOfficeHooks();
/// `createBook` and the class behind it, onto `__bro_office`.
void installSheetBook(ObjectBuilder& office);
/// The installs of the deferred groups (host_js_modules.cpp).
void installSheetModule();
void installDocModule();
void installSlidesModule();
void installCalendarModule();

// ---- shared by the three files -------------------------------------------------

/// A typed array's, an ArrayBuffer's or a string's bytes, copied out. False for
/// anything else.
bool officeBytes(Value v, std::vector<uint8_t>& out);
Value officeUint8(const uint8_t* data, size_t n);
inline Value officeUint8(const std::vector<uint8_t>& b) { return officeUint8(b.data(), b.size()); }
inline Value officeUint8(const std::string& s) {
    return officeUint8(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}
/// A path the app named, resolved, after the access gate allowed it.
std::string officeReadPath(Value v, const char* what);
std::string officeWritePath(Value v, const char* what);
/// A Date's or a number's milliseconds; false for anything else, NaN included.
bool officeDateMs(Value v, double& ms);
Value officeDate(double ms);
/// Object.keys(v).
std::vector<std::string> officeKeys(Value v);

}  // namespace bro::bronze_host
