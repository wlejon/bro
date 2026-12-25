// AudioWorklet in an OfflineAudioContext, where every sample is known: a module
// from a blob: URL, a-rate and k-rate params, processorOptions, messages both
// ways, and a processor that throws.

const source = `
registerProcessor('scale', class extends AudioWorkletProcessor {
    static get parameterDescriptors() {
        return [{ name: 'gain', defaultValue: 1, minValue: 0, maxValue: 10 },
                { name: 'offset', defaultValue: 0, automationRate: 'k-rate' }];
    }
    constructor(options) {
        super();
        this.bias = 0;
        this.port.onmessage = (e) => { this.bias = e.data.bias; };
        this.port.postMessage({ made: options.processorOptions.tag, inputs: options.numberOfInputs });
    }
    process(inputs, outputs, { gain, offset }) {
        const input = inputs[0][0], output = outputs[0][0];
        for (let i = 0; i < output.length; i++)
            output[i] = input[i] * (gain.length > 1 ? gain[i] : gain[0]) + offset[0] + this.bias;
        if (currentFrame === 128)
            this.port.postMessage({ frame: currentFrame, time: currentTime, rate: sampleRate,
                                    gain: gain.length, offset: offset.length });
        return true;
    }
});
registerProcessor('boom', class extends AudioWorkletProcessor {
    process(inputs, outputs) {
        if (currentFrame >= 128) throw new RangeError('boom');
        outputs[0][0].fill(1);
        return true;
    }
});
`;

const LENGTH = 512, RATE = 48000;
const ctx = new OfflineAudioContext(2, LENGTH, RATE);
const url = URL.createObjectURL(new Blob([source], { type: 'text/javascript' }));
let added = false, failure = null;
ctx.audioWorklet.addModule(url).then(() => { added = true; }, (e) => { failure = e; });
assert(waitUntil(() => added || failure), 'addModule settles');
assert(added, 'the module ran, got ' + (failure && failure.message));

let refused = '';
try { new AudioWorkletNode(ctx, 'nothing'); } catch (e) { refused = e.name; }
assert(refused === 'InvalidStateError', 'an unregistered name is refused, got ' + refused);

class ScaleNode extends AudioWorkletNode {
    constructor(context) {
        super(context, 'scale', { parameterData: { gain: 3 }, processorOptions: { tag: 'a' } });
    }
}
const scale = new ScaleNode(ctx);
assert(scale instanceof ScaleNode && scale instanceof AudioWorkletNode, 'a subclass makes its own kind');
const gain = scale.parameters.get('gain'), offset = scale.parameters.get('offset');
assert(gain.value === 3 && gain.maxValue === 10 && gain.automationRate === 'a-rate', 'the gain param');
assert(offset.automationRate === 'k-rate' && scale.parameters.size === 2, 'the offset param');
gain.setValueAtTime(1, 0);
gain.linearRampToValueAtTime(3, LENGTH / RATE);
offset.setValueAtTime(0, 0);
offset.linearRampToValueAtTime(1, LENGTH / RATE);

const messages = [];
scale.port.onmessage = (e) => messages.push(e.data);
scale.port.postMessage({ bias: 0.25 });

const boom = new AudioWorkletNode(ctx, 'boom', { numberOfInputs: 0, outputChannelCount: [1] });
assert(boom.numberOfInputs === 0 && boom.numberOfOutputs === 1, 'the counts are the options\'');
let error = null;
boom.onprocessorerror = (e) => { error = e; };

const one = ctx.createConstantSource();
one.offset.value = 0.5;
const merger = ctx.createChannelMerger(2);
one.connect(scale).connect(merger, 0, 0);
boom.connect(merger, 0, 1);
merger.connect(ctx.destination);
one.start();

let rendered = null;
ctx.startRendering().then((b) => { rendered = b; });
assert(waitUntil(() => rendered && error && messages.length >= 2), 'rendered, and the messages and the error came');

const left = rendered.getChannelData(0), right = rendered.getChannelData(1);
let worst = 0;
for (let i = 0; i < LENGTH; i++) {
    const want = 0.5 * (1 + 2 * i / LENGTH) + Math.floor(i / 128) * 128 / LENGTH + 0.25;
    worst = Math.max(worst, Math.abs(left[i] - want), Math.abs(right[i] - (i < 128 ? 1 : 0)));
}
assert(worst < 1e-5, 'every sample is the processors\', worst ' + worst);
assert(messages[0].made === 'a' && messages[0].inputs === 1, 'the constructor got its options');
const at = messages[1];
assert(at.frame === 128 && Math.abs(at.time - 128 / RATE) < 1e-9 && at.rate === RATE, 'the scope\'s clock');
assert(at.gain === 128 && at.offset === 1, 'an a-rate param has 128 values, a k-rate one 1');
assert(error.message.includes('boom'), 'processorerror says what was thrown, got ' + error.message);
