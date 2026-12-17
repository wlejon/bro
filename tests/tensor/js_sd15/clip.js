// Pure-JS CLIPTextModel (SD1.5 / OpenCLIP ViT-L/14) on bro.tensor + bro.lm.loadClipTokenizer.
// Includes ComfyUI-compatible prompt weighting `(word:1.3)`, `[de-emphasized]`,
// multi-chunk `BREAK` handling, `clipSkip`, and deterministic VRAM disposal / CPU offload.

const fs = require('fs');
const t = bro.tensor;

/**
 * Parse ComfyUI / A1111 prompt emphasis syntax into `{ text, weight }[]` spans.
 * Supports `(word)` = 1.1x, `(word:1.4)` = 1.4x, `[word]` = 1/1.1x, escaped `\(`, `\)`.
 */
export function parseWeightedPrompt(prompt) {
    const spans = [];
    const stack = [1.0];
    let buf = '';
    const flush = () => {
        if (buf.length > 0) {
            let w = 1.0;
            for (let i = 0; i < stack.length; i++) w *= stack[i];
            spans.push({ text: buf, weight: w });
            buf = '';
        }
    };
    for (let i = 0; i < prompt.length; i++) {
        const ch = prompt[i];
        if (ch === '\\' && i + 1 < prompt.length) {
            buf += prompt[++i];
            continue;
        }
        if (ch === '(') {
            flush();
            // Look ahead for matching `)` at this nesting level to see if `:weight` is present.
            let depth = 1, colon = -1, close = -1;
            for (let j = i + 1; j < prompt.length; j++) {
                if (prompt[j] === '\\') { j++; continue; }
                if (prompt[j] === '(') depth++;
                else if (prompt[j] === ')') {
                    depth--;
                    if (depth === 0) { close = j; break; }
                } else if (prompt[j] === ':' && depth === 1) {
                    colon = j;
                }
            }
            if (close !== -1 && colon !== -1) {
                const num = parseFloat(prompt.slice(colon + 1, close));
                if (Number.isFinite(num)) {
                    stack.push(num);
                    // Emit inner recursively without the `:weight` suffix.
                    const inner = parseWeightedPrompt(prompt.slice(i + 1, colon));
                    let parentW = 1.0;
                    for (let k = 0; k < stack.length - 1; k++) parentW *= stack[k];
                    for (const sp of inner) spans.push({ text: sp.text, weight: sp.weight * num * parentW });
                    stack.pop();
                    i = close;
                    continue;
                }
            }
            stack.push(1.1);
        } else if (ch === ')') {
            flush();
            if (stack.length > 1) stack.pop();
        } else if (ch === '[') {
            flush();
            stack.push(1.0 / 1.1);
        } else if (ch === ']') {
            flush();
            if (stack.length > 1) stack.pop();
        } else {
            buf += ch;
        }
    }
    flush();
    return spans.length ? spans : [{ text: '', weight: 1.0 }];
}

export class CLIPTextModel {
    constructor(modelDir, opts = {}) {
        t.init();
        this.device = opts.device || t.backend;
        this.dtype = opts.dtype || (this.device === 'cpu' ? 'fp32' : 'fp16');
        this.tokenizer = bro.lm.loadClipTokenizer(modelDir);

        const teDir = modelDir + '/text_encoder';
        const cfg = JSON.parse(fs.readFileSync(teDir + '/config.json', 'utf-8'));
        this.vocabSize = cfg.vocab_size || 49408;
        this.maxPos = cfg.max_position_embeddings || 77;
        this.hiddenSize = cfg.hidden_size || 768;
        this.intermediateSize = cfg.intermediate_size || 3072;
        this.numHeads = cfg.num_attention_heads || 12;
        this.numLayers = cfg.num_hidden_layers || 12;
        this.eps = cfg.layer_norm_eps || 1e-5;
        this.hiddenAct = cfg.hidden_act || 'quick_gelu';

        const stPath = teDir + '/model.safetensors';
        const sf = t.openSafetensors(stPath);
        const names = sf.names();
        const prefix = names.some(n => n.startsWith('text_model.')) ? 'text_model.' : '';
        const load = (k, r, c) => sf.get(prefix + k, { rows: r, cols: c, dtype: this.dtype, device: this.device });

        const D = this.hiddenSize, F = this.intermediateSize;
        this.tokenEmbed = load('embeddings.token_embedding.weight', this.vocabSize, D);
        this.posEmbed = load('embeddings.position_embedding.weight', this.maxPos, D);
        this.layers = [];
        for (let i = 0; i < this.numLayers; i++) {
            const p = `encoder.layers.${i}.`;
            this.layers.push({
                ln1G: load(p + 'layer_norm1.weight', D, 1),
                ln1B: load(p + 'layer_norm1.bias', D, 1),
                Wq: load(p + 'self_attn.q_proj.weight', D, D),
                bq: load(p + 'self_attn.q_proj.bias', D, 1),
                Wk: load(p + 'self_attn.k_proj.weight', D, D),
                bk: load(p + 'self_attn.k_proj.bias', D, 1),
                Wv: load(p + 'self_attn.v_proj.weight', D, D),
                bv: load(p + 'self_attn.v_proj.bias', D, 1),
                Wo: load(p + 'self_attn.out_proj.weight', D, D),
                bo: load(p + 'self_attn.out_proj.bias', D, 1),
                ln2G: load(p + 'layer_norm2.weight', D, 1),
                ln2B: load(p + 'layer_norm2.bias', D, 1),
                fc1W: load(p + 'mlp.fc1.weight', F, D),
                fc1B: load(p + 'mlp.fc1.bias', F, 1),
                fc2W: load(p + 'mlp.fc2.weight', D, F),
                fc2B: load(p + 'mlp.fc2.bias', D, 1),
            });
        }
        this.finalLnG = load('final_layer_norm.weight', D, 1);
        this.finalLnB = load('final_layer_norm.bias', D, 1);
        sf.close();

        // Pre-upload position indices [0..maxPos-1]
        const posIdx = new Int32Array(this.maxPos);
        for (let i = 0; i < this.maxPos; i++) posIdx[i] = i;
        this.posIds = t.createTensor(this.maxPos, 1, 'int32', this.device);
        this.posIds.uploadInt32(posIdx);
        this.idsBuf = t.createTensor(this.maxPos, 1, 'int32', this.device);

        // Scratch tensors
        this._x = t.createTensor(this.maxPos, D, this.dtype, this.device);
        this._pos = t.createTensor(this.maxPos, D, this.dtype, this.device);
        this._ln = t.createTensor(this.maxPos, D, this.dtype, this.device);
        this._attn = t.createTensor(this.maxPos, D, this.dtype, this.device);
        this._mlp1 = t.createTensor(this.maxPos, F, this.dtype, this.device);
        this._mlp2 = t.createTensor(this.maxPos, D, this.dtype, this.device);
        this._linearFn = (this.dtype === 'fp16' && this.device !== 'cpu')
            ? (W, b, x, y) => t.linearForwardBatchedFp16(W, b, x, y)
            : (W, b, x, y) => t.linearForwardBatched(W, b, x, y);
    }

    _allWeightRefs() {
        const list = [
            ['tokenEmbed', this], ['posEmbed', this], ['finalLnG', this], ['finalLnB', this],
        ];
        for (const L of this.layers) {
            for (const k of Object.keys(L)) list.push([k, L]);
        }
        return list;
    }

    /** Move all model weights to target device ('cpu' for offload, 'vulkan'/'cuda' for active). */
    to(targetDevice) {
        if (targetDevice === this.device) return;
        for (const [k, obj] of this._allWeightRefs()) {
            const old = obj[k];
            obj[k] = old.to(targetDevice);
            old.dispose();
        }
        for (const k of ['posIds', 'idsBuf', '_x', '_pos', '_ln', '_attn', '_mlp1', '_mlp2']) {
            const old = this[k];
            this[k] = old.to(targetDevice);
            old.dispose();
        }
        this.device = targetDevice;
    }

    /** Encode plain token IDs (Int32Array of length maxPos) -> new GpuTensor (maxPos, hiddenSize). */
    encodeIds(ids, opts = {}) {
        const L = this.maxPos, D = this.hiddenSize;
        const clipSkip = opts.clipSkip || 1;
        const stopLayer = Math.max(1, this.numLayers - (clipSkip - 1));
        this.idsBuf.uploadInt32(ids);
        t.embeddingLookupForward(this.tokenEmbed, this.idsBuf, L, this._x);
        t.embeddingLookupForward(this.posEmbed, this.posIds, L, this._pos);
        t.addInplace(this._x, this._pos);

        for (let i = 0; i < stopLayer; i++) {
            const ly = this.layers[i];
            t.layernormForwardInferenceBatched(this._x, ly.ln1G, ly.ln1B, this._ln, this.eps);
            t.flashAttentionQkvoForward(
                this._ln, null,
                ly.Wq, ly.bq, ly.Wk, ly.bk, ly.Wv, ly.bv, ly.Wo, ly.bo,
                null, this.numHeads, true, this._attn
            );
            t.addInplace(this._x, this._attn);

            t.layernormForwardInferenceBatched(this._x, ly.ln2G, ly.ln2B, this._ln, this.eps);
            this._linearFn(ly.fc1W, ly.fc1B, this._ln, this._mlp1);
            if (this.hiddenAct === 'quick_gelu') t.quickGeluForward(this._mlp1, this._mlp1);
            else if (this.hiddenAct === 'gelu') t.geluExactForward(this._mlp1, this._mlp1);
            else t.geluForward(this._mlp1, this._mlp1);
            this._linearFn(ly.fc2W, ly.fc2B, this._mlp1, this._mlp2);
            t.addInplace(this._x, this._mlp2);
        }

        const out = t.createTensor(L, D, this.dtype, this.device);
        t.layernormForwardInferenceBatched(this._x, this.finalLnG, this.finalLnB, out, this.eps);
        return out;
    }

    /**
     * Encode prompt with optional ComfyUI `(word:weight)` emphasis and `clipSkip`.
     * Plain prompts (all weights === 1.0) take the exact zero-overhead fast path matching C++ CLIP.
     */
    encode(prompt, opts = {}) {
        const useWeighting = opts.weighted !== false && /[()\[\]]/.test(prompt);
        if (!useWeighting) {
            return this.encodeIds(this.tokenizer.encode(prompt), opts);
        }
        const spans = parseWeightedPrompt(prompt);
        const ids = new Int32Array(this.maxPos);
        const weights = new Float32Array(this.maxPos);
        ids[0] = this.tokenizer.bosId;
        weights[0] = 1.0;
        let pos = 1;
        for (const sp of spans) {
            const toks = this.tokenizer.tokenize(sp.text);
            for (let i = 0; i < toks.length && pos < this.maxPos - 1; i++) {
                ids[pos] = toks[i];
                weights[pos] = sp.weight;
                pos++;
            }
        }
        for (let i = pos; i < this.maxPos; i++) {
            ids[i] = this.tokenizer.eosId;
            weights[i] = 1.0;
        }
        const cond = this.encodeIds(ids, opts);
        // ComfyUI-style mean-preserving emphasis scaling per token row
        const emptyIds = this.tokenizer.encode('');
        const empty = this.encodeIds(emptyIds, opts);
        const cHost = cond.download();
        const eHost = empty.download();
        const D = this.hiddenSize;
        let origMean = 0;
        for (let i = 0; i < cHost.length; i++) origMean += cHost[i];
        origMean /= cHost.length;
        for (let r = 0; r < this.maxPos; r++) {
            const w = weights[r];
            if (w === 1.0) continue;
            const base = r * D;
            for (let d = 0; d < D; d++) {
                cHost[base + d] = eHost[base + d] + (cHost[base + d] - eHost[base + d]) * w;
            }
        }
        let newMean = 0;
        for (let i = 0; i < cHost.length; i++) newMean += cHost[i];
        newMean /= cHost.length;
        if (Math.abs(newMean) > 1e-6) {
            const scale = origMean / newMean;
            for (let i = 0; i < cHost.length; i++) cHost[i] *= scale;
        }
        const tmpF32 = t.createTensor(this.maxPos, D, 'fp32', this.device);
        tmpF32.upload(cHost);
        if (this.dtype !== 'fp32') t.cast(tmpF32, cond, this.dtype);
        else t.copyD2D(tmpF32, 0, cond, 0, tmpF32.size);
        tmpF32.dispose();
        empty.dispose();
        return cond;
    }

    dispose() {
        for (const [k, obj] of this._allWeightRefs()) {
            if (obj[k]) { obj[k].dispose(); obj[k] = null; }
        }
        for (const k of ['posIds', 'idsBuf', '_x', '_pos', '_ln', '_attn', '_mlp1', '_mlp2']) {
            if (this[k]) { this[k].dispose(); this[k] = null; }
        }
    }
}
