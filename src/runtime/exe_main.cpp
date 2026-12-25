// main() of bro, bro-headless and bro-server: one line into the engine
// library (bro_entry.h). BRO_EXE_ENTRY names which entry point this build of
// the file calls.

#include "runtime/bro_entry.h"

#if defined(__SANITIZE_ADDRESS__)
#define BRO_ASAN_EXE 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define BRO_ASAN_EXE 1
#endif
#endif
#ifdef BRO_ASAN_EXE
// What ASan does unless ASAN_OPTIONS says otherwise. Its fake stack for
// use-after-return puts locals off the real one, which the walk over compiled
// JavaScript's frames goes by: functions went missing from Error().stack and
// from profiles. The quarantine of freed blocks is kept below what the memory
// tests let a page grow by.
extern "C" const char* __asan_default_options() { return "detect_stack_use_after_return=0:quarantine_size_mb=32"; }
#endif

int main(int argc, char** argv) { return BRO_EXE_ENTRY(argc, argv); }
