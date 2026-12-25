#pragma once

// The Chrome DevTools Protocol for a running app (docs/devtools-protocol.md):
// what `--remote-debugging-port=N` serves on 127.0.0.1, so that Puppeteer,
// Playwright and DevTools' own front end can drive bro. This is what the rest
// of bro sees of it: the switch, and the places that tell it what the page did.
//
// Off, all of it is a test of one flag. On:
//
//   cdp_server    the sockets, on a thread of their own
//   cdp_host      connections, sessions, targets, the method table; runs on
//                 the page thread between frames (engine::ControlServer::pump)
//   cdp_page...   the domains answered from the engine
//   cdp_agent     a script in each document's realm (agent_*_js.cpp) that
//                 answers the domains about values and nodes: Runtime, DOM,
//                 CSS, Accessibility, the page's fetches

#include "embed/embed.h"

#include <cstdint>
#include <string>

namespace bro::engine { class Engine; }

namespace bro::bronze_host { struct Compartment; }

namespace bro::cdp {

/// The page loaded a file or URL of its own (a script, a picture...).
struct Load {
    std::string url;
    std::string source;  // the path or URL it was read from
    std::string type;    // CDP's Network.ResourceType
    double startMs = 0, endMs = 0;  // util::currentTimeMs
    double bytes = 0;    // 0: it failed
};

/// Debugging is asked for this run. Before the Engine is made: the realms it
/// installs from then on carry the agent.
void request();
bool requested();

/// The same over the pipe this process was started with (cdp_pipe.h); false when
/// there is none. As the run starts, before it opens a file.
bool requestPipe();

/// Serves on 127.0.0.1:`port` (0: any free port), and says where on stderr as
/// Chrome does; negative: over the pipe alone. False, with the reason logged,
/// when it cannot.
bool start(engine::Engine& engine, int port);

/// Runs a headless page in real time until the run is interrupted or a client
/// closes the browser.
void runUntilClosed(engine::Engine& engine);

/// `--remote-debugging-port`'s value; false when it is not a port.
bool parsePort(const std::string& text, int& port);

// ---- what the page did (page thread) ----------------------------------------

/// `c`'s globals are installed (dom_globals.cpp), its realm entered.
void realmReady(engine::Engine& engine, bronze_host::Compartment& c);
/// The app's page is about to be read again: a reload or a navigation.
void pageStarting(engine::Engine& engine);
/// document.open() emptied the document of compartment `id`: it loads anew.
void documentOpened(uint64_t id);
/// Nothing caught `thrown`; `rejection`: it is what a promise was rejected with.
void exceptionThrown(bronze::Value thrown, bool rejection);
void pageLoaded(const Load& load);

}  // namespace bro::cdp
