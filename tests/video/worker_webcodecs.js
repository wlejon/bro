// Worker for test_webcodecs.js: says what came, and sends it back.
self.onmessage = async (e) => {
    const { frame, sound, chunk } = e.data;
    const said = {};
    try {
        said.frame = [frame instanceof VideoFrame, frame.format, frame.timestamp, frame.duration, frame.rotation, frame.displayWidth].join();
        const px = new Uint8Array(frame.allocationSize({ format: 'RGBA' }));
        await frame.copyTo(px, { format: 'RGBA' });
        said.pixel = Array.from(px.subarray(0, 4)).join();
        said.sound = [sound instanceof AudioData, sound.format, sound.numberOfFrames, sound.timestamp].join();
        const bytes = new Uint8Array(chunk.byteLength);
        chunk.copyTo(bytes);
        said.chunk = [chunk instanceof EncodedVideoChunk, chunk.type, chunk.duration, Array.from(bytes).join('-')].join();
    } catch (err) {
        said.error = String((err && err.stack) || err);
    }
    self.postMessage({ said, frame, sound }, [frame, sound]);
    said.after = [frame.format, sound.format].join();
    self.postMessage({ after: said.after });
};
