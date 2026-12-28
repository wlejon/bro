#pragma once

// Local spool support for `bro-ctl inbox serve --spool`, `inbox take`, and
// `inbox respond` (docs/agent-inbox.md): lets a live interactive agent keep
// `inbox serve` connected in the background while taking requests one at a
// time (marking each request `read` on the server as soon as the agent takes
// it) and sending progress/replies back through the serving daemon.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace broctl {

/// Atomically writes a pending event JSON line into `<dir>/pending/`.
bool spoolWritePending(const std::string& dir, uint64_t seq, const std::string& id, const std::string& jsonLine);

/// Reads and deletes all queued JSON lines in `<dir>/outbox/`, in order.
void spoolDrainOutbox(const std::string& dir, const std::function<void(const std::string&)>& onLine);

/// Local-only inbox subcommands (`inbox take`, `inbox respond`) that talk to
/// the local spool directory without opening a control or remote connection.
bool isLocalInboxCommand(const std::vector<std::string>& args);
int runLocalInbox(const std::vector<std::string>& args, const std::string& runtimeDir);

}  // namespace broctl
