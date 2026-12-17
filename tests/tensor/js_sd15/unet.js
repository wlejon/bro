// Pure-JS SD1.5 / LCM UNet2DConditionModel on bro.tensor.
// Features:
//   - Pre-projected cross-attention KV cache (amortised across all steps)
//   - Persistent pointer-stable scratch & skip pool -> compatible with bro.tensor.captureGraph()
//   - ModelPatcher hook seam: non-destructive runtime LoRA (`Y += (X @ A^T) @ B^T * scale`),
//     ControlNet down/mid residual injection, and CPU offload / deterministic dispose().

const fs = require('fs');
const t = bro.tensor;

function computeSinusoidalEmb(timestep, dim) {
    const half = dim >> 1;
    const out = new Float32Array(dim);
    const logP = Math.log(10000.0);
    for (let i = 0; i < half; i++) {
        const freq = Math.exp(-logP * i / half);
        const a = timestep * freq;
        out[i] = Math.cos(a);
        out[i + half] = Math.sin(a);
    }
    return out;
}

function computeGuidanceScaleEmb(w, dim) {
    const half = dim >> 1;
    const out = new Float32Array(dim);
    const logP = Math.log(10000.0);
    const denom = half > 1 ? (half - 1) : 1;
    for (let i = 0; i < half; i++) {
        const freq = Math.exp(-logP * i / denom);
        const a = w * freq;
        out[i] = Math.sin(a);
        out[i + half] = Math.cos(a);
    }
    return out;
}

/**
 * Lightweight ComfyUI-style ModelPatcher for non-destructive runtime LoRA adapters.
 * Each patch maps a linear target key (e.g. 'down_blocks.0.attentions.0.proj_in')
 * to `{ down: GpuTensor(r, in), up: GpuTensor(out, r), scale: number }`.
 */
export class ModelPatcher {
    constructor() {
        this.loras = new Map(); // targetKey -> Array<{ down, up, scale, tmp }>
    }

    addLora(targetKey, down, up, scale = 1.0) {
        if (!this.loras.has(targetKey)) this.loras.set(targetKey, []);
        this.loras.get(targetKey).push({
            down, up, scale,
            tmp: t.createTensor(1, down.rows, down.dtype(), down.device),
            delta: t.createTensor(1, up.rows, up.dtype(), up.device),
        });
    }

    clear() {
        for (const list of this.loras.values()) {
            for (const p of list) {
                p.tmp.dispose();
                p.delta.dispose();
            }
        }
        this.loras.clear();
    }

    applyLinear(targetKey, x, y, linearFn) {
        const list = this.loras.get(targetKey);
        if (!list || list.length === 0) return;
        for (const p of list) {
            if (p.scale === 0) continue;
            linearFn(p.down, null, x, p.tmp);
            linearFn(p.up, null, p.tmp, p.delta);
            t.axpbyInplace(y, p.delta, 1.0, p.scale);
        }
    }
}

export class UNet2D {
    constructor(modelDir, opts = {}) {
        t.init();
        this.device = opts.device || t.backend;
        this.dtype = opts.dtype || (this.device === 'cpu' ? 'fp32' : 'fp16');
        this.patcher = opts.patcher || new ModelPatcher();

        const uDir = modelDir + '/unet';
        const cfg = JSON.parse(fs.readFileSync(uDir + '/config.json', 'utf-8'));
        this.inChannels = cfg.in_channels || 4;
        this.outChannels = cfg.out_channels || 4;
        this.blockOutChannels = cfg.block_out_channels || [320, 640, 1280, 1280];
        this.layersPerBlock = cfg.layers_per_block || 2;
        this.numHeads = cfg.attention_head_dim || 8; // SD1.5 config uses attention_head_dim as num_heads
        this.crossAttnDim = cfg.cross_attention_dim || 768;
        this.normGroups = cfg.norm_num_groups || 32;
        this.eps = cfg.norm_eps || 1e-5;
        this.timeCondProjDim = cfg.time_cond_proj_dim || 0;
        this.freqDim = this.blockOutChannels[0];
        this.timeEmbedDim = this.freqDim * 4;

        const sf = t.openSafetensors(uDir + '/diffusion_pytorch_model.safetensors');
        const load = (k, r, c) => sf.get(k, { rows: r, cols: c, dtype: this.dtype, device: this.device });

        const loadResnet = (p, cIn, cOut) => {
            const r = {
                cIn, cOut,
                n1g: load(p + 'norm1.weight', cIn, 1),
                n1b: load(p + 'norm1.bias', cIn, 1),
                W1: load(p + 'conv1.weight', cOut, cIn * 9),
                b1: load(p + 'conv1.bias', cOut, 1),
                tembW: load(p + 'time_emb_proj.weight', cOut, this.timeEmbedDim),
                tembB: load(p + 'time_emb_proj.bias', cOut, 1),
                n2g: load(p + 'norm2.weight', cOut, 1),
                n2b: load(p + 'norm2.bias', cOut, 1),
                W2: load(p + 'conv2.weight', cOut, cOut * 9),
                b2: load(p + 'conv2.bias', cOut, 1),
                Ws: null, bs: null,
            };
            if (cIn !== cOut) {
                r.Ws = load(p + 'conv_shortcut.weight', cOut, cIn);
                r.bs = load(p + 'conv_shortcut.bias', cOut, 1);
            }
            return r;
        };

        const loadTransformer = (p, C) => {
            const b = p + 'transformer_blocks.0.';
            const ffInner = 4 * C;
            return {
                key: p.slice(0, -1),
                C,
                numHeads: this.numHeads,
                gnG: load(p + 'norm.weight', C, 1),
                gnB: load(p + 'norm.bias', C, 1),
                piW: load(p + 'proj_in.weight', C, C),
                piB: load(p + 'proj_in.bias', C, 1),
                poW: load(p + 'proj_out.weight', C, C),
                poB: load(p + 'proj_out.bias', C, 1),
                n1g: load(b + 'norm1.weight', C, 1),
                n1b: load(b + 'norm1.bias', C, 1),
                Wq1: load(b + 'attn1.to_q.weight', C, C),
                Wk1: load(b + 'attn1.to_k.weight', C, C),
                Wv1: load(b + 'attn1.to_v.weight', C, C),
                Wo1: load(b + 'attn1.to_out.0.weight', C, C),
                bo1: load(b + 'attn1.to_out.0.bias', C, 1),
                n2g: load(b + 'norm2.weight', C, 1),
                n2b: load(b + 'norm2.bias', C, 1),
                Wq2: load(b + 'attn2.to_q.weight', C, C),
                Wk2: load(b + 'attn2.to_k.weight', C, this.crossAttnDim),
                Wv2: load(b + 'attn2.to_v.weight', C, this.crossAttnDim),
                Wo2: load(b + 'attn2.to_out.0.weight', C, C),
                bo2: load(b + 'attn2.to_out.0.bias', C, 1),
                n3g: load(b + 'norm3.weight', C, 1),
                n3b: load(b + 'norm3.bias', C, 1),
                ff1W: load(b + 'ff.net.0.proj.weight', 2 * ffInner, C),
                ff1B: load(b + 'ff.net.0.proj.bias', 2 * ffInner, 1),
                ff2W: load(b + 'ff.net.2.weight', C, ffInner),
                ff2B: load(b + 'ff.net.2.bias', C, 1),
            };
        };

        this.teL1W = load('time_embedding.linear_1.weight', this.timeEmbedDim, this.freqDim);
        this.teL1B = load('time_embedding.linear_1.bias', this.timeEmbedDim, 1);
        this.teL2W = load('time_embedding.linear_2.weight', this.timeEmbedDim, this.timeEmbedDim);
        this.teL2B = load('time_embedding.linear_2.bias', this.timeEmbedDim, 1);
        if (this.timeCondProjDim > 0) {
            this.teCondW = load('time_embedding.cond_proj.weight', this.freqDim, this.timeCondProjDim);
        }

        const firstC = this.blockOutChannels[0];
        const midC = this.blockOutChannels[this.blockOutChannels.length - 1];
        this.convInW = load('conv_in.weight', firstC, this.inChannels * 9);
        this.convInB = load('conv_in.bias', firstC, 1);

        const nb = this.blockOutChannels.length;
        this.downBlocks = [];
        let cPrev = firstC;
        for (let i = 0; i < nb; i++) {
            const cOut = this.blockOutChannels[i];
            const hasAttn = i < nb - 1;
            const hasDown = i < nb - 1;
            const resnets = [], transformers = [];
            for (let j = 0; j < this.layersPerBlock; j++) {
                resnets.push(loadResnet(`down_blocks.${i}.resnets.${j}.`, cPrev, cOut));
                if (hasAttn) transformers.push(loadTransformer(`down_blocks.${i}.attentions.${j}.`, cOut));
                cPrev = cOut;
            }
            let downW = null, downB = null;
            if (hasDown) {
                downW = load(`down_blocks.${i}.downsamplers.0.conv.weight`, cOut, cOut * 9);
                downB = load(`down_blocks.${i}.downsamplers.0.conv.bias`, cOut, 1);
            }
            this.downBlocks.push({ cOut, hasAttn, hasDown, resnets, transformers, downW, downB });
        }

        this.midRes0 = loadResnet('mid_block.resnets.0.', midC, midC);
        this.midTrans = loadTransformer('mid_block.attentions.0.', midC);
        this.midRes1 = loadResnet('mid_block.resnets.1.', midC, midC);

        // Compute skip channel sizes to load up_blocks accurately
        const skipCs = [firstC];
        for (const d of this.downBlocks) {
            for (let j = 0; j < this.layersPerBlock; j++) skipCs.push(d.cOut);
            if (d.hasDown) skipCs.push(d.cOut);
        }
        this.upBlocks = [];
        let cCur = midC;
        for (let i = 0; i < nb; i++) {
            const cOut = this.blockOutChannels[nb - 1 - i];
            const hasAttn = i > 0;
            const hasUp = i < nb - 1;
            const resnets = [], transformers = [];
            for (let j = 0; j < this.layersPerBlock + 1; j++) {
                const cSkip = skipCs.pop();
                resnets.push(loadResnet(`up_blocks.${i}.resnets.${j}.`, cCur + cSkip, cOut));
                if (hasAttn) transformers.push(loadTransformer(`up_blocks.${i}.attentions.${j}.`, cOut));
                cCur = cOut;
            }
            let upW = null, upB = null;
            if (hasUp) {
                upW = load(`up_blocks.${i}.upsamplers.0.conv.weight`, cOut, cOut * 9);
                upB = load(`up_blocks.${i}.upsamplers.0.conv.bias`, cOut, 1);
            }
            this.upBlocks.push({ cOut, hasAttn, hasUp, resnets, transformers, upW, upB });
        }

        this.normOutG = load('conv_norm_out.weight', firstC, 1);
        this.normOutB = load('conv_norm_out.bias', firstC, 1);
        this.convOutW = load('conv_out.weight', this.outChannels, firstC * 9);
        this.convOutB = load('conv_out.bias', this.outChannels, 1);
        sf.close();

        this._linearFn = (this.dtype === 'fp16' && this.device !== 'cpu')
            ? (W, b, x, y) => t.linearForwardBatchedFp16(W, b, x, y)
            : (W, b, x, y) => t.linearForwardBatched(W, b, x, y);

        this._initScratch();
    }

    _initScratch() {
        const dt = this.dtype, dv = this.device;
        this.s = {
            freqF32: t.createTensor(1, this.freqDim, 'fp32', dv),
            freqEmb: t.createTensor(1, this.freqDim, dt, dv),
            wF32: this.timeCondProjDim > 0 ? t.createTensor(1, this.timeCondProjDim, 'fp32', dv) : null,
            wEmb: this.timeCondProjDim > 0 ? t.createTensor(1, this.timeCondProjDim, dt, dv) : null,
            tembCond: t.createTensor(1, this.freqDim, dt, dv),
            tembA: t.createTensor(1, this.timeEmbedDim, dt, dv),
            tembB: t.createTensor(1, this.timeEmbedDim, dt, dv),
            tembSilu: t.createTensor(1, this.timeEmbedDim, dt, dv),
            tembProj: t.createTensor(1, this.blockOutChannels[this.blockOutChannels.length - 1], dt, dv),
            x: t.createTensor(1, 1, dt, dv),
            y: t.createTensor(1, 1, dt, dv),
            cat: t.createTensor(1, 1, dt, dv),
            gn: t.createTensor(1, 1, dt, dv),
            seq: t.createTensor(1, 1, dt, dv),
            projIn: t.createTensor(1, 1, dt, dv),
            tseq: t.createTensor(1, 1, dt, dv),
            ln: t.createTensor(1, 1, dt, dv),
            attn: t.createTensor(1, 1, dt, dv),
            ffMid: t.createTensor(1, 1, dt, dv),
            ffAct: t.createTensor(1, 1, dt, dv),
            ffOut: t.createTensor(1, 1, dt, dv),
            projOut: t.createTensor(1, 1, dt, dv),
            projNchw: t.createTensor(1, 1, dt, dv),
            skips: [],
        };
        for (let i = 0; i < 12; i++) this.s.skips.push(t.createTensor(1, 1, dt, dv));
    }

    _forEachWeight(fn) {
        const visit = (o) => {
            if (!o) return;
            for (const k of Object.keys(o)) {
                if (o[k] instanceof t.GpuTensor) fn(o, k);
            }
        };
        visit(this);
        visit(this.midRes0); visit(this.midTrans); visit(this.midRes1);
        for (const d of this.downBlocks) {
            visit(d);
            for (const r of d.resnets) visit(r);
            for (const tr of d.transformers) visit(tr);
        }
        for (const u of this.upBlocks) {
            visit(u);
            for (const r of u.resnets) visit(r);
            for (const tr of u.transformers) visit(tr);
        }
    }

    /** Offload weights to CPU RAM ('cpu') or bring back to GPU ('vulkan'/'cuda'). */
    to(targetDevice) {
        if (targetDevice === this.device) return;
        this._forEachWeight((o, k) => {
            const old = o[k];
            o[k] = old.to(targetDevice);
            old.dispose();
        });
        for (const k of Object.keys(this.s)) {
            if (k === 'skips') {
                for (let i = 0; i < this.s.skips.length; i++) {
                    const old = this.s.skips[i];
                    this.s.skips[i] = old.to(targetDevice);
                    old.dispose();
                }
            } else if (this.s[k]) {
                const old = this.s[k];
                this.s[k] = old.to(targetDevice);
                old.dispose();
            }
        }
        this.device = targetDevice;
        this._linearFn = (this.dtype === 'fp16' && this.device !== 'cpu')
            ? (W, b, x, y) => t.linearForwardBatchedFp16(W, b, x, y)
            : (W, b, x, y) => t.linearForwardBatched(W, b, x, y);
    }

    /** Pre-project cross-attention K/V once per conditioning tensor (amortised across all steps). */
    prepareKvCache(ctx) {
        const cache = [];
        const add = (tr) => {
            const K = t.createTensor(ctx.rows, tr.C, this.dtype, this.device);
            const V = t.createTensor(ctx.rows, tr.C, this.dtype, this.device);
            t.flashAttentionProjectKv(ctx, tr.Wk2, null, tr.Wv2, null, K, V);
            cache.push({ K, V });
        };
        for (const d of this.downBlocks) if (d.hasAttn) for (const tr of d.transformers) add(tr);
        add(this.midTrans);
        for (const u of this.upBlocks) if (u.hasAttn) for (const tr of u.transformers) add(tr);
        cache.dispose = () => { for (const e of cache) { e.K.dispose(); e.V.dispose(); } };
        return cache;
    }

    /** Compute timestep (+ optional LCM guidance scale) embedding into persistent scratch before forwardBody. */
    prepareStep(timestep, lcmGuidanceScale = null) {
        const s = this.s;
        s.freqF32.upload(computeSinusoidalEmb(timestep, this.freqDim));
        if (this.dtype !== 'fp32') t.cast(s.freqF32, s.freqEmb, this.dtype);
        else t.copyD2D(s.freqF32, 0, s.freqEmb, 0, s.freqF32.size);

        if (this.timeCondProjDim > 0 && lcmGuidanceScale !== null) {
            s.wF32.upload(computeGuidanceScaleEmb(lcmGuidanceScale * 1000.0, this.timeCondProjDim));
            if (this.dtype !== 'fp32') t.cast(s.wF32, s.wEmb, this.dtype);
            else t.copyD2D(s.wF32, 0, s.wEmb, 0, s.wF32.size);
            this._linearFn(this.teCondW, null, s.wEmb, s.tembCond);
            t.addInplace(s.freqEmb, s.tembCond);
        }
        this._linearFn(this.teL1W, this.teL1B, s.freqEmb, s.tembA);
        t.siluForward(s.tembA, s.tembA);
        this._linearFn(this.teL2W, this.teL2B, s.tembA, s.tembB);
        t.siluForward(s.tembB, s.tembSilu);
    }

    _applyResnet(r, H, W, xBuf, yBuf) {
        const s = this.s;
        this._linearFn(r.tembW, r.tembB, s.tembSilu, s.tembProj);
        t.resblockForward({
            X: xBuf, gamma1: r.n1g, beta1: r.n1b, W1: r.W1, b1: r.b1, t_emb_shift: s.tembProj,
            gamma2: r.n2g, beta2: r.n2b, W2: r.W2, b2: r.b2,
            Wskip: r.Ws, bskip: r.bs,
            N: 1, C_in: r.cIn, C_out: r.cOut, H, W, numGroups: this.normGroups, eps: this.eps,
            Y: yBuf,
        });
    }

    _applyTransformer(tr, kvEntry, H, W, xBuf) {
        const s = this.s;
        const C = tr.C;
        t.groupNormForward(xBuf, tr.gnG, tr.gnB, 1, C, H, W, this.normGroups, 1e-6, s.gn);
        t.nchwToSequence(s.gn, 1, C, H, W, s.seq);
        this._linearFn(tr.piW, tr.piB, s.seq, s.projIn);
        this.patcher.applyLinear(tr.key + '.proj_in', s.seq, s.projIn, this._linearFn);

        if (s.tseq.rows !== s.projIn.rows || s.tseq.cols !== s.projIn.cols) {
            s.tseq.resize(s.projIn.rows, s.projIn.cols, this.dtype);
        }
        t.copyD2D(s.projIn, 0, s.tseq, 0, s.projIn.size);

        // Self-attention
        t.layernormForwardInferenceBatched(s.tseq, tr.n1g, tr.n1b, s.ln, this.eps);
        t.flashAttentionQkvoForward(
            s.ln, null, tr.Wq1, null, tr.Wk1, null, tr.Wv1, null, tr.Wo1, tr.bo1,
            null, tr.numHeads, false, s.attn
        );
        this.patcher.applyLinear(tr.key + '.attn1.to_out', s.ln, s.attn, this._linearFn);
        t.addInplace(s.tseq, s.attn);

        // Cross-attention with pre-projected K/V
        t.layernormForwardInferenceBatched(s.tseq, tr.n2g, tr.n2b, s.ln, this.eps);
        t.flashAttentionQWithKvCachedForward(
            s.ln, kvEntry.K, kvEntry.V, tr.Wq2, null, tr.Wo2, tr.bo2,
            null, tr.numHeads, false, s.attn
        );
        this.patcher.applyLinear(tr.key + '.attn2.to_out', s.ln, s.attn, this._linearFn);
        t.addInplace(s.tseq, s.attn);

        // GEGLU feed-forward (exact erf GELU, matching diffusers SD1.5)
        t.layernormForwardInferenceBatched(s.tseq, tr.n3g, tr.n3b, s.ln, this.eps);
        this._linearFn(tr.ff1W, tr.ff1B, s.ln, s.ffMid);
        t.gegluExactForward(s.ffMid, s.ffAct);
        this._linearFn(tr.ff2W, tr.ff2B, s.ffAct, s.ffOut);
        this.patcher.applyLinear(tr.key + '.ff2', s.ffAct, s.ffOut, this._linearFn);
        t.addInplace(s.tseq, s.ffOut);

        this._linearFn(tr.poW, tr.poB, s.tseq, s.projOut);
        this.patcher.applyLinear(tr.key + '.proj_out', s.tseq, s.projOut, this._linearFn);
        t.sequenceToNchw(s.projOut, 1, C, H, W, s.projNchw);
        t.addInplace(xBuf, s.projNchw);
    }

    /** Run the full UNet body (graph-capturable: zero allocations after 1st warmup at fixed H,W). */
    forwardBody(sample, H, W, kvCache, out, controlResiduals = null) {
        const s = this.s;
        if (s.x.rows !== sample.rows || s.x.cols !== sample.cols) {
            s.x.resize(sample.rows, sample.cols, this.dtype);
        }
        t.copyD2D(sample, 0, s.x, 0, sample.size);

        let cur = s.x, alt = s.y;
        const swap = () => { const tmp = cur; cur = alt; alt = tmp; };
        const firstC = this.blockOutChannels[0];
        let nSkips = 0, xattnIdx = 0;

        const pushSkip = () => {
            const sk = s.skips[nSkips];
            if (sk.rows !== cur.rows || sk.cols !== cur.cols) sk.resize(cur.rows, cur.cols, this.dtype);
            t.copyD2D(cur, 0, sk, 0, cur.size);
            if (controlResiduals && controlResiduals.down && controlResiduals.down[nSkips]) {
                t.addInplace(sk, controlResiduals.down[nSkips]);
            }
            nSkips++;
        };

        t.conv2dForward(cur, this.convInW, this.convInB, 1, this.inChannels, H, W, firstC, 3, 3, 1, 1, 1, 1, 1, 1, 1, alt);
        swap();
        pushSkip();

        let Hc = H, Wc = W;
        for (const d of this.downBlocks) {
            for (let j = 0; j < this.layersPerBlock; j++) {
                this._applyResnet(d.resnets[j], Hc, Wc, cur, alt); swap();
                if (d.hasAttn) this._applyTransformer(d.transformers[j], kvCache[xattnIdx++], Hc, Wc, cur);
                pushSkip();
            }
            if (d.hasDown) {
                t.conv2dForward(cur, d.downW, d.downB, 1, d.cOut, Hc, Wc, d.cOut, 3, 3, 2, 2, 1, 1, 1, 1, 1, alt);
                swap();
                Hc >>= 1; Wc >>= 1;
                pushSkip();
            }
        }

        // Mid block
        this._applyResnet(this.midRes0, Hc, Wc, cur, alt); swap();
        this._applyTransformer(this.midTrans, kvCache[xattnIdx++], Hc, Wc, cur);
        this._applyResnet(this.midRes1, Hc, Wc, cur, alt); swap();
        if (controlResiduals && controlResiduals.mid) t.addInplace(cur, controlResiduals.mid);

        // Up blocks
        for (const u of this.upBlocks) {
            for (let j = 0; j < this.layersPerBlock + 1; j++) {
                const sk = s.skips[--nSkips];
                const cCur = cur.cols / (Hc * Wc);
                const cSkip = sk.cols / (Hc * Wc);
                t.concatNchwChannels([cur, sk], 1, Hc, Wc, [cCur, cSkip], s.cat);
                if (cur.rows !== s.cat.rows || cur.cols !== s.cat.cols) cur.resize(s.cat.rows, s.cat.cols, this.dtype);
                t.copyD2D(s.cat, 0, cur, 0, s.cat.size);
                this._applyResnet(u.resnets[j], Hc, Wc, cur, alt); swap();
                if (u.hasAttn) this._applyTransformer(u.transformers[j], kvCache[xattnIdx++], Hc, Wc, cur);
            }
            if (u.hasUp) {
                t.upsampleNearest2xForward(cur, 1, u.cOut, Hc, Wc, alt);
                Hc <<= 1; Wc <<= 1;
                t.conv2dForward(alt, u.upW, u.upB, 1, u.cOut, Hc, Wc, u.cOut, 3, 3, 1, 1, 1, 1, 1, 1, 1, cur);
            }
        }

        t.groupNormForward(cur, this.normOutG, this.normOutB, 1, firstC, Hc, Wc, this.normGroups, this.eps, alt);
        t.siluForward(alt, alt);
        t.conv2dForward(alt, this.convOutW, this.convOutB, 1, firstC, Hc, Wc, this.outChannels, 3, 3, 1, 1, 1, 1, 1, 1, 1, out);
    }

    forward(sample, H, W, timestep, kvCache, out, lcmGuidanceScale = null, controlResiduals = null) {
        this.prepareStep(timestep, lcmGuidanceScale);
        this.forwardBody(sample, H, W, kvCache, out, controlResiduals);
    }

    dispose() {
        this.patcher.clear();
        this._forEachWeight((o, k) => { o[k].dispose(); o[k] = null; });
        for (const k of Object.keys(this.s)) {
            if (k === 'skips') {
                for (let i = 0; i < this.s.skips.length; i++) { this.s.skips[i].dispose(); }
                this.s.skips.length = 0;
            } else if (this.s[k]) {
                this.s[k].dispose();
                this.s[k] = null;
            }
        }
    }
}
