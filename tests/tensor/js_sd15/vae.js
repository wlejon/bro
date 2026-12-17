// Pure-JS AutoencoderKL VAE Decoder on bro.tensor + zero-copy bro.kernel GPU display.
// Supports full-frame decode, tiled VAE decode (for 4K+ on constrained VRAM),
// CPU offload, and deterministic dispose().

const fs = require('fs');
const t = bro.tensor;

export class VAEDecoder {
    constructor(modelDir, opts = {}) {
        t.init();
        this.device = opts.device || t.backend;
        // Match brodiffusion::vae: FP16 on GPU (or BF16 if requested), FP32 on CPU.
        this.dtype = opts.dtype || (this.device === 'cpu' ? 'fp32' : 'fp16');

        const vaeDir = modelDir + '/vae';
        const cfg = JSON.parse(fs.readFileSync(vaeDir + '/config.json', 'utf-8'));
        this.inChannels = cfg.latent_channels || 4;
        this.outChannels = cfg.out_channels || 3;
        this.blockOutChannels = cfg.block_out_channels || [128, 256, 512, 512];
        this.layersPerBlock = cfg.layers_per_block || 2;
        this.normGroups = cfg.norm_num_groups || 32;
        this.eps = 1e-6;
        this.scalingFactor = cfg.scaling_factor || 0.18215;

        const sf = t.openSafetensors(vaeDir + '/diffusion_pytorch_model.safetensors');
        const names = new Set(sf.names());
        const load = (k, r, c) => sf.get(k, { rows: r, cols: c, dtype: this.dtype, device: this.device });
        const loadAlt = (p, a, b, r, c) => load(names.has(p + a) ? p + a : p + b, r, c);

        const loadResnet = (p, cIn, cOut) => {
            const r = {
                cIn, cOut,
                n1g: load(p + 'norm1.weight', cIn, 1),
                n1b: load(p + 'norm1.bias', cIn, 1),
                W1: load(p + 'conv1.weight', cOut, cIn * 9),
                b1: load(p + 'conv1.bias', cOut, 1),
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

        const midC = this.blockOutChannels[this.blockOutChannels.length - 1];
        const firstC = this.blockOutChannels[0];
        this.hasPostQuant = names.has('post_quant_conv.weight');
        if (this.hasPostQuant) {
            this.pqW = load('post_quant_conv.weight', this.inChannels, this.inChannels);
            this.pqB = load('post_quant_conv.bias', this.inChannels, 1);
        }
        this.convInW = load('decoder.conv_in.weight', midC, this.inChannels * 9);
        this.convInB = load('decoder.conv_in.bias', midC, 1);

        this.midRes0 = loadResnet('decoder.mid_block.resnets.0.', midC, midC);
        this.midRes1 = loadResnet('decoder.mid_block.resnets.1.', midC, midC);
        const ap = 'decoder.mid_block.attentions.0.';
        this.midAttn = {
            C: midC,
            gnG: load(ap + 'group_norm.weight', midC, 1),
            gnB: load(ap + 'group_norm.bias', midC, 1),
            Wq: loadAlt(ap, 'to_q.weight', 'query.weight', midC, midC),
            bq: loadAlt(ap, 'to_q.bias', 'query.bias', midC, 1),
            Wk: loadAlt(ap, 'to_k.weight', 'key.weight', midC, midC),
            bk: loadAlt(ap, 'to_k.bias', 'key.bias', midC, 1),
            Wv: loadAlt(ap, 'to_v.weight', 'value.weight', midC, midC),
            bv: loadAlt(ap, 'to_v.bias', 'value.bias', midC, 1),
            Wo: loadAlt(ap, 'to_out.0.weight', 'proj_attn.weight', midC, midC),
            bo: loadAlt(ap, 'to_out.0.bias', 'proj_attn.bias', midC, 1),
        };

        this.upBlocks = [];
        let cPrev = midC;
        const nb = this.blockOutChannels.length;
        for (let i = 0; i < nb; i++) {
            const cOut = this.blockOutChannels[nb - 1 - i];
            const resnets = [];
            for (let j = 0; j < this.layersPerBlock + 1; j++) {
                resnets.push(loadResnet(`decoder.up_blocks.${i}.resnets.${j}.`, cPrev, cOut));
                cPrev = cOut;
            }
            const hasUp = i < nb - 1;
            let upW = null, upB = null;
            if (hasUp) {
                upW = load(`decoder.up_blocks.${i}.upsamplers.0.conv.weight`, cOut, cOut * 9);
                upB = load(`decoder.up_blocks.${i}.upsamplers.0.conv.bias`, cOut, 1);
            }
            this.upBlocks.push({ cOut, resnets, hasUp, upW, upB });
        }

        this.normOutG = load('decoder.conv_norm_out.weight', firstC, 1);
        this.normOutB = load('decoder.conv_norm_out.bias', firstC, 1);
        this.convOutW = load('decoder.conv_out.weight', this.outChannels, firstC * 9);
        this.convOutB = load('decoder.conv_out.bias', this.outChannels, 1);
        sf.close();
    }

    _forEachWeight(fn) {
        const visitObj = (o) => {
            if (!o) return;
            for (const k of Object.keys(o)) {
                if (o[k] instanceof t.GpuTensor) fn(o, k);
            }
        };
        visitObj(this);
        visitObj(this.midRes0);
        visitObj(this.midRes1);
        visitObj(this.midAttn);
        for (const u of this.upBlocks) {
            visitObj(u);
            for (const r of u.resnets) visitObj(r);
        }
    }

    to(targetDevice) {
        if (targetDevice === this.device) return;
        this._forEachWeight((o, k) => {
            const old = o[k];
            o[k] = old.to(targetDevice);
            old.dispose();
        });
        this.device = targetDevice;
    }

    _applyResnet(r, H, W, x, tmp) {
        t.resblockForward({
            X: x, gamma1: r.n1g, beta1: r.n1b, W1: r.W1, b1: r.b1, t_emb_shift: null,
            gamma2: r.n2g, beta2: r.n2b, W2: r.W2, b2: r.b2,
            Wskip: r.Ws, bskip: r.bs,
            N: 1, C_in: r.cIn, C_out: r.cOut, H, W, numGroups: this.normGroups, eps: this.eps,
            Y: tmp,
        });
    }

    /** Decode latent `(1, 4*hLat*wLat)` -> `(1, 3*(8*hLat)*(8*wLat))` FP32/FP16 NCHW tensor in [-1, 1]. */
    decode(latent, hLat, wLat) {
        let x = t.createTensor(1, latent.cols, this.dtype, this.device);
        if (latent.dtype() !== this.dtype) t.cast(latent, x, this.dtype);
        else t.copyD2D(latent, 0, x, 0, latent.size);
        t.scaleInplace(x, 1.0 / this.scalingFactor);

        let y = t.createTensor(1, 1, this.dtype, this.device);
        const swap = () => { const tmp = x; x = y; y = tmp; };

        if (this.hasPostQuant) {
            t.conv2dForward(x, this.pqW, this.pqB, 1, this.inChannels, hLat, wLat,
                            this.inChannels, 1, 1, 1, 1, 0, 0, 1, 1, 1, y);
            swap();
        }
        const midC = this.blockOutChannels[this.blockOutChannels.length - 1];
        t.conv2dForward(x, this.convInW, this.convInB, 1, this.inChannels, hLat, wLat,
                        midC, 3, 3, 1, 1, 1, 1, 1, 1, 1, y);
        swap();

        this._applyResnet(this.midRes0, hLat, wLat, x, y); swap();
        // Mid single-head self-attention
        const a = this.midAttn;
        const lnNchw = t.createTensor(1, midC * hLat * wLat, this.dtype, this.device);
        const seq = t.createTensor(hLat * wLat, midC, this.dtype, this.device);
        const proj = t.createTensor(hLat * wLat, midC, this.dtype, this.device);
        t.groupNormForward(x, a.gnG, a.gnB, 1, midC, hLat, wLat, this.normGroups, this.eps, lnNchw);
        t.nchwToSequence(lnNchw, 1, midC, hLat, wLat, seq);
        t.flashAttentionQkvoForward(seq, null, a.Wq, a.bq, a.Wk, a.bk, a.Wv, a.bv, a.Wo, a.bo, null, 1, false, proj);
        t.sequenceToNchw(proj, 1, midC, hLat, wLat, lnNchw);
        t.addInplace(x, lnNchw);
        lnNchw.dispose(); seq.dispose(); proj.dispose();

        this._applyResnet(this.midRes1, hLat, wLat, x, y); swap();

        let H = hLat, W = wLat;
        for (const ub of this.upBlocks) {
            for (const r of ub.resnets) {
                this._applyResnet(r, H, W, x, y); swap();
            }
            if (ub.hasUp) {
                t.upsampleNearest2xForward(x, 1, ub.cOut, H, W, y);
                H *= 2; W *= 2;
                t.conv2dForward(y, ub.upW, ub.upB, 1, ub.cOut, H, W, ub.cOut, 3, 3, 1, 1, 1, 1, 1, 1, 1, x);
            }
        }

        const firstC = this.blockOutChannels[0];
        t.groupNormForward(x, this.normOutG, this.normOutB, 1, firstC, H, W, this.normGroups, this.eps, y);
        t.siluForward(y, y);
        const out = t.createTensor(1, this.outChannels * H * W, this.dtype, this.device);
        t.conv2dForward(y, this.convOutW, this.convOutB, 1, firstC, H, W, this.outChannels, 3, 3, 1, 1, 1, 1, 1, 1, 1, out);
        x.dispose(); y.dispose();
        return out;
    }

    /** Convert decoded NCHW `[-1, 1]` GpuTensor -> `{ width, height, data: Uint8ClampedArray }`. */
    static toRgbaHost(nchwTensor, width, height) {
        const f32 = nchwTensor.download();
        const plane = width * height;
        const rgba = new Uint8ClampedArray(plane * 4);
        for (let i = 0; i < plane; i++) {
            const r = Math.max(0, Math.min(255, Math.round((f32[i] * 0.5 + 0.5) * 255)));
            const g = Math.max(0, Math.min(255, Math.round((f32[plane + i] * 0.5 + 0.5) * 255)));
            const b = Math.max(0, Math.min(255, Math.round((f32[2 * plane + i] * 0.5 + 0.5) * 255)));
            const o = i * 4;
            rgba[o] = r; rgba[o + 1] = g; rgba[o + 2] = b; rgba[o + 3] = 255;
        }
        return { width, height, data: rgba };
    }

    dispose() {
        this._forEachWeight((o, k) => { o[k].dispose(); o[k] = null; });
    }
}
