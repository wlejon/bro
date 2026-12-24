#pragma once

#include <string>
#include <vector>

namespace bro::engine {

/// Something the docs say: a call, a class's member, a section of a guide.
struct DocsEntry {
    std::string call;   // `bro.ear.spatial(clip, opts?)`, or a guide's heading
    std::string line;   // what it is, in one sentence
    std::string text;   // all that is said there
    std::string file;   // docs/<name>
    int at = 0;         // its line there
    double worth = 1;   // against others that match as well: an example's line is less than what it is an example of
};

/// What a docs/*.js or *.md file says. `name` is the file's.
std::vector<DocsEntry> readDocs(const std::string& name, const std::string& source);

/// The entries that answer `query` best, best first. Words are matched by
/// their stems, a camelCase name by its parts, and common words also by those
/// that mean the same (sound: audio).
std::vector<DocsEntry> searchDocs(const std::vector<DocsEntry>& entries, const std::string& query, size_t most);

/// Every entry of the docs beside this executable, or of the tree it was built in.
std::vector<DocsEntry> loadDocs();

/// `bro-headless --find <words>`: prints the answers. The process's exit code.
int findInDocs(const std::string& query);

}  // namespace bro::engine
