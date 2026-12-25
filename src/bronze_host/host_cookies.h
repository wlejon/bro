#pragma once

// The app's cookies: document.cookie, and cookieStore (js/cookie_store.js).
// They are kept for the page's own origin (bro://app/, or an appview's), in
// .cookies.json beside its localStorage. No request carries them: nothing is
// fetched from that origin over a network.

#include "bronze_host/host_realm_link.h"

#include <string>
#include <vector>

namespace bro::bronze_host {

// document.cookie of the running document, at `url`.
std::string documentCookies(const std::string& url);
// One cookie as document.cookie takes it: "name=value; path=/; max-age=60".
// What a cookie may not be is dropped without a word, as the web does.
void setDocumentCookie(const std::string& url, const std::string& text);

// The cookies of `origin` (WebOrigin::key()), whatever their path: for a tool
// that looks at them (src/cdp). Making one that is past its time takes it out.
struct CookieRecord {
    std::string name, value, path = "/";
    double expires = -1;  // ms since 1970; negative: with the run
    bool secure = false;
    std::string sameSite = "lax";
};
std::vector<CookieRecord> originCookies(const std::string& origin);
void putOriginCookie(const std::string& origin, const CookieRecord& cookie);
// Drops what is held of them: the origin's folder is going.
void forgetCookieJar(const std::string& origin);

// Enters js/cookie_store.js in the current realm, a document's.
void installCookieStoreModule();

// The realm hears of no more changes.
void forgetRealmCookies(const RealmLink& link);

}  // namespace bro::bronze_host
