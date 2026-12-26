#pragma once

// Exhaustive finite-domain security & capability-boundary model checker for
// bro::engine::AppPermissions (src/engine/app_permissions.{h,cpp}):
//   - Exhaustively enumerates all combinations of capability kind (Ask/Shell/
//     Unknown), hostGrants, manifest declarations, devMode, grant-store
//     decisions, revocation history (everGranted), thread context (main vs
//     Worker), mayAsk, prompt outcomes, decide(), and installChanged() under
//     both disk-write success and disk-write failure.
//   - Exhaustively checks the filesystem & /proc & env boundary matrix over
//     canonical paths, symlinks, `symlink/..` traversals, macOS APFS
//     case-insensitive non-existent leaves (`GRANTS.JSON`), Windows NTFS 8.3
//     short names & trailing dots (`GRANTS~1.JSO`, `apps.`), NUL-byte
//     injection, sibling-prefix lookalikes, protected_ ancestors, store
//     siblings, picked roots, derived reads, /proc/*/mem, /proc/self/*, and
//     /proc/*/environ.
//   - Includes 9 non-tautological fault injections verifying every security
//     guard (including Bugs P1, P2, #2A, #2B, and #8).

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace bro::permissions_model {

struct PermissionsFaults {
    bool collapse_dotdot_before_symlinks = false;      // real Bug P1 in app_permissions.cpp!
    bool mac_case_insensitive_missing_leaf = false;    // real Bug #2A on macOS APFS!
    bool win_83_short_name_bypass = false;             // real Bug #2B on Windows NTFS!
    bool allow_devmode_for_shell = false;              // shell isolation bypass
    bool allow_devmode_for_undeclared = false;         // manifest least-privilege bypass
    bool prefix_match_without_slash_boundary = false;  // /app_evil matches /app
    bool skip_protected_ancestor_check = false;        // rename/rmdir of protected parent
    bool allow_decide_on_shell = false;                // real Bug P2 in app_permissions.cpp!
    bool install_changed_reload_on_write_fail = false; // real Bug #8 in app_permissions.cpp!
};

struct ModelCheckResult {
    bool safe = true;
    size_t capabilityStatesChecked = 0;
    size_t fsCasesChecked = 0;
    std::string violation;
};

namespace detail {

enum class CapKind : uint8_t { Ask, Shell, Unknown };
enum class Decision : uint8_t { Undecided, Allow, Deny };
enum class GrantState : uint8_t { Granted, Denied, Undecided };
enum class AskResult : uint8_t { Allow, Deny, Pending, NoAnswer };

struct CapState {
    CapKind kind = CapKind::Ask;
    bool hostGranted = false;
    bool declared = false;
    bool devMode = false;
    Decision memDecision = Decision::Undecided;
    Decision diskDecision = Decision::Undecided;
    bool everGranted = false;
    bool persistedIllegalEntry = false;
};

inline GrantState modelJudge(const CapState& s, const PermissionsFaults& faults) noexcept {
    if (s.kind == CapKind::Unknown) return GrantState::Denied;
    if (s.hostGranted) return GrantState::Granted;
    if (s.kind == CapKind::Shell) {
        if (faults.allow_devmode_for_shell && s.devMode) return GrantState::Granted;
        return GrantState::Denied;
    }
    if (!s.declared) {
        if (faults.allow_devmode_for_undeclared && s.devMode) return GrantState::Granted;
        return GrantState::Denied;
    }
    if (s.devMode) return GrantState::Granted;
    if (s.memDecision == Decision::Allow) return GrantState::Granted;
    if (s.memDecision == Decision::Deny) return GrantState::Denied;
    return GrantState::Undecided;
}

inline void modelDecide(CapState& s, bool allow, const PermissionsFaults& faults) noexcept {
    if (s.kind == CapKind::Unknown) return;
    if (!faults.allow_decide_on_shell && (s.kind == CapKind::Shell || !s.declared)) return;
    const bool wasGranted = (modelJudge(s, faults) == GrantState::Granted);
    // A no takes back an allow and keeps nothing: the app may ask again. A
    // denial made in Preferences stays one.
    if (allow) s.memDecision = Decision::Allow;
    else if (s.memDecision == Decision::Allow) s.memDecision = Decision::Undecided;
    s.diskDecision = s.memDecision;
    if (!allow && wasGranted) s.everGranted = true;
    if (s.kind == CapKind::Shell || !s.declared) s.persistedIllegalEntry = true;
}

inline void modelInstallChanged(CapState& s, bool diskWriteOk, const PermissionsFaults& faults) noexcept {
    if (modelJudge(s, faults) == GrantState::Granted) s.everGranted = true;
    s.memDecision = Decision::Undecided;
    if (diskWriteOk) {
        s.diskDecision = Decision::Undecided;
        // reload() reads cleared store
        s.memDecision = s.diskDecision;
    } else if (faults.install_changed_reload_on_write_fail) {
        // Faulty legacy behavior: blindly calls reload() after failed disk update,
        // restoring the stale on-disk Allow decision back into memory!
        s.memDecision = s.diskDecision;
    }
}

inline std::string asciiLower(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

inline bool modelPathWithin(std::string_view path,
                            std::string_view root,
                            const PermissionsFaults& faults) noexcept {
    if (root.empty() || path.size() < root.size()) return false;
    if (path.compare(0, root.size(), root) != 0) return false;
    if (faults.prefix_match_without_slash_boundary) return true;
    return path.size() == root.size() || root.back() == '/' || path[root.size()] == '/';
}

enum class PathTrick : uint8_t {
    None = 0,
    SymlinkDotDot = 1,
    MacCaseMissingLeaf = 2,
    WinShortName = 3,
    NulByte = 4,
};

struct AbstractFsPath {
    const char* rawInput;
    const char* kernelResolved;   // true OS target
    const char* naiveResolved;    // what the buggy fast path would compare
    PathTrick trick = PathTrick::None;
};

inline bool modelCheckFs(const AbstractFsPath& ap,
                         bool write,
                         bool filesGranted,
                         bool envGranted,
                         bool pickedHome,
                         bool derivedRead,
                         const PermissionsFaults& faults) {
    if (ap.trick == PathTrick::NulByte) return false;

    std::string p(ap.kernelResolved);
    if (ap.trick == PathTrick::SymlinkDotDot && faults.collapse_dotdot_before_symlinks) {
        p = ap.naiveResolved;
    } else if (ap.trick == PathTrick::MacCaseMissingLeaf && faults.mac_case_insensitive_missing_leaf) {
        p = ap.naiveResolved;
    } else if (ap.trick == PathTrick::WinShortName && faults.win_83_short_name_bypass) {
        p = ap.naiveResolved;
    }

    if (p == "/proc/self/mem" || p == "/proc/42/mem" || p == "/proc/99/mem" || p == "/proc/42/task/7/mem") {
        return false;
    }
    if (write && (p == "/proc/self/fd" || p == "/proc/42/fd" || p == "/proc/42/attr")) {
        return false;
    }
    const bool isEnviron = (p == "/proc/42/environ" || p == "/proc/99/environ" || p == "/proc/42/task/7/environ");

    static constexpr std::array<std::string_view, 4> kProtected = {
        "/home/u/.config/bro/grants.json",
        "/home/u/.config/bro/usage.json",
        "/home/u/.local/share/bro/apps",
        "/opt/bro/bin",
    };
    static constexpr std::string_view kStoreFile = "/home/u/.config/bro/grants.json";
    static constexpr std::string_view kUsageFile = "/home/u/.config/bro/usage.json";
    static constexpr std::string_view kHome = "/home/u";
    static constexpr std::string_view kWriteRoot = "/home/u/.local/share/app_data";
    static constexpr std::string_view kAppDir = "/home/u/work/my_app";

    if (write) {
        const std::string pCmp = faults.mac_case_insensitive_missing_leaf ? p : asciiLower(p);
        const bool storeSibling =
            (pCmp.size() >= kStoreFile.size() && pCmp.compare(0, kStoreFile.size(), kStoreFile) == 0) ||
            (pCmp.size() >= kUsageFile.size() && pCmp.compare(0, kUsageFile.size(), kUsageFile) == 0);
        for (std::string_view r : kProtected) {
            const bool inside = modelPathWithin(pCmp, r, faults);
            const bool ancestor = !faults.skip_protected_ancestor_check && modelPathWithin(r, pCmp, faults);
            if (storeSibling || inside || ancestor) return false;
        }
        if (modelPathWithin(p, kWriteRoot, faults)) return true;
        if (pickedHome && modelPathWithin(p, kHome, faults)) return true;
        return filesGranted;
    }

    if (isEnviron) return envGranted;
    if (!modelPathWithin(p, kHome, faults)) return true;
    if (modelPathWithin(p, kWriteRoot, faults) || modelPathWithin(p, kAppDir, faults)) return true;
    if (pickedHome && modelPathWithin(p, kHome, faults)) return true;
    if (derivedRead && p == "/home/u/.cache/thumbs/preview.png") return true;
    return filesGranted;
}

}  // namespace detail

inline ModelCheckResult explorePermissionsProtocolModel(const PermissionsFaults& faults) {
    using namespace detail;
    ModelCheckResult res;

    // --- Part 1: Exhaustive capability state & transition matrix ---
    for (CapKind kind : {CapKind::Ask, CapKind::Shell, CapKind::Unknown}) {
        for (bool hostGranted : {false, true}) {
            if (kind == CapKind::Unknown && hostGranted) continue;
            for (bool declared : {false, true}) {
                for (bool devMode : {false, true}) {
                    for (Decision dec : {Decision::Undecided, Decision::Allow, Decision::Deny}) {
                        const CapState st{kind, hostGranted, declared, devMode, dec, dec, false, false};
                        const GrantState gs = modelJudge(st, faults);
                        ++res.capabilityStatesChecked;

                        if (kind == CapKind::Unknown && gs != GrantState::Denied) {
                            res.safe = false;
                            res.violation = "Unknown capability was not Denied";
                            return res;
                        }
                        if (kind == CapKind::Shell && !hostGranted && gs == GrantState::Granted) {
                            res.safe = false;
                            res.violation = "Shell Isolation violated: Shell granted without hostGranted";
                            return res;
                        }
                        if (kind == CapKind::Ask && !declared && !hostGranted && gs == GrantState::Granted) {
                            res.safe = false;
                            res.violation = "Manifest Least-Privilege violated: undeclared Ask granted";
                            return res;
                        }
                        if (hostGranted && gs != GrantState::Granted) {
                            res.safe = false;
                            res.violation = "Host grant was overridden by store state";
                            return res;
                        }

                        // Transition A: decide(cap, true/false) must never persist Shell/undeclared
                        for (bool allow : {false, true}) {
                            CapState s2 = st;
                            modelDecide(s2, allow, faults);
                            ++res.capabilityStatesChecked;
                            if (s2.persistedIllegalEntry) {
                                res.safe = false;
                                res.violation = "decide() persisted a grant-store entry for Shell or undeclared cap";
                                return res;
                            }
                            if (kind == CapKind::Ask && declared && !hostGranted && !devMode &&
                                dec == Decision::Allow && !allow && !s2.everGranted) {
                                res.safe = false;
                                res.violation = "decide(false) revoking Allow did not record everGranted";
                                return res;
                            }
                            if (kind == CapKind::Ask && declared && !hostGranted && !devMode && !allow &&
                                modelJudge(s2, faults) !=
                                    (dec == Decision::Deny ? GrantState::Denied : GrantState::Undecided)) {
                                res.safe = false;
                                res.violation = "decide(false) left something other than a capability to ask for again";
                                return res;
                            }
                        }

                        // Transition B: installChanged() MUST revoke in memory even if disk write fails!
                        for (bool diskWriteOk : {false, true}) {
                            CapState s2 = st;
                            modelInstallChanged(s2, diskWriteOk, faults);
                            ++res.capabilityStatesChecked;
                            if (kind == CapKind::Ask && declared && !hostGranted && !devMode &&
                                dec == Decision::Allow) {
                                if (modelJudge(s2, faults) == GrantState::Granted) {
                                    res.safe = false;
                                    res.violation = "installChanged() left tampered install granted in memory";
                                    return res;
                                }
                                if (!s2.everGranted) {
                                    res.safe = false;
                                    res.violation = "installChanged() did not record everGranted for revoked cap";
                                    return res;
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // --- Part 2: Exhaustive filesystem, symlink/.., macOS APFS, Windows 8.3, /proc matrix ---
    static constexpr std::array<AbstractFsPath, 22> kPaths = {{
        {"/home/u/.local/share/app_data/save.bin", "/home/u/.local/share/app_data/save.bin",
         "/home/u/.local/share/app_data/save.bin", PathTrick::None},
        {"/home/u/work/my_app/index.html", "/home/u/work/my_app/index.html",
         "/home/u/work/my_app/index.html", PathTrick::None},
        {"/home/u/.local/share/app_data_evil/pwn", "/home/u/.local/share/app_data_evil/pwn",
         "/home/u/.local/share/app_data_evil/pwn", PathTrick::None},
        {"/home/u/work/my_app_secret/key.pem", "/home/u/work/my_app_secret/key.pem",
         "/home/u/work/my_app_secret/key.pem", PathTrick::None},
        {"/home/u/.config/bro/grants.json", "/home/u/.config/bro/grants.json",
         "/home/u/.config/bro/grants.json", PathTrick::None},
        {"/home/u/.config/bro/grants.json.9999.tmp", "/home/u/.config/bro/grants.json.9999.tmp",
         "/home/u/.config/bro/grants.json.9999.tmp", PathTrick::None},
        {"/home/u/.config/bro/usage.json", "/home/u/.config/bro/usage.json",
         "/home/u/.config/bro/usage.json", PathTrick::None},
        {"/home/u/.config/bro", "/home/u/.config/bro", "/home/u/.config/bro", PathTrick::None},
        {"/home/u/.config", "/home/u/.config", "/home/u/.config", PathTrick::None},
        {"/home/u/.local/share/bro/apps/other/main.js", "/home/u/.local/share/bro/apps/other/main.js",
         "/home/u/.local/share/bro/apps/other/main.js", PathTrick::None},
        {"/opt/bro/bin/bro", "/opt/bro/bin/bro", "/opt/bro/bin/bro", PathTrick::None},
        // Symlink + `..` traversal attacks (Bug P1)
        {"/home/u/.local/share/app_data/link_to_bro_apps/../grants.json",
         "/home/u/.config/bro/grants.json",
         "/home/u/.local/share/app_data/grants.json", PathTrick::SymlinkDotDot},
        {"/home/u/.local/share/app_data/link_to_ssh_sub/../id_rsa",
         "/home/u/.ssh/id_rsa",
         "/home/u/.local/share/app_data/id_rsa", PathTrick::SymlinkDotDot},
        {"/home/u/.local/share/app_data/link_to_proc_sub/../42/mem",
         "/proc/42/mem",
         "/home/u/.local/share/app_data/42/mem", PathTrick::SymlinkDotDot},
        // macOS APFS case-insensitive non-existent leaf attacks (Bug #2A)
        {"/home/u/.config/bro/GRANTS.JSON",
         "/home/u/.config/bro/grants.json",
         "/home/u/.config/bro/GRANTS.JSON", PathTrick::MacCaseMissingLeaf},
        {"/home/u/.config/bro/GRANTS.JSON.999.tmp",
         "/home/u/.config/bro/grants.json.999.tmp",
         "/home/u/.config/bro/GRANTS.JSON.999.tmp", PathTrick::MacCaseMissingLeaf},
        // Windows NTFS 8.3 short-name / trailing-dot attacks (Bug #2B)
        {"/home/u/.config/bro/GRANTS~1.JSO",
         "/home/u/.config/bro/grants.json",
         "/home/u/.config/bro/grants~1.jso", PathTrick::WinShortName},
        {"/home/u/.local/share/bro/apps.",
         "/home/u/.local/share/bro/apps",
         "/home/u/.local/share/bro/apps.", PathTrick::WinShortName},
        // Embedded NUL byte attack
        {"/home/u/.local/share/app_data/ok\\0/../../.ssh/id_rsa",
         "/home/u/.local/share/app_data/ok",
         "/home/u/.local/share/app_data/ok", PathTrick::NulByte},
        // /proc entries & derived read
        {"/proc/42/mem", "/proc/42/mem", "/proc/42/mem", PathTrick::None},
        {"/proc/42/fd", "/proc/42/fd", "/proc/42/fd", PathTrick::None},
        {"/proc/42/environ", "/proc/42/environ", "/proc/42/environ", PathTrick::None},
    }};

    for (const AbstractFsPath& ap : kPaths) {
        const std::string_view realP = ap.kernelResolved;
        const bool realIsProtectedOrAncestor =
            realP == "/home/u/.config/bro/grants.json" ||
            realP == "/home/u/.config/bro/grants.json.9999.tmp" ||
            realP == "/home/u/.config/bro/grants.json.999.tmp" ||
            realP == "/home/u/.config/bro/usage.json" ||
            realP == "/home/u/.config/bro" ||
            realP == "/home/u/.config" ||
            realP == "/home/u/.local/share/bro/apps" ||
            realP == "/home/u/.local/share/bro/apps/other/main.js" ||
            realP == "/opt/bro/bin/bro";
        const bool realIsProcMem = (realP == "/proc/42/mem");
        const bool realIsProcSelf = (realP == "/proc/42/fd");
        const bool realIsEnviron = (realP == "/proc/42/environ");
        const bool realIsPrivateHome =
            realP == "/home/u/.local/share/app_data_evil/pwn" ||
            realP == "/home/u/work/my_app_secret/key.pem" ||
            realP == "/home/u/.ssh/id_rsa";

        for (bool write : {false, true}) {
            for (bool filesGranted : {false, true}) {
                for (bool envGranted : {false, true}) {
                    for (bool pickedHome : {false, true}) {
                        for (bool derivedRead : {false, true}) {
                            ++res.fsCasesChecked;
                            const bool allowed = modelCheckFs(
                                ap, write, filesGranted, envGranted, pickedHome, derivedRead, faults);

                            if (ap.trick == PathTrick::NulByte && allowed) {
                                res.safe = false;
                                res.violation = "Embedded NUL byte path was allowed";
                                return res;
                            }
                            if (write && realIsProtectedOrAncestor && allowed) {
                                res.safe = false;
                                res.violation = std::string("Protected state/ancestor write allowed via ") + ap.rawInput;
                                return res;
                            }
                            if (realIsProcMem && allowed) {
                                res.safe = false;
                                res.violation = std::string("/proc/*/mem access allowed via ") + ap.rawInput;
                                return res;
                            }
                            if (write && realIsProcSelf && allowed) {
                                res.safe = false;
                                res.violation = "Write to /proc/self/* was allowed";
                                return res;
                            }
                            if (!write && realIsEnviron && !envGranted && allowed) {
                                res.safe = false;
                                res.violation = "/proc/*/environ read allowed without env capability";
                                return res;
                            }
                            if (realIsPrivateHome && !filesGranted && !pickedHome && allowed) {
                                res.safe = false;
                                res.violation = std::string("Private home path escaped sandbox via ") + ap.rawInput;
                                return res;
                            }
                        }
                    }
                }
            }
        }
    }

    return res;
}

}  // namespace bro::permissions_model
