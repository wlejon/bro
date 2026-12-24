#include "engine/build_compare.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

#include <broimage/decode.h>
#include <broimage/encode.h>

#include "util/exe_dir.h"
#include "util/process_spawn.h"

namespace fs = std::filesystem;

namespace bro::engine {
namespace {

fs::path pathOf(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string textOf(const fs::path& p) {
    const std::u8string u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}

#ifdef _WIN32
constexpr const char* kExe = "bro-headless.exe";
#else
constexpr const char* kExe = "bro-headless";
#endif

bool isLibrary(const fs::path& p) {
    const std::string name = p.filename().string();
#ifdef _WIN32
    return p.extension() == ".dll";
#elif defined(__APPLE__)
    return p.extension() == ".dylib";
#else
    return name.find(".so") != std::string::npos;
#endif
}

void setEnv(const char* name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    if (value.empty()) unsetenv(name);
    else setenv(name, value.c_str(), 1);
#endif
}

// ── A run ───────────────────────────────────────────────────────────────────

struct Run {
    int exit = 0;
    double seconds = 0;
    std::vector<std::string> pictures;   // files, in the order they were taken
    std::vector<std::string> lines;      // what the script printed
};

std::vector<std::string> readLines(const fs::path& p) {
    std::vector<std::string> out;
    std::ifstream in(p, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        out.push_back(std::move(line));
    }
    return out;
}

bool runBuild(const fs::path& exe, const std::vector<std::string>& args, const fs::path& dir, Run& out) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    setEnv("BRO_CAPTURES", textOf(dir));
#if defined(__APPLE__)
    const char* const libs = "DYLD_LIBRARY_PATH";
#else
    const char* const libs = "LD_LIBRARY_PATH";
#endif
#ifndef _WIN32
    // A kept build's own libraries, ahead of the ones it was linked beside.
    const char* before = std::getenv(libs);
    const std::string was = before ? before : "";
    setEnv(libs, textOf(exe.parent_path()) + (was.empty() ? "" : ":" + was));
#endif
    std::vector<std::string> argv{textOf(exe), "--script-log", textOf(dir / "printed.txt")};
    argv.insert(argv.end(), args.begin(), args.end());
    std::string err;
    const auto from = std::chrono::steady_clock::now();
    out.exit = util::runAndWait(argv, err, textOf(dir / "output.txt"));
    out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
#ifndef _WIN32
    setEnv(libs, was);
#else
    (void)libs;
#endif
    setEnv("BRO_CAPTURES", "");
    if (!err.empty()) {
        std::fprintf(stderr, "--against: %s could not be started: %s\n", textOf(exe).c_str(), err.c_str());
        return false;
    }
    out.lines = readLines(dir / "printed.txt");
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.path().extension() == ".png") out.pictures.push_back(textOf(e.path()));
    std::sort(out.pictures.begin(), out.pictures.end());
    return true;
}

// ── Pictures ────────────────────────────────────────────────────────────────

struct Box {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    double weight = 0;
};

struct PictureDiff {
    bool sizes = false;      // they are not even the same size
    size_t changed = 0;
    int most = 0;
    std::vector<Box> where;  // the most changed first
};

int apart(const uint8_t* a, const uint8_t* b) {
    int most = 0;
    for (int c = 0; c < 4; ++c) most = std::max(most, std::abs(int(a[c]) - int(b[c])));
    return most;
}

constexpr int kTile = 16;

PictureDiff diffPictures(const broimage::Image& a, const broimage::Image& b) {
    PictureDiff d;
    if (a.width != b.width || a.height != b.height) {
        d.sizes = true;
        return d;
    }
    const int tw = (a.width + kTile - 1) / kTile, th = (a.height + kTile - 1) / kTile;
    std::vector<double> tiles(size_t(tw) * th, 0.0);
    for (int y = 0; y < a.height; ++y) {
        for (int x = 0; x < a.width; ++x) {
            const size_t at = (size_t(y) * a.width + x) * 4;
            const int by = apart(&a.pixels[at], &b.pixels[at]);
            if (!by) continue;
            ++d.changed;
            d.most = std::max(d.most, by);
            tiles[size_t(y / kTile) * tw + x / kTile] += by;
        }
    }
    // Changed tiles that touch, or have one unchanged tile between, are one place.
    std::vector<char> seen(tiles.size(), 0);
    for (int start = 0; start < int(tiles.size()); ++start) {
        if (seen[start] || tiles[start] == 0) continue;
        Box box{a.width, a.height, 0, 0, 0};
        std::vector<int> todo{start};
        seen[start] = 1;
        while (!todo.empty()) {
            const int at = todo.back();
            todo.pop_back();
            const int tx = at % tw, ty = at / tw;
            box.x0 = std::min(box.x0, tx * kTile);
            box.y0 = std::min(box.y0, ty * kTile);
            box.x1 = std::max(box.x1, std::min(a.width, (tx + 1) * kTile));
            box.y1 = std::max(box.y1, std::min(a.height, (ty + 1) * kTile));
            box.weight += tiles[at];
            for (int y = std::max(0, ty - 2); y <= std::min(th - 1, ty + 2); ++y)
                for (int x = std::max(0, tx - 2); x <= std::min(tw - 1, tx + 2); ++x)
                    if (const int n = y * tw + x; !seen[n] && tiles[n] > 0) {
                        seen[n] = 1;
                        todo.push_back(n);
                    }
        }
        d.where.push_back(box);
    }
    std::sort(d.where.begin(), d.where.end(), [](const Box& l, const Box& r) { return l.weight > r.weight; });
    return d;
}

// The places that changed most, a row each: before, after, and how far apart
// (black where equal, brightened until the largest difference is white). Drawn
// enlarged by whole numbers, or shrunk when the place is large.
bool writeSheet(const fs::path& path, const broimage::Image& a, const broimage::Image& b, const PictureDiff& d) {
    constexpr int kPane = 480, kGap = 8;
    struct Row {
        Box box;
        double scale;
        int w, h;
    };
    std::vector<Row> rows;
    for (size_t i = 0; i < d.where.size() && i < 4; ++i) {
        Box box = d.where[i];
        // At least 64 px across, so there is something around it to know it by.
        const auto widen = [](int& lo, int& hi, int size) {
            const int more = std::max(16, (64 - (hi - lo) + 1) / 2);
            lo = std::max(0, lo - more);
            hi = std::min(size, hi + more);
        };
        widen(box.x0, box.x1, a.width);
        widen(box.y0, box.y1, a.height);
        const int w = box.x1 - box.x0, h = box.y1 - box.y0;
        double scale = std::min(double(kPane) / w, double(kPane) / h);
        if (scale >= 1) scale = std::floor(scale);
        rows.push_back({box, scale, std::max(1, int(w * scale)), std::max(1, int(h * scale))});
    }
    broimage::Image sheet;
    sheet.width = 3 * kPane + 2 * kGap;
    for (const Row& r : rows) sheet.height += r.h + (sheet.height ? kGap : 0);
    if (!sheet.height) return false;
    sheet.pixels.assign(size_t(sheet.width) * sheet.height * 4, 255);
    int top = 0;
    for (const Row& r : rows) {
        for (int pane = 0; pane < 3; ++pane) {
            for (int y = 0; y < r.h; ++y) {
                for (int x = 0; x < r.w; ++x) {
                    // The mean over what the pixel covers, one pixel when enlarged.
                    const int sx0 = r.box.x0 + int(x / r.scale), sy0 = r.box.y0 + int(y / r.scale);
                    const int sx1 = std::min(r.box.x1, std::max(sx0 + 1, r.box.x0 + int((x + 1) / r.scale)));
                    const int sy1 = std::min(r.box.y1, std::max(sy0 + 1, r.box.y0 + int((y + 1) / r.scale)));
                    int sum[3] = {0, 0, 0}, n = 0, most = 0;
                    for (int sy = sy0; sy < sy1; ++sy)
                        for (int sx = sx0; sx < sx1; ++sx, ++n) {
                            const size_t at = (size_t(sy) * a.width + sx) * 4;
                            if (pane == 2) most = std::max(most, apart(&a.pixels[at], &b.pixels[at]));
                            else
                                for (int c = 0; c < 3; ++c) sum[c] += (pane ? b : a).pixels[at + c];
                        }
                    uint8_t* to = &sheet.pixels[(size_t(top + y) * sheet.width + pane * (kPane + kGap) + x) * 4];
                    for (int c = 0; c < 3; ++c)
                        to[c] = pane == 2 ? uint8_t(most * 255 / std::max(1, d.most)) : uint8_t(sum[c] / std::max(1, n));
                }
            }
        }
        top += r.h + kGap;
    }
    return broimage::encode_png_file(textOf(path), sheet.pixels.data(), sheet.width, sheet.height, 4);
}

// ── Lines ───────────────────────────────────────────────────────────────────

// A line with each number in it as '#', and the numbers.
std::string masked(const std::string& line, std::vector<double>& numbers) {
    std::string out;
    for (size_t i = 0; i < line.size();) {
        const char c = line[i];
        const bool digit = c >= '0' && c <= '9';
        const bool inWord = i && (std::isalpha(static_cast<unsigned char>(line[i - 1])) || line[i - 1] == '_');
        if (digit && !inWord) {
            char* end = nullptr;
            numbers.push_back(std::strtod(line.c_str() + i, &end));
            i = size_t(end - line.c_str());
            out += '#';
        } else {
            out += c;
            ++i;
        }
    }
    return out;
}

// Pairs of lines, one of each side, or one with nothing on the other: the
// longest run of shapes (numbers masked) the two have in common.
std::vector<std::pair<int, int>> pairLines(const std::vector<std::string>& a, const std::vector<std::string>& b) {
    std::vector<std::string> ma, mb;
    std::vector<double> none;
    for (const auto& l : a) ma.push_back(masked(l, none));
    for (const auto& l : b) mb.push_back(masked(l, none));
    std::vector<std::pair<int, int>> out;
    size_t i = 0, j = 0;
    if (ma.size() * mb.size() > 16'000'000) {
        for (; i < std::max(ma.size(), mb.size()); ++i)
            out.emplace_back(i < ma.size() ? int(i) : -1, i < mb.size() ? int(i) : -1);
        return out;
    }
    std::vector<std::vector<int>> common(ma.size() + 1, std::vector<int>(mb.size() + 1, 0));
    for (size_t x = ma.size(); x-- > 0;)
        for (size_t y = mb.size(); y-- > 0;)
            common[x][y] = ma[x] == mb[y] ? common[x + 1][y + 1] + 1 : std::max(common[x + 1][y], common[x][y + 1]);
    while (i < ma.size() || j < mb.size()) {
        if (i < ma.size() && j < mb.size() && ma[i] == mb[j]) out.emplace_back(int(i++), int(j++));
        else if (j >= mb.size() || (i < ma.size() && common[i + 1][j] >= common[i][j + 1])) out.emplace_back(int(i++), -1);
        else out.emplace_back(-1, int(j++));
    }
    return out;
}

std::string shortened(const std::string& s) { return s.size() > 200 ? s.substr(0, 200) + "..." : s; }

// The numbers `line` has at its place in each run of a build.
std::vector<std::vector<double>> numbersAcross(const std::vector<Run>& runs, const std::string& shape, int nth) {
    std::vector<std::vector<double>> out;
    for (const Run& r : runs) {
        int seen = 0;
        for (const std::string& l : r.lines) {
            std::vector<double> n;
            if (masked(l, n) != shape || seen++ != nth) continue;
            out.push_back(std::move(n));
            break;
        }
    }
    return out;
}

int compareLines(const std::vector<Run>& a, const std::vector<Run>& b) {
    const auto& before = a.back().lines;
    const auto& after = b.back().lines;
    std::map<std::string, int> nth;
    std::vector<std::string> report;
    int differ = 0, unsteady = 0;
    for (const auto& [i, j] : pairLines(before, after)) {
        std::vector<double> none;
        if (i >= 0 && j >= 0) {
            const std::string shape = masked(before[size_t(i)], none);
            const int which = nth[shape]++;
            if (none.empty()) continue;
            const auto as = numbersAcross(a, shape, which), bs = numbersAcross(b, shape, which);
            bool apartHere = false, wobbles = false;
            std::string how;
            for (size_t n = 0; n < none.size(); ++n) {
                double lowA = 1e300, highA = -1e300, lowB = 1e300, highB = -1e300;
                for (const auto& r : as) lowA = std::min(lowA, r[n]), highA = std::max(highA, r[n]);
                for (const auto& r : bs) lowB = std::min(lowB, r[n]), highB = std::max(highB, r[n]);
                if (lowA == lowB && highA == highB && lowA == highA) continue;
                const double spread = std::max(highA - lowA, highB - lowB);
                // The builds are apart when no run of one is among the other's,
                // by more than the runs of one are apart themselves.
                const double gap = std::max(lowB - highA, lowA - highB);
                if (gap <= spread) {
                    wobbles = true;
                    continue;
                }
                apartHere = true;
                const double midA = (lowA + highA) / 2, midB = (lowB + highB) / 2;
                char buf[96];
                if (midA != 0) std::snprintf(buf, sizeof buf, "%s%.6g -> %.6g (%+.1f%%)", how.empty() ? "" : ", ", midA, midB, (midB - midA) / std::fabs(midA) * 100);
                else std::snprintf(buf, sizeof buf, "%s%.6g -> %.6g", how.empty() ? "" : ", ", midA, midB);
                how += buf;
            }
            if (apartHere) {
                ++differ;
                report.push_back("    " + shortened(after[size_t(j)]));
                report.push_back("        " + how);
            } else if (wobbles) {
                ++unsteady;
            }
        } else {
            const std::vector<Run>& mine = i >= 0 ? a : b;
            const std::vector<Run>& theirs = i >= 0 ? b : a;
            const std::string& line = i >= 0 ? before[size_t(i)] : after[size_t(j)];
            const std::string shape = masked(line, none);
            const int which = i >= 0 ? nth[shape]++ : 0;
            const bool always = numbersAcross(mine, shape, 0).size() == mine.size();
            const bool never = i >= 0 ? numbersAcross(theirs, shape, which).empty() : numbersAcross(theirs, shape, 0).size() < theirs.size();
            if (!always || !never) {
                ++unsteady;
                continue;
            }
            ++differ;
            report.push_back((i >= 0 ? "  - " : "  + ") + shortened(line));
        }
    }
    std::printf("printed: %zu line%s, %d differ", after.size(), after.size() == 1 ? "" : "s", differ);
    if (unsteady) std::printf(", %d change from run to run of one build", unsteady);
    std::printf("\n");
    constexpr size_t kMost = 60;
    for (size_t i = 0; i < report.size() && i < kMost; ++i) std::printf("%s\n", report[i].c_str());
    if (report.size() > kMost) std::printf("  ... and %zu more lines of this\n", report.size() - kMost);
    return differ;
}

int comparePictures(const std::vector<Run>& a, const std::vector<Run>& b, const fs::path& dir) {
    const auto& before = a.back().pictures;
    const auto& after = b.back().pictures;
    const size_t both = std::min(before.size(), after.size());
    int differ = 0, unsteady = 0;
    std::vector<std::string> report;
    for (size_t i = 0; i < both; ++i) {
        broimage::Image x, y;
        const std::string name = textOf(pathOf(after[i]).filename());
        if (!broimage::decode_file(before[i], x) || !broimage::decode_file(after[i], y)) {
            report.push_back("  " + name + ": cannot be read");
            ++differ;
            continue;
        }
        const PictureDiff d = diffPictures(x, y);
        char buf[256];
        if (d.sizes) {
            std::snprintf(buf, sizeof buf, "  %s: %dx%d is now %dx%d", name.c_str(), x.width, x.height, y.width, y.height);
            report.push_back(buf);
            ++differ;
            continue;
        }
        if (!d.changed) continue;
        // How much it changes by itself, one run of a build to the next.
        size_t own = 0;
        int ownMost = 0;
        for (const std::vector<Run>* runs : {&a, &b}) {
            for (size_t r = 0; r + 1 < runs->size(); ++r) {
                if (i >= (*runs)[r].pictures.size()) continue;
                broimage::Image z;
                if (!broimage::decode_file((*runs)[r].pictures[i], z)) continue;
                const PictureDiff s = diffPictures(z, runs == &a ? x : y);
                own = std::max(own, s.changed);
                ownMost = std::max(ownMost, s.most);
            }
        }
        if (own * 2 >= d.changed && ownMost * 2 >= d.most) {
            ++unsteady;
            continue;
        }
        ++differ;
        const fs::path sheet = dir / pathOf(name + ".compare.png");
        const double part = 100.0 * double(d.changed) / (double(x.width) * x.height);
        std::snprintf(buf, sizeof buf, "  %s: %.*f%% of its pixels, by up to %d of 255, in %zu place%s, most at %d,%d %dx%d", name.c_str(),
                      part < 0.1 ? 4 : 1, part, d.most, d.where.size(), d.where.size() == 1 ? "" : "s", d.where[0].x0,
                      d.where[0].y0, d.where[0].x1 - d.where[0].x0, d.where[0].y1 - d.where[0].y0);
        report.push_back(buf);
        if (own) {
            std::snprintf(buf, sizeof buf, "      (between runs of one build: %.1f%%, by up to %d)",
                          100.0 * double(own) / (double(x.width) * x.height), ownMost);
            report.push_back(buf);
        }
        if (writeSheet(sheet, x, y, d)) report.push_back("      " + textOf(sheet));
    }
    std::printf("pictures: %zu, %d differ", after.size(), differ);
    if (unsteady) std::printf(", %d change as much from run to run of one build", unsteady);
    std::printf("\n");
    for (const auto& l : report) std::printf("%s\n", l.c_str());
    if (differ) std::printf("  (in each: before | after | how far apart, a row for each place, most changed first)\n");
    if (before.size() != after.size()) {
        std::printf("  the other build took %zu picture%s, this one %zu%s\n", before.size(), before.size() == 1 ? "" : "s", after.size(),
                    before.empty() ? " (a build from before --against hands none over)" : "");
        ++differ;
    }
    return differ;
}

}  // namespace

int keepBuild(const std::string& dir) {
    const fs::path from = pathOf(util::executableDir()), to = pathOf(dir);
    std::error_code ec;
    fs::create_directories(to, ec);
    uintmax_t bytes = 0;
    int files = 0;
    for (const auto& e : fs::directory_iterator(from, ec)) {
        const std::string name = e.path().filename().string();
        if (!e.is_regular_file() || (name != kExe && !isLibrary(e.path()))) continue;
        std::error_code failed;
        fs::copy_file(e.path(), to / e.path().filename(), fs::copy_options::overwrite_existing, failed);
        if (failed) {
            std::fprintf(stderr, "--keep: %s: %s\n", textOf(to / e.path().filename()).c_str(), failed.message().c_str());
            return 1;
        }
        bytes += e.file_size(failed);
        ++files;
    }
    // The read-only data beside it (exe_dir.h resourceDir).
    if (std::error_code none; fs::is_directory(from / "system", none))
        fs::copy(from / "system", to / "system", fs::copy_options::recursive | fs::copy_options::overwrite_existing, none);
    if (ec || !files) {
        std::fprintf(stderr, "--keep: nothing to copy from %s\n", textOf(from).c_str());
        return 1;
    }
    std::printf("kept in %s: %d files, %.0f MB\n", dir.c_str(), files, double(bytes) / 1e6);
    return 0;
}

int compareBuilds(const std::string& other, const std::vector<std::string>& args, int rounds, const std::string& outDir) {
    std::error_code ec;
    fs::path theirs = pathOf(other);
    if (fs::is_directory(theirs, ec)) theirs /= kExe;
    if (!fs::exists(theirs, ec)) {
        std::fprintf(stderr, "--against: no build at %s\n", textOf(theirs).c_str());
        return 1;
    }
    theirs = fs::absolute(theirs, ec);
    const fs::path ours = pathOf(util::executableDir()) / kExe;
    fs::path dir = pathOf(outDir);
    if (outDir.empty()) {
        const auto stamp = std::chrono::system_clock::now().time_since_epoch() / std::chrono::milliseconds(1);
        dir = fs::temp_directory_path(ec) / ("bro-against-" + std::to_string(stamp));
    }
    fs::create_directories(dir, ec);
    dir = fs::absolute(dir, ec);

    // Both draw the same random numbers and start at the same moment, so what
    // differs is the builds'.
    if (!std::getenv("BRO_SEED")) setEnv("BRO_SEED", "1");
    if (!std::getenv("BRO_DATE")) setEnv("BRO_DATE", "2026-01-15T12:00:00Z");

    std::vector<Run> a(static_cast<size_t>(std::max(1, rounds))), b(a.size());
    for (size_t r = 0; r < a.size(); ++r) {
        // A picture left by an earlier comparison into the same directory is not this one's.
        for (const char* side : {"before", "after"}) fs::remove_all(dir / side / std::to_string(r + 1), ec);
        if (!runBuild(theirs, args, dir / "before" / std::to_string(r + 1), a[r])) return 1;
        if (!runBuild(ours, args, dir / "after" / std::to_string(r + 1), b[r])) return 1;
    }

    int differ = 0;
    if (a.back().exit != b.back().exit) {
        std::printf("exit code: %d is now %d\n", a.back().exit, b.back().exit);
        ++differ;
    } else if (b.back().exit) {
        std::printf("exit code: %d from both\n", b.back().exit);
    }
    differ += comparePictures(a, b, dir);
    differ += compareLines(a, b);
    const auto quickest = [](const std::vector<Run>& runs) {
        double s = 1e300;
        for (const Run& r : runs) s = std::min(s, r.seconds);
        return s;
    };
    std::printf("time: %.2f s, was %.2f s (the quicker of %zu)\n", quickest(b), quickest(a), a.size());
    std::printf("all of it: %s\n", textOf(dir).c_str());
    return differ ? 3 : 0;
}

}  // namespace bro::engine
