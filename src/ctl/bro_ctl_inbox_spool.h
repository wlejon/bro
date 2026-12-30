#pragma once

// Local spool support for `bro-ctl inbox serve --spool`, `inbox take`, and
// `inbox respond` (docs/agent-inbox.md): lets a live interactive agent run a
// single command (`bro-ctl [--remote HOST] inbox take NAME [--about TEXT]`)
// that automatically ensures a detached `inbox serve NAME --spool` daemon is
// alive, waits open-ended (or `--wait SECS`) for the next request (marking it
// `read` on the server as soon as it is taken), and replies via
// `bro-ctl inbox respond NAME ID TEXT...`.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace broctl {

/// Connection flags forwarded when `inbox take` auto-starts `inbox serve --spool`.
struct SpoolTarget {
    std::string socketName;    // -s / --name
    std::string socketPath;    // -S / --socket
    std::string remote;        // -r / --remote (or $BRO_CTL_REMOTE)
    std::string remoteSocket;  // --remote-socket
    std::string sshCommand;    // --ssh-command
    bool direct = false;       // --direct
    int idleSeconds = 1800;    // --idle
};

/// Canonical key identifying which engine target a spool daemon serves.
std::string spoolTargetKey(const SpoolTarget& target);

/// Strict inbox agent name validation: 1..64 of [A-Za-z0-9._-], not "." or "..".
bool validInboxName(const std::string& name);

/// Atomically writes a pending event JSON line into `<dir>/pending/`.
bool spoolWritePending(const std::string& dir, uint64_t seq, const std::string& id, const std::string& jsonLine);

/// Reads and deletes all queued JSON lines in `<dir>/outbox/`, in order.
void spoolDrainOutbox(const std::string& dir, const std::function<void(const std::string&)>& onLine);

/// Liveness heartbeat & startup-error helpers used by `inbox serve --spool`.
void spoolTouchServeAlive(const std::string& dir, const std::string& about, const std::string& targetKey);
void spoolClearServeAlive(const std::string& dir);
void spoolWriteServeError(const std::string& dir, const std::string& err);

/// If `args` is `inbox serve NAME ... --spool`, writes `<dir>/serve.err` so an
/// auto-spawning `inbox take` reports connection errors immediately.
void spoolRecordConnectError(const std::vector<std::string>& args, const std::string& runtimeDir,
                             const std::string& err);

/// Spool subcommands (`inbox take`, `inbox respond`).
bool isLocalInboxCommand(const std::vector<std::string>& args);
int runLocalInbox(const std::vector<std::string>& args, const std::string& runtimeDir, const SpoolTarget& target);

}  // namespace broctl
