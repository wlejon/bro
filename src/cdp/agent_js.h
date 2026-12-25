#pragma once

// The script of a realm's agent, in parts: one function's body, split where a
// compiler limits how long a literal may be. Each part sees the ones before it.

#include <string>

namespace bro::cdp {

extern const char* const kAgentValues;    // agent_runtime_js.cpp
extern const char* const kAgentRuntime;
extern const char* const kAgentNodes;     // agent_dom_js.cpp
extern const char* const kAgentDom;
extern const char* const kAgentCssText;   // agent_css_sheets_js.cpp
extern const char* const kAgentCssRules;
extern const char* const kAgentCss;       // agent_css_js.cpp
extern const char* const kAgentCssEdit;
extern const char* const kAgentAccessibility;
extern const char* const kAgentNetwork;   // agent_network_js.cpp
extern const char* const kAgentRequests;
extern const char* const kAgentGeolocation;  // agent_geolocation_js.cpp
extern const char* const kAgentStorage;   // agent_storage_js.cpp

/// All of it: an expression, a function from `native` (cdp_agent.cpp) to the
/// agent.
const std::string& agentSource();

}  // namespace bro::cdp
