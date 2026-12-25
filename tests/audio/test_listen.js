// Test bro.listen stream host, retention buffer, and multi-tenant streams
// Exercises listen API and host

assert(typeof bro === "object", "bro namespace exists");
assert(typeof bro.listen === "object", "bro.listen namespace exists");
assert(bro.listen.available === true, "bro.listen.available === true");

// 1. Verify top-level API functions
const methods = ["open", "supported", "apps", "retain", "audio", "frame", "info", "pause", "resume"];
for (const m of methods) {
    assert(typeof bro.listen[m] === "function", "bro.listen." + m + " is function");
}

assert(typeof bro.listen.supported() === "boolean", "supported() returns boolean");
assert(Array.isArray(bro.listen.apps()), "apps() returns array");

// 2. Retention query on default stream
bro.listen.retain(4);
const retInfo = bro.listen.info();
assert(typeof retInfo === "object" && retInfo !== null, "info() returns object");
assert(typeof retInfo.active === "boolean", "info.active is boolean");
assert(typeof retInfo.seconds === "number", "info.seconds is number");
assert(typeof retInfo.rate === "number", "info.rate is number");
assert(typeof retInfo.hop === "number", "info.hop is number");
assert(typeof retInfo.frameRate === "number", "info.frameRate is number");
assert(typeof retInfo.streamFrame === "number", "info.streamFrame is number");
assert(typeof retInfo.heldFrames === "number", "info.heldFrames is number");
assert(typeof retInfo.heldSeconds === "number", "info.heldSeconds is number");

assert(typeof bro.listen.frame() === "number", "frame() returns number");
const audioSample = bro.listen.audio(0, 5);
assert(audioSample === null || audioSample instanceof Float32Array, "audio() returns null or Float32Array");

bro.listen.retain(0);

// 3. Open an independent ListenStream
const stream = bro.listen.open("mic");
assert(typeof stream === "object" && stream !== null, "open() returns ListenStream");
assert(typeof stream.id === "number" && stream.id >= 0, "stream.id is valid number");
assert(stream.kind === "mic", "stream.kind is mic");
assert(stream.valid === true, "stream.valid is true");

// Sub-tenant views on stream
assert(typeof stream.kws === "object" && stream.kws !== null, "stream.kws view exists");
assert(typeof stream.wake === "object" && stream.wake !== null, "stream.wake view exists");
assert(typeof stream.sense === "object" && stream.sense !== null, "stream.sense view exists");
assert(typeof stream.gesture === "object" && stream.gesture !== null, "stream.gesture view exists");
// KwsStreamView.listening: a second spelling of `active`.
assert(stream.kws.listening === false, "stream.kws.listening is false before listen()");
assert(stream.kws.listening === stream.kws.active, "kws.listening mirrors kws.active");

// Stream retention and feed
stream.retain(2);
const sInfo = stream.info();
assert(typeof sInfo === "object" && sInfo !== null, "stream.info() returns object");
assert(typeof sInfo.seconds === "number", "stream.info.seconds is number");
assert(typeof stream.frame() === "number", "stream.frame() returns number");

const feedSize = sInfo.rate > 0 ? Math.floor(sInfo.rate / 4) : 4000;
stream.feed(new Float32Array(feedSize).fill(0.25));

// Paused, a stream hears nothing and keeps what it heard; resumed, its frames
// go on from there.
assert(waitUntil(() => stream.frame() > 0), "the stream took the feed");
assert(stream.info().paused === false, "a stream is not paused to begin with");
const heardTo = stream.frame();
stream.pause();
stream.pause();
assert(stream.info().paused === true && stream.valid, "pause() keeps the stream");
stream.feed(new Float32Array(feedSize).fill(0.5));
flush();
assert(stream.frame() === heardTo, "a paused stream takes no feed");
const kept = stream.audio(0, heardTo);
assert(kept && kept.length > 0 && kept.every((v) => v === 0.25), "what was heard can still be read");
stream.resume();
assert(stream.info().paused === false, "resume() listens again");
stream.feed(new Float32Array(feedSize).fill(0.5));
assert(waitUntil(() => stream.frame() > heardTo), "the frames go on from where they stopped");
assert(stream.audio(0, 0)[0] === 0.25, "the earlier sound is where it was");

// Close stream
stream.close();
assert(stream.valid === false, "stream.valid is false after close()");

console.log("test_listen: passed");
