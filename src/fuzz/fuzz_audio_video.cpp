// Fuzz harness for broaudio file/tag decoders (WAV, FLAC, MP3, Ogg Vorbis/Opus,
// MP4/M4A, Matroska/WebM tags) and bro video parsers (AV1 OBU, WebM demuxer).

#include "fuzz_driver.h"

#include "video/av1_obu.h"
#include "video/webm_demuxer.h"
#include <broaudio/io/audio_file.h>
#include <broaudio/io/audio_tags.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#ifdef _WIN32
#include <process.h>
#define BRO_FUZZ_PID() _getpid()
#else
#include <unistd.h>
#define BRO_FUZZ_PID() getpid()
#endif

namespace {

struct ScratchWebM {
    std::filesystem::path dir;
    std::filesystem::path path;
    ScratchWebM() {
        std::error_code ec;
        dir = std::filesystem::temp_directory_path(ec) /
              ("bro_fuzz_av_" + std::to_string(static_cast<long long>(BRO_FUZZ_PID())));
        std::filesystem::create_directories(dir, ec);
        path = dir / "input.webm";
    }
    ~ScratchWebM() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    bool write(const uint8_t* data, size_t n) const {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        if (n > 0) f.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(n));
        return static_cast<bool>(f);
    }
};

ScratchWebM& scratch() {
    static ScratchWebM s;
    return s;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size < 2) return 0;
    const uint8_t selector = data[0] % 4u;
    const uint8_t* payload = data + 1;
    const size_t n = std::min<size_t>(size - 1, 32768);

    switch (selector) {
        case 0: {
            broaudio::AudioTags tags;
            std::string err;
            (void)broaudio::readAudioTagsFromMemory(payload, n, tags, &err);
            break;
        }
        case 1: {
            (void)broaudio::loadAudioFileFromMemory(payload, n);
            break;
        }
        case 2: {
            std::span<const uint8_t> sp(payload, n);
            (void)bro::video::av1BlockFromTemporalUnit(sp);
            (void)bro::video::av1CodecPrivate(sp);
            break;
        }
        case 3: {
            auto& sf = scratch();
            if (sf.write(payload, n)) {
                bro::video::WebMDemuxer demux;
                if (demux.open(sf.path.string())) {
                    bro::video::MediaPacket pkt;
                    for (int i = 0; i < 32 && demux.readPacket(pkt); ++i) {}
                }
            }
            break;
        }
    }
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    const std::vector<std::string> seeds = {
        std::string("\x00RIFF\x24\x00\x00\x00WAVEfmt \x10\x00\x00\x00\x01\x00\x01\x00\x80\xbb\x00\x00\x00\x77\x01\x00\x02\x00\x10\x00""data\x00\x00\x00\x00", 45),
        std::string("\x01fLaC\x80\x00\x00\x22\x10\x00\x10\x00\x00\x00\x00\x00\x00\x00\x0a\xc4\x42\xf0\x00\x00\x00\x00", 27),
        std::string("\x00\x00\x00\x00\x18""ftypisom\x00\x00\x02\x00isommp41\x00\x00\x00\x08moov", 33),
        std::string("\x00ID3\x04\x00\x00\x00\x00\x00\x0fTIT2\x00\x00\x00\x05\x00\x00\x03Test", 26),
        std::string("\x01OggS\x00\x02\x00\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x01\x13OpusHead\x01\x02\x00\x00\x80\xbb\x00\x00\x00\x00\x00", 48),
        std::string("\x02\x12\x00\x0a\x0b\x00\x00\x00\x42\xab\xbf\xc3\x77\x6b\xe4\x01", 16),
        std::string("\x03\x1a\x45\xdf\xa3\x93\x42\x82\x84webm\x42\x87\x81\x02\x42\x85\x81\x02", 20),
    };
    return bro::fuzz::runStandalone("bro_fuzz_audio_video", argc, argv, seeds, 4000, 16384);
}
#endif
