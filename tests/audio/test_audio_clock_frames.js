// An AudioContext's clock goes with the frames where no device pulls its sound: at the display's rate as
// well as stepped, and what a page hears of its own graph (an analyser) goes with it.
const ac = new AudioContext(), tone = ac.createOscillator(), ear = ac.createAnalyser(), wave = new Float32Array(ear.fftSize);
tone.connect(ear).connect(ac.destination);
tone.start();

const near = (a, b, by) => Math.abs(a - b) <= by;
let from = ac.currentTime;
const paced = runFrames(30, { refreshHz: 60 });
assert(near(ac.currentTime - from, paced.wallMs / 1000, 0.05), `30 paced frames of ${paced.wallMs} ms moved it ${ac.currentTime - from} s`);
ear.getFloatTimeDomainData(wave);
assert(wave.some((v) => Math.abs(v) > 0.5), 'the tone is heard');

from = ac.currentTime;
runFrames(50, { stepMs: 10 });
assert(near(ac.currentTime - from, 0.5, 0.02), `50 steps of 10 ms moved it ${ac.currentTime - from} s`);
