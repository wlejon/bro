#pragma once

// Crash diagnostics for a long headless run.
//
// The failure this exists for: a research script rendering for an hour exits
// 139 with NO output at all. Every diagnostic the run produced — the progress
// log, the last render's numbers, the line it was on — is sitting in a stdio
// buffer that a SIGSEGV never gets to flush, so the one run in four that
// crashes tells you nothing about why, and the only way to learn anything is
// to run it again and hope.
//
// install() fixes both halves of that:
//
//   * stdout and stderr go UNBUFFERED, so a line that was printed has been
//     written by the time the next statement runs — including the C-library
//     printf/fprintf a native module does, which is the output that was being
//     lost. Redirecting to a file is exactly the case where the CRT switches
//     to full buffering, and it is also exactly the case a long run uses.
//   * a crash prints the faulting address, the exception code, the script the
//     host last said it was running, and a symbolised stack before the process
//     goes, through three routes so that none of them has to be the one that
//     works: an unhandled-exception filter, a vectored handler (which runs
//     first-chance, so it reports even a fault some __except swallows), and
//     signal handlers for the abort()/SIGSEGV paths the CRT owns.
//
// The trace is symbolised through DbgHelp against the PDBs next to the
// executable, which is why the Release configuration ships them. Elsewhere
// (macOS, Linux) it is sigaction handlers for SIGSEGV/SIGBUS/SIGILL/SIGFPE/
// SIGABRT on an alternate stack (so a stack overflow still reports), the
// interrupted pc/lr/fault address from the ucontext, and execinfo's
// backtrace() named through the dynamic symbol table.

#include <cstdint>
#include <string>

namespace bro::util {

// What happens after the report. Exit: the process ends at once, with no
// system box (a headless run must never wait for a click). System: the crash
// goes on to the system's own handling afterwards (Windows Error Reporting,
// its LocalDumps), as a windowed app's would without the handler.
enum class CrashMode { Exit, System };

// Unbuffer the standard streams and install the crash handlers. Idempotent;
// call it as the first thing in main(). `program` (a literal) names the
// report: "=== <program> crash (...) ===".
void installCrashHandler(const char* program, CrashMode mode = CrashMode::Exit);

// Where a crash writes a minidump (Windows: every thread's stack, the
// modules), "" for none. Set once the log is known; the report names it.
void setCrashDumpPath(const std::string& path);

// Breadcrumb for the crash report: what the host is running right now. Kept in
// a fixed buffer written with no allocation, so the handler can read it from a
// faulted thread. Empty clears it.
void setCrashContext(const std::string& what);

// Dump a symbolised backtrace of the CALLING thread to stderr, prefixed with
// `reason`. The crash handlers use it; it is exported because a hang or a
// "this should be impossible" branch wants the same output.
void dumpBacktrace(const char* reason);

// The same for another thread, by its OS id (util::pageThreadNativeId): it is
// suspended while its return addresses are read, then named. Windows x64 and
// arm64 macOS; elsewhere it says it cannot.
void dumpThreadBacktrace(uint64_t threadId, const char* reason);

// How dumpThreadBacktrace reads a suspended thread's stack on Windows x64:
// from its CONTEXT, innermost first, at most `cap` addresses. It must take no
// lock the thread may hold, the loader's and the JIT's tables' included; the
// compiler has that walk (bronze::embed::walkSuspendedStack). Set at start.
using SuspendedStackWalker = uint32_t (*)(const void* context, uint64_t* pcs, uint32_t cap);
void setSuspendedStackWalker(SuspendedStackWalker walker);

// A minidump of the running process (every thread's stack, the modules) at
// the crash dump path (setCrashDumpPath), for a hang. At most one dump a run,
// crash or hang. False when none was written (no path, not Windows).
bool writeProcessDump();

} // namespace bro::util
