// Pure-JS diffusion schedulers & samplers on bro.tensor (LCM, DDIM, Euler, DPM++ 2M Karras).
// ComfyUI-compatible schedule math with zero C++ scheduler dependency.

const t = bro.tensor;

function buildScaledLinearAlphasCumprod(numTrain = 1000, betaStart = 0.00085, betaEnd = 0.012) {
    const out = new Float32Array(numTrain);
    const s0 = Math.sqrt(betaStart), s1 = Math.sqrt(betaEnd);
    let cp = 1.0;
    for (let i = 0; i < numTrain; i++) {
        const u = numTrain > 1 ? i / (numTrain - 1) : 0;
        const s = s0 + (s1 - s0) * u;
        cp *= (1.0 - s * s);
        out[i] = cp;
    }
    return out;
}

export class LCMScheduler {
    constructor(cfg = {}) {
        this.numTrain = cfg.num_train_timesteps || 1000;
        this.origSteps = cfg.original_inference_steps || 50;
        this.timestepScaling = cfg.timestep_scaling || 10.0;
        this.setAlphaToOne = cfg.set_alpha_to_one !== false;
        this.alphasCumprod = buildScaledLinearAlphasCumprod(
            this.numTrain, cfg.beta_start || 0.00085, cfg.beta_end || 0.012
        );
        this.finalAlphaCumprod = this.setAlphaToOne ? 1.0 : this.alphasCumprod[0];
        this.timesteps = [];
    }

    setTimesteps(steps) {
        const k = Math.floor(this.numTrain / this.origSteps);
        const K = this.origSteps;
        this.timesteps = [];
        for (let i = 0; i < steps; i++) {
            const j = Math.floor((i * K) / steps);
            this.timesteps.push((K - j) * k - 1);
        }
        return this.timesteps;
    }

    /**
     * Exact parity with diffusers' LCMScheduler & brodiffusion::scheduler::LCM:
     *   x0 = (sample - sqrt(1-a_t)*eps) / sqrt(a_t)
     *   denoised = c_skip*sample + c_out*x0
     *   if not final: sample = sqrt(a_prev)*denoised + sqrt(1-a_prev)*noise
     *   else:         sample = denoised
     */
    step(noisePred, stepIndex, sample, noiseOrNull) {
        const N = this.numTrain;
        const ts = this.timesteps[stepIndex];
        const tc = Math.max(0, Math.min(N - 1, ts));
        const isFinal = (stepIndex + 1) >= this.timesteps.length;
        const alphaT = this.alphasCumprod[tc];
        const alphaPrev = isFinal
            ? this.finalAlphaCumprod
            : this.alphasCumprod[Math.max(0, Math.min(N - 1, this.timesteps[stepIndex + 1]))];

        const sqrtAt = Math.sqrt(alphaT);
        const sqrt1mAt = Math.sqrt(1.0 - alphaT);
        const sqrtAtPrev = Math.sqrt(alphaPrev);
        const sqrt1mAtPrev = Math.sqrt(1.0 - alphaPrev);

        const scaledT = ts * this.timestepScaling;
        const sigma2 = 0.25; // kSigmaData^2 = 0.5^2
        const denom = scaledT * scaledT + sigma2;
        const cSkip = sigma2 / denom;
        const cOut = scaledT / Math.sqrt(denom);

        // denoised = (cSkip + cOut/sqrtAt)*sample + (-cOut*sqrt1mAt/sqrtAt)*noisePred
        const aSample = cSkip + cOut / sqrtAt;
        const bNoise = -(cOut * sqrt1mAt) / sqrtAt;

        if (!isFinal) {
            t.axpbyInplace(sample, noisePred, aSample * sqrtAtPrev, bNoise * sqrtAtPrev);
            if (noiseOrNull) {
                t.axpbyInplace(sample, noiseOrNull, 1.0, sqrt1mAtPrev);
            }
        } else {
            t.axpbyInplace(sample, noisePred, aSample, bNoise);
        }
    }
}

export class DDIMScheduler {
    constructor(cfg = {}) {
        this.numTrain = cfg.num_train_timesteps || 1000;
        this.alphasCumprod = buildScaledLinearAlphasCumprod(
            this.numTrain, cfg.beta_start || 0.00085, cfg.beta_end || 0.012
        );
        this.timesteps = [];
    }

    setTimesteps(steps) {
        const ratio = Math.floor(this.numTrain / steps);
        this.timesteps = [];
        for (let i = steps - 1; i >= 0; i--) this.timesteps.push(i * ratio);
        return this.timesteps;
    }

    step(noisePred, stepIndex, sample, out) {
        const ts = this.timesteps[stepIndex];
        const alphaT = this.alphasCumprod[Math.max(0, Math.min(this.numTrain - 1, ts))];
        const isFinal = stepIndex + 1 >= this.timesteps.length;
        const alphaPrev = isFinal ? 1.0 : this.alphasCumprod[Math.max(0, Math.min(this.numTrain - 1, this.timesteps[stepIndex + 1]))];
        t.ddimStep(sample, noisePred, alphaT, alphaPrev, 0.0, out);
    }
}

export class DPMpp2MKarrasScheduler {
    constructor(cfg = {}) {
        this.numTrain = cfg.num_train_timesteps || 1000;
        this.alphasCumprod = buildScaledLinearAlphasCumprod(
            this.numTrain, cfg.beta_start || 0.00085, cfg.beta_end || 0.012
        );
        this.sigmas = [];
        this.timesteps = [];
        this._prevX0 = null;
    }

    setTimesteps(steps, rho = 7.0) {
        const sigMin = Math.sqrt((1 - this.alphasCumprod[0]) / this.alphasCumprod[0]);
        const sigMax = Math.sqrt((1 - this.alphasCumprod[this.numTrain - 1]) / this.alphasCumprod[this.numTrain - 1]);
        const minInv = Math.pow(sigMin, 1 / rho);
        const maxInv = Math.pow(sigMax, 1 / rho);
        this.sigmas = [];
        this.timesteps = [];
        for (let i = 0; i < steps; i++) {
            const ramp = steps > 1 ? i / (steps - 1) : 0;
            const sig = Math.pow(maxInv + ramp * (minInv - maxInv), rho);
            this.sigmas.push(sig);
            const alpha = 1 / (1 + sig * sig);
            // Nearest training timestep
            let best = 0, bestDiff = Infinity;
            for (let k = 0; k < this.numTrain; k++) {
                const d = Math.abs(this.alphasCumprod[k] - alpha);
                if (d < bestDiff) { bestDiff = d; best = k; }
            }
            this.timesteps.push(best);
        }
        this.sigmas.push(0.0);
        if (this._prevX0) { this._prevX0.dispose(); this._prevX0 = null; }
        return this.timesteps;
    }

    step(epsPred, stepIndex, sample, out) {
        const sT = this.sigmas[stepIndex];
        const sNext = this.sigmas[stepIndex + 1];
        // Convert eps -> denoised x0 = sample - sT * eps (in sigma-scaled k-diffusion space)
        if (stepIndex === 0 || sNext === 0.0 || !this._prevX0) {
            t.eulerStep(sample, epsPred, sT, sNext, out);
            if (!this._prevX0) this._prevX0 = sample.clone();
            else t.copyD2D(sample, 0, this._prevX0, 0, sample.size);
            t.axpbyInplace(this._prevX0, epsPred, 1.0, -sT);
            return;
        }
        const sPrev = this.sigmas[stepIndex - 1];
        const tT = -Math.log(sT), tNext = -Math.log(sNext), tPrev = -Math.log(sPrev);
        const h = tNext - tT, hLast = tT - tPrev;
        const r = hLast / h;
        const cXt = sNext / sT;
        const eNegH = Math.exp(-h);
        const oneMinus = 1.0 - eNegH;
        const cX0t = oneMinus * (1.0 + 1.0 / (2.0 * r));
        const cX0prev = -oneMinus / (2.0 * r);
        const x0Out = t.createTensor(sample.rows, sample.cols, sample.dtype, sample.device);
        t.dpmpp2mStep(sample, epsPred, this._prevX0, sT, cXt, cX0t, cX0prev, out, x0Out);
        this._prevX0.dispose();
        this._prevX0 = x0Out;
    }

    dispose() {
        if (this._prevX0) { this._prevX0.dispose(); this._prevX0 = null; }
    }
}
