// Fuzz harness for brolink wire framing/reader and bromux ScreenModel +
// ImageMirror frame decoders.

#include "fuzz_driver.h"

#include <brolink/wire.h>
#include <bromux/image_codec.h>
#include <bromux/protocol.h>
#include <bromux/screen_model.h>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size == 0) return 0;
    const size_t clamped = std::min<size_t>(size, 16384);
    const char* bytes = reinterpret_cast<const char*>(data);

    // 1. Exercise brolink MessageSplitter across split feed() boundaries and Reader primitives.
    brolink::wire::MessageSplitter splitter(65536);
    const size_t mid = clamped / 2;
    splitter.feed(bytes, mid);
    brolink::wire::MessageSplitter::Message msg;
    while (splitter.next(msg)) {
        brolink::wire::Reader r(msg.payload);
        (void)r.varint();
        (void)r.svarint();
        (void)r.str_view();
        (void)r.strings();
        (void)r.pairs();
    }
    splitter.feed(bytes + mid, clamped - mid);
    while (splitter.next(msg)) {
        brolink::wire::Reader r(msg.payload);
        (void)r.strings();
        (void)r.pairs();
    }

    // 2. Exercise bromux FrameMsg -> ScreenModel::apply().
    bromux::ScreenModel model;
    bromux::FrameMsg frame;
    frame.ops.assign(bytes, clamped);
    std::string err;
    bromux::ScreenModel::Effects fx;
    (void)model.apply(frame, &err, &fx);

    // 3. Exercise bromux ImageMirror apply_images + apply_data + finish.
    bromux::ImageMirror mirror;
    brolink::wire::Reader ir(std::string_view(bytes, clamped));
    if (mirror.apply_images(ir)) {
        (void)mirror.apply_data(ir);
        (void)mirror.finish();
    }
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    std::string framed;
    brolink::wire::Writer w;
    w.varint(42);
    w.svarint(-7);
    w.str("hello");
    w.strings({"a", "b"});
    w.pairs({{"k", "v"}});
    brolink::wire::frame_message(framed, 1, w.data());

    // Valid Op_Size(80, 24) + Op_Cursor(0, 0, 1, 0)
    brolink::wire::Writer frameOps;
    frameOps.u8(uint8_t(bromux::Op_Size));
    frameOps.varint(80);
    frameOps.varint(24);
    frameOps.u8(uint8_t(bromux::Op_Cursor));
    frameOps.varint(0);
    frameOps.varint(0);
    frameOps.u8(1);
    frameOps.u8(0);

    // Valid Op_Images header with 1 image + 0 placements
    brolink::wire::Writer imgOps;
    imgOps.varint(8);
    imgOps.varint(16);
    imgOps.u8(1);
    imgOps.varint(1);  // 1 image
    imgOps.varint(1);  // key
    imgOps.varint(1);  // id
    imgOps.varint(0);  // number
    imgOps.u8(0);      // kitty
    imgOps.varint(2);  // width
    imgOps.varint(2);  // height
    imgOps.varint(1);  // nframes
    imgOps.varint(1);  // serial
    imgOps.varint(0);  // gap_ms
    imgOps.varint(0);  // current_frame
    imgOps.u32(0);     // cell_width
    imgOps.u32(0);     // cell_height
    imgOps.varint(1);  // box_cols
    imgOps.varint(1);  // box_rows
    imgOps.varint(0);  // 0 placements

    const std::vector<std::string> seeds = {
        framed,
        frameOps.take(),
        imgOps.take(),
        std::string("\x01\xff\xff\xff\xff\x0f\xff\xff\xff\xff\x0f", 11),
    };
    return bro::fuzz::runStandalone("bro_fuzz_brolink_wire", argc, argv, seeds, 5000, 16384);
}
#endif
