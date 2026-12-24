#pragma once

#include <string>

namespace bro::runtime {

/// The windowed bro writes its output to a log file. When whoever started it
/// sent its output somewhere to be read (`bro app > out.txt`, `bro app | grep`),
/// what goes to the log goes there too. A terminal gets nothing: an app started
/// from one is not to write over its prompt.
///
/// Call before stdout and stderr are pointed at the log.
void keepLaunchersOutput();

/// Copies what is in the log at `path`, and all that is added, to the output
/// kept. A thread follows the file, so a slow reader holds up nothing, and a
/// crash's last lines may be in the log alone. Whether there is one to copy to.
bool echoLog(const std::string& path);

/// Copies what has been written up to now.
void finishLogEcho();

}  // namespace bro::runtime
