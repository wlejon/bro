// The MP4 reader against ffprobe: every packet of the files in tests/video/mp4
// (made and listed by make.sh there), seeks within them, and the same files
// damaged, which have to be read or refused, and no more than that. And
// AudioReader, over their sound.

#include "video/audio_reader.h"
#include "video/mp4_demuxer.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

using namespace bro::video;
namespace fs = std::filesystem;

namespace {

int failures = 0;

void fail(const std::string& what) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
}

struct Packet {
    long long us = 0;
    size_t bytes = 0;
    bool key = false;
    uint32_t crc = 0;
};

uint32_t crc32(const std::vector<uint8_t>& data) {
    uint32_t sum = ~0u;
    for (const uint8_t b : data) {
        sum ^= b;
        for (int i = 0; i < 8; ++i) sum = sum >> 1 ^ (sum & 1 ? 0xedb88320u : 0u);
    }
    return ~sum;
}

std::map<uint32_t, std::vector<Packet>> listed(const fs::path& path) {
    std::map<uint32_t, std::vector<Packet>> all;
    std::ifstream in(path);
    uint32_t track = 0;
    Packet p;
    std::string key, crc;
    while (in >> track >> p.us >> p.bytes >> key >> crc) {
        p.key = key == "K";
        p.crc = static_cast<uint32_t>(std::stoul(crc, nullptr, 16));
        all[track].push_back(p);
    }
    return all;
}

void compare(const fs::path& file) {
    const std::string name = file.filename().string();
    Mp4Demuxer in;
    if (!in.open(file.string())) return fail(name + " does not open: " + in.lastError());
    std::map<uint32_t, std::vector<Packet>> got;
    MediaPacket m;
    while (in.readPacket(m)) got[m.trackId].push_back({m.pts / 1000, m.data->size(), m.keyframe, crc32(*m.data)});
    const auto want = listed(fs::path(file).concat(".packets"));
    if (want.empty() || got.size() != want.size()) return fail(name + ": not its tracks");
    for (const auto& [track, packets] : want) {
        const std::vector<Packet>& have = got[track];
        const std::string where = name + " track " + std::to_string(track);
        if (have.size() != packets.size()) {
            fail(where + ": " + std::to_string(have.size()) + " packets, not " + std::to_string(packets.size()));
            continue;
        }
        // Where an edit starts between two frames, ffprobe moves the track for
        // the later one to be at 0; here it stays where the edit has it.
        const long long apart = name == "cut.mp4" ? have[0].us - packets[0].us : 0;
        if (std::llabs(apart) > 40000) fail(where + ": starts " + std::to_string(apart) + " us off");
        for (size_t i = 0; i < packets.size(); ++i) {
            const Packet &a = have[i], &b = packets[i];
            if (std::llabs(a.us - apart - b.us) <= 2 && a.bytes == b.bytes && a.key == b.key && a.crc == b.crc) continue;
            fail(where + " packet " + std::to_string(i) + ": " + std::to_string(a.us) + " us, " + std::to_string(a.bytes) +
                 " bytes, not " + std::to_string(b.us) + ", " + std::to_string(b.bytes));
            break;
        }
    }
}

void seeks(const fs::path& file) {
    const std::string name = file.filename().string();
    Mp4Demuxer in;
    if (!in.open(file.string())) return;
    uint32_t video = 0;
    for (const TrackInfo& t : in.tracks())
        if (t.kind == TrackKind::Video) video = t.id;
    std::vector<TimeNs> keys;
    MediaPacket m;
    while (in.readPacket(m))
        if (m.trackId == video && m.keyframe) keys.push_back(m.pts);
    for (int ms = 0; ms <= 2500; ms += 130) {
        const TimeNs to = ms * 1'000'000ll;
        TimeNs want = keys.front();
        for (const TimeNs k : keys)
            if (k <= to) want = k;
        if (!in.seekTo(to)) return fail(name + ": will not seek");
        bool sound = false;
        while (in.readPacket(m) && m.trackId != video) {
            if (!sound && m.pts > std::max<TimeNs>(0, want - 500'000'000)) fail(name + ": sound starts too late for its decoder");
            sound = true;
        }
        if (m.pts != want || !m.keyframe) return fail(name + ": a seek to " + std::to_string(ms) + " ms lands elsewhere");
    }
}

/// The sound is a sine of 440 Hz that begins at 0: read from anywhere, at
/// another rate, it has to be where in its turn that instant is.
void sound(const fs::path& file) {
    const std::string name = file.filename().string();
    for (const uint32_t rate : {0u, 44100u}) {
        auto in = std::make_unique<Mp4Demuxer>();
        if (!in->open(file.string())) return;
        TrackInfo track;
        for (const TrackInfo& t : in->tracks())
            if (t.kind == TrackKind::Audio) track = t;
        if (!track.id) return;
        const auto reader = AudioReader::open(std::move(in), createAudioDecoder(track), track, rate, 2);
        if (!reader) return fail(name + ": its sound is not decoded");
        if (rate && reader->sampleRate() != rate) return fail(name + ": its sound comes at another rate");
        const double step = 2 * std::numbers::pi * 440 / reader->sampleRate();
        for (const double at : {0.0, 0.25, 0.4321, 0.8}) {
            reader->seek(static_cast<TimeNs>(at * 1e9));
            std::vector<float> all, some;
            while (reader->read(some) == AudioReader::Got::Sound) all.insert(all.end(), some.begin(), some.end());
            const size_t length = all.size() / reader->channels(), want = static_cast<size_t>((track.durationNs / 1e9 - at) * reader->sampleRate());
            if (length + 2 < want || length > want + 2)
                fail(name + " from " + std::to_string(at) + ": " + std::to_string(length) + " frames of sound, not " + std::to_string(want));
            if (name.starts_with("fragments")) continue;   // without an edit list, they do not say what comes before 0
            double s = 0, c = 0;
            for (size_t i = 0; i < 6000 && i < length; ++i) {
                const double turn = step * static_cast<double>(i) + 2 * std::numbers::pi * 440 * at;
                s += all[i * reader->channels()] * std::sin(turn);
                c += all[i * reader->channels()] * std::cos(turn);
            }
            const bool halved = name == "padded_he.m4a";   // made stereo at 3 dB less
            const double ms = std::atan2(c, s) / (2 * std::numbers::pi * 0.44), level = 2 * std::hypot(s, c) / 6000;
            if (std::abs(ms) > 0.1 || std::abs(level - (halved ? 0.088 : 0.125)) > 0.02)
                fail(name + " from " + std::to_string(at) + ": the sound is " + std::to_string(ms) + " ms out, at a level of " + std::to_string(level));
        }
    }
}

void damaged(const fs::path& file, const fs::path& scratch) {
    std::ifstream f(file, std::ios::binary);
    const std::vector<char> whole{std::istreambuf_iterator<char>(f), {}};
    uint32_t rng = 12345;
    const auto next = [&](size_t below) {
        rng = rng * 1664525u + 1013904223u;
        return static_cast<size_t>(rng >> 8) % below;
    };
    // The boxes are where the damage tells; the pictures are only copied.
    std::vector<size_t> boxes;
    for (size_t i = 4; i + 4 < whole.size(); ++i) {
        const std::string type(&whole[i], 4);
        for (const char* b : {"moov", "trak", "tkhd", "mdhd", "elst", "stsd", "esds", "avcC", "stts", "ctts", "stsc", "stsz", "stco", "stss",
                              "moof", "tfhd", "tfdt", "trun", "trex", "dOps", "hvcC"})
            if (type == b) boxes.push_back(i);
    }
    for (int round = 0; round < 250; ++round) {
        std::vector<char> bytes = whole;
        for (size_t n = 1 + next(4); n; --n) {
            const size_t at = boxes[next(boxes.size())] - 4 + next(40);
            if (at < bytes.size()) bytes[at] = next(3) ? static_cast<char>(next(256)) : static_cast<char>(next(2) ? 0xff : 0x7f);
        }
        if (next(4) == 0) bytes.resize(next(bytes.size()));
        std::ofstream(scratch, std::ios::binary | std::ios::trunc).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        Mp4Demuxer in;
        if (!in.open(scratch.string())) continue;
        MediaPacket m;
        for (int i = 0; i < 400 && in.readPacket(m); ++i) {}
        in.seekTo(1'000'000'000);
        in.readPacket(m);
    }
}

} // namespace

int main(int argc, char** argv) {
    const fs::path dir = argc > 1 ? argv[1] : BRO_MP4_FIXTURES;
    const fs::path scratch = fs::temp_directory_path() / ("bro_mp4_test_" + std::to_string(std::hash<std::string>{}(fs::current_path().string())) + ".mp4");
    int files = 0;
    for (const auto& e : fs::directory_iterator(dir)) {
        const std::string kind = e.path().extension().string();
        if (kind == ".m4a") sound(e.path());
        if (kind != ".mp4" && kind != ".mov") continue;
        compare(e.path());
        seeks(e.path());
        sound(e.path());
        damaged(e.path(), scratch);
        ++files;
        if (e.path().filename() == "turned.mov") {
            Mp4Demuxer in;
            if (in.open(e.path().string()) && in.tracks()[0].rotationDegrees != 270) fail("turned.mov is not turned as it says");
        }
        if (e.path().filename() == "wide.mp4") {
            Mp4Demuxer in;
            if (in.open(e.path().string()) && in.tracks()[0].colour != PictureColour{9, 16, 9, false}) fail("wide.mp4 is not in the colours it says");
        }
    }
    std::error_code ec;
    fs::remove(scratch, ec);
    if (files < 8) fail("the files are not there");
    std::printf("bro_mp4_test: %d files, %s\n", files, failures ? "FAILED" : "as ffprobe reads them");
    return failures ? 1 : 0;
}
