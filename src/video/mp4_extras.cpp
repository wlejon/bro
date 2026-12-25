#include "video/mp4_extras.h"

#include <string>
#include <utility>

namespace bro::video {

void readMp4Grade(uint32_t type, Mp4Boxes box, HdrGrade& into) {
    HdrGrade g = into;
    const auto place = [&](float (&at)[2], float unit) {
        at[0] = static_cast<float>(box.u16()) / unit;
        at[1] = static_cast<float>(box.u16()) / unit;
    };
    switch (type) {
        case fourcc("mdcv"):
            for (float (*at)[2] : {&g.green, &g.blue, &g.red, &g.white}) place(*at, 50000.0f);
            g.maxLuminance = static_cast<float>(box.u32()) / 10000.0f;
            g.minLuminance = static_cast<float>(box.u32()) / 10000.0f;
            break;
        case fourcc("SmDm"):
            box.skip(4);
            for (float (*at)[2] : {&g.red, &g.green, &g.blue, &g.white}) place(*at, 65536.0f);
            g.maxLuminance = static_cast<float>(box.u32()) / 256.0f;
            g.minLuminance = static_cast<float>(box.u32()) / 16384.0f;
            break;
        case fourcc("CoLL"): box.skip(4); [[fallthrough]];
        case fourcc("clli"):
            g.maxContentLight = box.u16();
            g.maxAverageLight = box.u16();
            break;
        default: return;
    }
    if (box.ok()) into = g;
}

void readMp4Remarks(Mp4Boxes udta, MediaRemarks& into) {
    static constexpr std::pair<uint32_t, const char*> kNames[] = {
        {fourcc("\251nam"), "TITLE"}, {fourcc("\251ART"), "ARTIST"}, {fourcc("\251alb"), "ALBUM"}, {fourcc("aART"), "ALBUM_ARTIST"},
        {fourcc("\251day"), "DATE"}, {fourcc("\251gen"), "GENRE"}, {fourcc("\251wrt"), "COMPOSER"}, {fourcc("\251cmt"), "COMMENT"},
        {fourcc("desc"), "DESCRIPTION"}, {fourcc("cprt"), "COPYRIGHT"}, {fourcc("\251too"), "ENCODER"},
    };
    Mp4Boxes meta = udta.find(fourcc("meta"));
    meta.skip(4);
    Mp4Boxes list = meta.find(fourcc("ilst")), item;
    uint32_t type = 0;
    while (list.next(type, item)) {
        for (const auto& [id, name] : kNames) {
            if (id != type) continue;
            Mp4Boxes data = item.find(fourcc("data"));
            const uint32_t kind = data.u32();
            data.skip(4);
            if (kind == 1 && data.left()) into.tags.emplace_back(name, std::string(data.data(), data.data() + data.left()));
        }
    }

    Mp4Boxes chpl = udta.find(fourcc("chpl"));
    const int version = chpl.u8();
    chpl.skip(version == 1 ? 7 : 3);
    for (int left = chpl.u8(); left > 0; --left) {
        MediaChapter c;
        const uint64_t start = chpl.u64();   // in 100 ns
        Mp4Boxes text = chpl.take(chpl.u8());
        if (!chpl.ok() || start > uint64_t(1) << 55) break;
        c.start = static_cast<TimeNs>(start) * 100;
        c.title.assign(text.data(), text.data() + text.left());
        if (!into.chapters.empty()) into.chapters.back().end = c.start;
        into.chapters.push_back(std::move(c));
    }
}

} // namespace bro::video
