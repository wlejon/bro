#pragma once

// The Navigation API (js/navigation.js) and what host_location.cpp asks of it:
// every navigation of a document, whoever began it, is first a `navigate`
// event of its `navigation`, once the page has used that.

#include "bronze_host/host_builder.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bro::dom { class Document; class Element; }

namespace bro::bronze_host {

struct NavigationAsk {
    const char* type = "push";    // or replace, reload, traverse
    std::string url;
    bool sameDocument = false;    // a fragment, history.pushState, a traversal
    bool hashChange = false;
    bool userInitiated = false;
    int index = -1;               // of the entry a traversal goes to
    dom::Element* source = nullptr;
};

/// Go: as if there were no API. Stop: a listener cancelled it. Intercepted: the
/// document takes the URL with nothing loaded, and the page's handlers run once
/// navigationCommitted is told of it.
enum class NavigationAnswer { Go, Stop, Intercepted };
NavigationAnswer askNavigation(dom::Document* doc, const NavigationAsk& ask);

/// The document has moved to another entry of its session history, by a
/// navigation of this type, without a load.
void navigationCommitted(dom::Document* doc, const char* type);

/// Navigations as script asks for them (host_location.cpp).
void navigateFromScript(dom::Document* doc, const std::string& href, bool replace);
void reloadFromScript(dom::Document* doc);

/// navigation, and its classes.
inline constexpr const char* kNavigationGlobals[] = {
    "navigation", "Navigation", "NavigateEvent", "NavigationCurrentEntryChangeEvent", "NavigationDestination",
    "NavigationHistoryEntry", "NavigationTransition"};
void installNavigationModule();

}  // namespace bro::bronze_host
