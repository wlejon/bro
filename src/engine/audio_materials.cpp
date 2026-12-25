#include "engine/audio_materials.h"

#include "util/log.h"
#include <broaudio/ear/ear.h>

#include <algorithm>
#include <cmath>
#include <complex>

namespace bro::engine {

namespace {

// Archetype 0: Modal (steel, wood, plastic, bells) — 8 inharmonic modes excited
// by impact, stick-slip scrape impulses, rolling surface bumps, and splintering fracture.
const char* kModalBodyGraphJson = R"({
    "nodes": {
        "imp": { "type": "excite", "channel": "impact",   "attack": 0.0004, "decay": 0.0035 },
        "sl":  { "type": "excite", "channel": "slide",    "attack": 0.014,  "decay": 0.05 },
        "rl":  { "type": "excite", "channel": "roll",     "attack": 0.022,  "decay": 0.08 },
        "fr":  { "type": "excite", "channel": "fracture", "attack": 0.0003, "decay": 0.09 },
        "nw":  { "type": "noise", "color": "white" },
        "np":  { "type": "noise", "color": "pink" },
        "impBurst": { "type": "mul", "a": "nw", "b": "imp" },
        "impLp":    { "type": "filter", "mode": "lowpass", "input": "impBurst", "cutoff": 3000, "q": 0.85 },
        "impMix":   { "type": "mix", "inputs": [
            { "node": "impLp", "weight": 0.85 },
            { "node": "imp",   "weight": 0.35 }
        ] },
        "impShp":   { "type": "shaper", "mode": "tanh", "input": "impMix", "drive": 1.35 },
        "hit":      { "type": "excite", "channel": "impact", "attack": 0.00002, "decay": 0.0002 },
        "hitLp":    { "type": "filter", "mode": "lowpass", "input": "hit", "cutoff": 3000, "q": 0.85 },
        "slImp":    { "type": "impulses", "shape": "decay", "rate": 85, "jitter": 0.85, "length": 0.0035, "ampJitter": 0.75 },
        "slGate":   { "type": "mul", "a": "sl", "b": "slImp" },
        "rlImp":    { "type": "impulses", "shape": "hann",  "rate": 46, "jitter": 0.85, "length": 0.018,  "ampJitter": 0.72 },
        "rlGate":   { "type": "mul", "a": "rl", "b": "rlImp" },
        "frImp":    { "type": "impulses", "shape": "decay", "rate": 105, "jitter": 0.90, "length": 0.0032, "ampJitter": 0.82 },
        "frGate":   { "type": "mul", "a": "fr", "b": "frImp" },
        "resIn":    { "type": "mix", "inputs": [
            { "node": "hitLp",  "weight": 0.30 },
            { "node": "impShp", "weight": 0.10 },
            { "node": "imp",    "weight": 0.40 },
            { "node": "slGate", "weight": 0.22 },
            { "node": "rlGate", "weight": 0.16 },
            { "node": "frGate", "weight": 0.32 }
        ] },
        "impTr":    { "type": "mix", "inputs": [
            { "node": "hitLp",  "weight": 0.30 },
            { "node": "impLp",  "weight": 0.60 }
        ] },
        "res": { "type": "resonator", "input": "resIn", "freq": 420, "modes": [
            { "ratio": 1.00, "decay": 0.22, "gain": 0.65 },
            { "ratio": 1.58, "decay": 0.16, "gain": 0.48 },
            { "ratio": 2.31, "decay": 0.11, "gain": 0.34 },
            { "ratio": 3.12, "decay": 0.08, "gain": 0.24 },
            { "ratio": 4.08, "decay": 0.055, "gain": 0.16 },
            { "ratio": 5.21, "decay": 0.035, "gain": 0.10 },
            { "ratio": 6.48, "decay": 0.024, "gain": 0.07 },
            { "ratio": 7.85, "decay": 0.016, "gain": 0.045 }
        ] },
        "slTex": { "type": "mix", "inputs": [
            { "node": "np",    "weight": 0.50 },
            { "node": "slImp", "weight": 0.68 }
        ] },
        "slSrc": { "type": "mul", "a": "slTex", "b": "sl" },
        "slBp":  { "type": "filter", "mode": "bandpass", "input": "slSrc", "cutoff": 1400, "q": 1.8 },
        "rlTex": { "type": "mix", "inputs": [
            { "node": "np",    "weight": 0.48 },
            { "node": "rlImp", "weight": 0.62 }
        ] },
        "rlSrc": { "type": "mul", "a": "rlTex", "b": "rl" },
        "rlLp":  { "type": "filter", "mode": "lowpass", "input": "rlSrc", "cutoff": 280, "q": 1.05 },
        "frTex": { "type": "mix", "inputs": [
            { "node": "np",    "weight": 0.38 },
            { "node": "frImp", "weight": 0.88 }
        ] },
        "frSrc": { "type": "mul", "a": "frTex", "b": "fr" },
        "frBp":  { "type": "filter", "mode": "bandpass", "input": "frSrc", "cutoff": 1900, "q": 1.25 },
        "stopV":  { "type": "excite", "channel": "impact", "attack": 0.0005, "decay": 0.01 },
        "stopLp": { "type": "filter", "mode": "lowpass", "input": "stopV", "cutoff": 2000, "q": 0.5 },
        "stopHp": { "type": "filter", "mode": "highpass", "input": "stopLp", "cutoff": 160, "q": 0.6 },
        "out": { "type": "mix", "inputs": [
            { "node": "res",    "weight": 0.75 },
            { "node": "impTr",  "weight": 0.45 },
            { "node": "slBp",   "weight": 0.68 },
            { "node": "rlLp",   "weight": 0.55 },
            { "node": "frBp",   "weight": 0.78 },
            { "node": "stopHp", "weight": 0.0 }
        ] }
    },
    "output": "out"
})";

// Archetype 1: Masonry (concrete, stone, asphalt, earth) — deterministic mineral crack
// + granular crunch + damped stony modes + gritty stick-slip scrape & clattering roll + crackle fracture.
const char* kMasonryBodyGraphJson = R"({
    "nodes": {
        "imp": { "type": "excite", "channel": "impact",   "attack": 0.00035, "decay": 0.011 },
        "sl":  { "type": "excite", "channel": "slide",    "attack": 0.016,   "decay": 0.055 },
        "rl":  { "type": "excite", "channel": "roll",     "attack": 0.022,   "decay": 0.085 },
        "fr":  { "type": "excite", "channel": "fracture", "attack": 0.0004,  "decay": 0.18 },
        "nw":  { "type": "noise", "color": "white" },
        "np":  { "type": "noise", "color": "pink" },
        "nb":  { "type": "noise", "color": "brown" },
        "impImp":   { "type": "impulses", "shape": "decay", "rate": 160, "jitter": 0.9, "length": 0.0042, "ampJitter": 0.75 },
        "impTex":   { "type": "mix", "inputs": [
            { "node": "np",     "weight": 0.80 },
            { "node": "impImp", "weight": 0.70 }
        ] },
        "impBurst": { "type": "mul", "a": "impTex", "b": "imp" },
        "impLp":    { "type": "filter", "mode": "lowpass", "input": "impBurst", "cutoff": 2600, "q": 0.72 },
        "hit":      { "type": "excite", "channel": "impact", "attack": 0.00002, "decay": 0.0002 },
        "hitLp":    { "type": "filter", "mode": "lowpass", "input": "hit", "cutoff": 3000, "q": 0.75 },
        "impTr":    { "type": "mix", "inputs": [
            { "node": "hitLp", "weight": 0.32 },
            { "node": "impLp", "weight": 0.82 }
        ] },
        "slImp":    { "type": "impulses", "shape": "decay", "rate": 145, "jitter": 0.88, "length": 0.0032, "ampJitter": 0.78 },
        "slGate":   { "type": "mul", "a": "sl", "b": "slImp" },
        "rlImp":    { "type": "impulses", "shape": "hann",  "rate": 52, "jitter": 0.86, "length": 0.016,  "ampJitter": 0.75 },
        "rlGate":   { "type": "mul", "a": "rl", "b": "rlImp" },
        "frImp":    { "type": "impulses", "shape": "decay", "rate": 95, "jitter": 0.92, "length": 0.0055, "ampJitter": 0.82 },
        "frGate":   { "type": "mul", "a": "fr", "b": "frImp" },
        "resIn":    { "type": "mix", "inputs": [
            { "node": "hitLp",  "weight": 0.32 },
            { "node": "impLp",  "weight": 0.12 },
            { "node": "slGate", "weight": 0.24 },
            { "node": "rlGate", "weight": 0.20 },
            { "node": "frGate", "weight": 0.35 }
        ] },
        "subSrc":   { "type": "mix", "inputs": [ { "node": "hit", "weight": 0.5 } ] },
        "subLp":    { "type": "filter", "mode": "lowpass", "input": "subSrc", "cutoff": 160, "q": 0.8 },
        "subShp":   { "type": "shaper", "mode": "tanh", "input": "subLp", "drive": 2.1 },
        "subHp":    { "type": "filter", "mode": "highpass", "input": "subShp", "cutoff": 34, "q": 0.707 },
        "res": { "type": "resonator", "input": "resIn", "freq": 280, "modes": [
            { "ratio": 1.00, "decay": 0.045, "gain": 0.50 },
            { "ratio": 1.48, "decay": 0.032, "gain": 0.38 },
            { "ratio": 2.13, "decay": 0.024, "gain": 0.28 },
            { "ratio": 2.89, "decay": 0.018, "gain": 0.20 },
            { "ratio": 3.74, "decay": 0.014, "gain": 0.14 },
            { "ratio": 4.82, "decay": 0.011, "gain": 0.10 },
            { "ratio": 5.95, "decay": 0.009, "gain": 0.07 },
            { "ratio": 7.20, "decay": 0.007, "gain": 0.05 }
        ] },
        "frRaw":  { "type": "mul", "a": "nw", "b": "frGate" },
        "frBp":   { "type": "filter", "mode": "bandpass", "input": "frRaw", "cutoff": 1900, "q": 0.95 },
        "frSub":  { "type": "mul", "a": "nb", "b": "fr" },
        "frLow":  { "type": "filter", "mode": "lowpass", "input": "frSub", "cutoff": 220, "q": 0.8 },
        "slTex":  { "type": "mix", "inputs": [
            { "node": "np",    "weight": 0.52 },
            { "node": "slImp", "weight": 0.75 }
        ] },
        "slSrc":  { "type": "mul", "a": "slTex", "b": "sl" },
        "slBp":   { "type": "filter", "mode": "bandpass", "input": "slSrc", "cutoff": 1350, "q": 1.15 },
        "rlTex":  { "type": "mix", "inputs": [
            { "node": "np",    "weight": 0.42 },
            { "node": "rlImp", "weight": 0.78 }
        ] },
        "rlSrc":  { "type": "mul", "a": "rlTex", "b": "rl" },
        "rlLp":   { "type": "filter", "mode": "lowpass", "input": "rlSrc", "cutoff": 260, "q": 0.95 },
        "stopV":  { "type": "excite", "channel": "impact", "attack": 0.0005, "decay": 0.01 },
        "stopLp": { "type": "filter", "mode": "lowpass", "input": "stopV", "cutoff": 2000, "q": 0.5 },
        "stopHp": { "type": "filter", "mode": "highpass", "input": "stopLp", "cutoff": 160, "q": 0.6 },
        "out": { "type": "mix", "inputs": [
            { "node": "res",    "weight": 0.22 },
            { "node": "impTr",  "weight": 0.90 },
            { "node": "slBp",   "weight": 0.68 },
            { "node": "rlLp",   "weight": 0.55 },
            { "node": "frBp",   "weight": 1.15 },
            { "node": "subHp",  "weight": 0.80 },
            { "node": "frLow",  "weight": 0.62 },
            { "node": "stopHp", "weight": 0.0 }
        ] }
    },
    "output": "out"
})";

// Archetype 2: Sheet (sheet_metal) — dense close Chladni plate modes + controlled
// buckling shimmer on hard strikes + resonant plate scrape & roll.
const char* kSheetBodyGraphJson = R"({
    "nodes": {
        "imp": { "type": "excite", "channel": "impact",   "attack": 0.00025, "decay": 0.0038 },
        "sl":  { "type": "excite", "channel": "slide",    "attack": 0.012,   "decay": 0.045 },
        "rl":  { "type": "excite", "channel": "roll",     "attack": 0.020,   "decay": 0.07 },
        "fr":  { "type": "excite", "channel": "fracture", "attack": 0.0003,  "decay": 0.09 },
        "nw":  { "type": "noise", "color": "white" },
        "np":  { "type": "noise", "color": "pink" },
        "impBurst": { "type": "mul", "a": "nw", "b": "imp" },
        "impLp":    { "type": "filter", "mode": "lowpass", "input": "impBurst", "cutoff": 6500, "q": 0.9 },
        "hit":      { "type": "excite", "channel": "impact", "attack": 0.00002, "decay": 0.0002 },
        "hitLp":    { "type": "filter", "mode": "lowpass", "input": "hit", "cutoff": 6500, "q": 0.9 },
        "impTr":    { "type": "mix", "inputs": [
            { "node": "hitLp", "weight": 0.30 },
            { "node": "impLp", "weight": 0.60 }
        ] },
        "slImp":  { "type": "impulses", "shape": "decay", "rate": 115, "jitter": 0.82, "length": 0.003, "ampJitter": 0.72 },
        "slGate": { "type": "mul", "a": "sl", "b": "slImp" },
        "rlImp":  { "type": "impulses", "shape": "hann",  "rate": 48, "jitter": 0.82, "length": 0.016, "ampJitter": 0.68 },
        "rlGate": { "type": "mul", "a": "rl", "b": "rlImp" },
        "resIn":  { "type": "mix", "inputs": [
            { "node": "hitLp",  "weight": 0.30 },
            { "node": "impLp",  "weight": 0.12 },
            { "node": "imp",    "weight": 0.42 },
            { "node": "slGate", "weight": 0.25 },
            { "node": "rlGate", "weight": 0.18 }
        ] },
        "res": { "type": "resonator", "input": "resIn", "freq": 310, "gain": 0.10, "modes": [
            { "ratio": 1.00, "decay": 0.52, "gain": 0.72 },
            { "ratio": 1.24, "decay": 0.46, "gain": 0.64 },
            { "ratio": 1.59, "decay": 0.40, "gain": 0.56 },
            { "ratio": 2.04, "decay": 0.34, "gain": 0.48 },
            { "ratio": 2.61, "decay": 0.28, "gain": 0.40 },
            { "ratio": 3.32, "decay": 0.23, "gain": 0.32 },
            { "ratio": 4.18, "decay": 0.18, "gain": 0.24 },
            { "ratio": 5.26, "decay": 0.14, "gain": 0.18 }
        ] },
        "resGate": { "type": "shaper", "mode": "tanh", "input": "res", "drive": 1.1 },
        "resSq":   { "type": "mul", "a": "resGate", "b": "resGate" },
        "shFold":  { "type": "shaper", "mode": "fold", "input": "res", "drive": 1.85 },
        "shMod":   { "type": "mul", "a": "shFold", "b": "resSq" },
        "shHp":    { "type": "filter", "mode": "highpass", "input": "shMod", "cutoff": 1500, "q": 0.72 },
        "slTex":   { "type": "mix", "inputs": [
            { "node": "np",    "weight": 0.45 },
            { "node": "slImp", "weight": 0.65 }
        ] },
        "slSrc":  { "type": "mul", "a": "slTex", "b": "sl" },
        "slBp":   { "type": "filter", "mode": "bandpass", "input": "slSrc", "cutoff": 2600, "q": 2.6 },
        "rlTex":  { "type": "mix", "inputs": [
            { "node": "np",    "weight": 0.45 },
            { "node": "rlImp", "weight": 0.60 }
        ] },
        "rlSrc":  { "type": "mul", "a": "rlTex", "b": "rl" },
        "rlLp":   { "type": "filter", "mode": "lowpass", "input": "rlSrc", "cutoff": 360, "q": 1.15 },
        "frSrc":  { "type": "mul", "a": "nw", "b": "fr" },
        "frBp":   { "type": "filter", "mode": "bandpass", "input": "frSrc", "cutoff": 3800, "q": 1.5 },
        "stopV":  { "type": "excite", "channel": "impact", "attack": 0.0005, "decay": 0.01 },
        "stopLp": { "type": "filter", "mode": "lowpass", "input": "stopV", "cutoff": 2000, "q": 0.5 },
        "stopHp": { "type": "filter", "mode": "highpass", "input": "stopLp", "cutoff": 160, "q": 0.6 },
        "out": { "type": "mix", "inputs": [
            { "node": "res",    "weight": 0.68 },
            { "node": "impTr",  "weight": 0.16 },
            { "node": "slBp",   "weight": 0.58 },
            { "node": "rlLp",   "weight": 0.48 },
            { "node": "frBp",   "weight": 0.80 },
            { "node": "shHp",   "weight": 1.65 },
            { "node": "stopHp", "weight": 0.0 }
        ] }
    },
    "output": "out"
})";

// Archetype 3: Brittle (glass) — 8 high-Q crystalline modes + 4-mode shard cascade
// fracture resonator + crystalline stick-slip scrape & roll coupling.
const char* kBrittleBodyGraphJson = R"({
    "nodes": {
        "imp": { "type": "excite", "channel": "impact",   "attack": 0.00016, "decay": 0.0020 },
        "sl":  { "type": "excite", "channel": "slide",    "attack": 0.010,   "decay": 0.04 },
        "rl":  { "type": "excite", "channel": "roll",     "attack": 0.018,   "decay": 0.06 },
        "fr":  { "type": "excite", "channel": "fracture", "attack": 0.0002,  "decay": 0.26 },
        "nw":  { "type": "noise", "color": "white" },
        "np":  { "type": "noise", "color": "pink" },
        "impBurst": { "type": "mul", "a": "nw", "b": "imp" },
        "impLp":    { "type": "filter", "mode": "lowpass", "input": "impBurst", "cutoff": 11500, "q": 0.9 },
        "hit":      { "type": "excite", "channel": "impact", "attack": 0.00002, "decay": 0.00018 },
        "hitLp":    { "type": "filter", "mode": "lowpass", "input": "hit", "cutoff": 11500, "q": 0.9 },
        "impTr":    { "type": "mix", "inputs": [
            { "node": "hitLp", "weight": 0.32 },
            { "node": "impLp", "weight": 0.58 }
        ] },
        "slImp":  { "type": "impulses", "shape": "decay", "rate": 150, "jitter": 0.78, "length": 0.0022, "ampJitter": 0.70 },
        "slGate": { "type": "mul", "a": "sl", "b": "slImp" },
        "rlImp":  { "type": "impulses", "shape": "hann",  "rate": 54, "jitter": 0.82, "length": 0.014, "ampJitter": 0.65 },
        "rlGate": { "type": "mul", "a": "rl", "b": "rlImp" },
        "resIn":  { "type": "mix", "inputs": [
            { "node": "hitLp",  "weight": 0.32 },
            { "node": "impLp",  "weight": 0.10 },
            { "node": "imp",    "weight": 0.34 },
            { "node": "slGate", "weight": 0.22 },
            { "node": "rlGate", "weight": 0.16 }
        ] },
        "res": { "type": "resonator", "input": "resIn", "freq": 1150, "modes": [
            { "ratio": 1.00, "decay": 0.58, "gain": 0.68 },
            { "ratio": 2.32, "decay": 0.42, "gain": 0.54 },
            { "ratio": 3.85, "decay": 0.30, "gain": 0.40 },
            { "ratio": 5.42, "decay": 0.22, "gain": 0.30 },
            { "ratio": 7.15, "decay": 0.15, "gain": 0.20 },
            { "ratio": 9.20, "decay": 0.10, "gain": 0.14 },
            { "ratio": 11.4, "decay": 0.07, "gain": 0.09 },
            { "ratio": 13.8, "decay": 0.05, "gain": 0.06 }
        ] },
        "frImp":    { "type": "impulses", "shape": "decay", "rate": 135, "jitter": 0.9, "length": 0.0025, "ampJitter": 0.8 },
        "frGate":   { "type": "mul", "a": "fr", "b": "frImp" },
        "frBurst":  { "type": "mul", "a": "nw", "b": "frGate" },
        "shardIn":  { "type": "mix", "inputs": [
            { "node": "frBurst", "weight": 0.75 },
            { "node": "frGate",  "weight": 0.55 }
        ] },
        "shardRes": { "type": "resonator", "input": "shardIn", "freq": 2900, "modes": [
            { "ratio": 1.00, "decay": 0.085, "gain": 0.65 },
            { "ratio": 1.47, "decay": 0.062, "gain": 0.55 },
            { "ratio": 2.18, "decay": 0.045, "gain": 0.44 },
            { "ratio": 2.94, "decay": 0.032, "gain": 0.34 }
        ] },
        "frBp":     { "type": "filter", "mode": "bandpass", "input": "frBurst", "cutoff": 6400, "q": 1.4 },
        "slTex":    { "type": "mix", "inputs": [
            { "node": "np",    "weight": 0.40 },
            { "node": "slImp", "weight": 0.65 }
        ] },
        "slSrc":    { "type": "mul", "a": "slTex", "b": "sl" },
        "slBp":     { "type": "filter", "mode": "bandpass", "input": "slSrc", "cutoff": 4200, "q": 3.2 },
        "rlTex":    { "type": "mix", "inputs": [
            { "node": "np",    "weight": 0.40 },
            { "node": "rlImp", "weight": 0.62 }
        ] },
        "rlSrc":    { "type": "mul", "a": "rlTex", "b": "rl" },
        "rlLp":     { "type": "filter", "mode": "lowpass", "input": "rlSrc", "cutoff": 620, "q": 1.15 },
        "stopV":    { "type": "excite", "channel": "impact", "attack": 0.0005, "decay": 0.01 },
        "stopLp":   { "type": "filter", "mode": "lowpass", "input": "stopV", "cutoff": 2000, "q": 0.5 },
        "stopHp":   { "type": "filter", "mode": "highpass", "input": "stopLp", "cutoff": 160, "q": 0.6 },
        "out": { "type": "mix", "inputs": [
            { "node": "res",      "weight": 0.88 },
            { "node": "impTr",    "weight": 0.45 },
            { "node": "slBp",     "weight": 0.58 },
            { "node": "rlLp",     "weight": 0.44 },
            { "node": "frBp",     "weight": 0.45 },
            { "node": "shardRes", "weight": 0.95 },
            { "node": "stopHp",   "weight": 0.0 }
        ] }
    },
    "output": "out"
})";

const char* kCanonicalClusterGraphJson = R"({
    "nodes": {
        "cr":  { "type": "impulses", "shape": "decay", "rate": 24, "jitter": 0.85, "length": 0.008, "ampJitter": 0.7 },
        "n":   { "type": "noise", "color": "pink" },
        "gr":  { "type": "mul", "a": "n", "b": "cr" },
        "bp":  { "type": "filter", "mode": "bandpass", "input": "gr", "cutoff": 950, "q": 1.3 },
        "bed": { "type": "filter", "mode": "lowpass", "input": "n", "cutoff": 320, "q": 0.85 },
        "out": { "type": "mix", "inputs": [ { "node": "bp", "weight": 0.85 }, { "node": "bed", "weight": 0.18 } ] }
    },
    "output": "out"
})";

// The synth's pink noise (Paul Kellet's filter on uniform noise, times 0.11) against white noise at `hz` (48 kHz).
float pinkGain(float hz) {
    const double w = 2.0 * 3.14159265358979 * hz / 48000.0;
    const std::complex<double> zi = std::polar(1.0, -w);
    const double a[6] = {0.99886, 0.99332, 0.96900, 0.86650, 0.55000, -0.7616};
    const double b[6] = {0.0555179, 0.0750759, 0.1538520, 0.3104856, 0.5329522, -0.0168980};
    std::complex<double> h = 0.5362 + 0.115926 * zi;
    for (int i = 0; i < 6; ++i) h += b[i] / (1.0 - a[i] * zi);
    return static_cast<float>(0.11 * std::abs(h));
}

// Physically grounded mode frequency ratios by 3D geometry class without squaring material modeRatios.
std::array<float, kMaterialModeCount> modeRatiosForShape(
    const std::array<float, kMaterialModeCount>& matRatios, dynamics::BodyShape shape, bool stopHeard) {
    static constexpr std::array<float, kMaterialModeCount> kSphereLamb = {1.00f, 1.45f, 1.89f, 2.31f, 2.74f, 3.16f, 3.59f, 4.02f};
    static constexpr std::array<float, kMaterialModeCount> kSolidBlock = {1.00f, 1.36f, 1.78f, 2.26f, 2.80f, 3.42f, 4.10f, 4.85f};
    static constexpr std::array<float, kMaterialModeCount> kSolidCaps  = {1.00f, 1.42f, 1.92f, 2.48f, 3.10f, 3.78f, 4.52f, 5.32f};
    static constexpr std::array<float, kMaterialModeCount> kPlateSlab  = {0.78f, 1.16f, 1.62f, 2.16f, 2.78f, 3.48f, 4.26f, 5.12f};
    static constexpr std::array<float, kMaterialModeCount> kBeamRod    = {1.00f, 1.76f, 2.74f, 3.86f, 5.14f, 6.56f, 8.12f, 9.80f};
    static constexpr std::array<float, kMaterialModeCount> kMeshShell  = {0.94f, 1.46f, 2.08f, 2.80f, 3.60f, 4.50f, 5.48f, 6.55f};
    if (stopHeard) {
        if (shape == dynamics::BodyShape::Sphere) return kSphereLamb;
        return shape == dynamics::BodyShape::Capsule ? kSolidCaps : kSolidBlock;
    }
    std::array<float, kMaterialModeCount> out{};
    const auto blend = [&](const std::array<float, kMaterialModeCount>& target, float w) {
        for (size_t i = 0; i < kMaterialModeCount; ++i) out[i] = matRatios[i] * (1.0f - w) + target[i] * w;
    };
    switch (shape) {
    case dynamics::BodyShape::Slab:    blend(kPlateSlab, 0.55f); return out;
    case dynamics::BodyShape::Rod:     blend(kBeamRod, 0.65f); return out;
    case dynamics::BodyShape::Sphere:  return kSphereLamb;
    case dynamics::BodyShape::Capsule: blend(kSolidCaps, 0.60f); return out;
    case dynamics::BodyShape::Mesh:    blend(kMeshShell, 0.55f); return out;
    default:                           return matRatios;
    }
}

void pushParam(const broaudio::SynthGraph& g, broaudio::SynthTrigger& t, const char* name, float val) {
    const int idx = g.paramIndex(name);
    if (idx < 0) return;
    const auto& info = g.params()[static_cast<size_t>(idx)];
    t.overrides.emplace_back(idx, std::clamp(val, info.lo, info.hi));
}

} // namespace

AudioMaterialLibrary::AudioMaterialLibrary() {
    bodyGraphs_[static_cast<size_t>(AudioMaterialArchetype::Modal)] =
        broaudio::SynthGraph::fromJson(kModalBodyGraphJson);
    bodyGraphs_[static_cast<size_t>(AudioMaterialArchetype::Masonry)] =
        broaudio::SynthGraph::fromJson(kMasonryBodyGraphJson);
    bodyGraphs_[static_cast<size_t>(AudioMaterialArchetype::Sheet)] =
        broaudio::SynthGraph::fromJson(kSheetBodyGraphJson);
    bodyGraphs_[static_cast<size_t>(AudioMaterialArchetype::Brittle)] =
        broaudio::SynthGraph::fromJson(kBrittleBodyGraphJson);
    clusterGraph_ = broaudio::SynthGraph::fromJson(kCanonicalClusterGraphJson);
    for (auto& g : bodyGraphs_) {
        if (g) g->requestKernels();
    }
    if (clusterGraph_) clusterGraph_->requestKernels();
    initBuiltins();
}

const std::shared_ptr<const broaudio::SynthGraph>&
AudioMaterialLibrary::bodyGraph(AudioMaterialArchetype arch) const noexcept {
    const size_t idx = static_cast<size_t>(arch);
    return idx < bodyGraphs_.size() ? bodyGraphs_[idx] : bodyGraphs_[0];
}

const std::shared_ptr<const broaudio::SynthGraph>&
AudioMaterialLibrary::bodyGraphForMaterial(uint16_t materialId) const noexcept {
    return bodyGraph(get(materialId).archetype);
}

void AudioMaterialLibrary::initBuiltins() {
    // 0: concrete (Masonry — mineral crack + granular crunch + Thornton plastic stop on dynamic blocks)
    AudioMaterialDesc concrete;
    concrete.name = "concrete";
    concrete.archetype = AudioMaterialArchetype::Masonry;
    concrete.hardness = 0.78f;
    concrete.density = 2400.0f;
    concrete.baseFreqHz = 280.0f;
    concrete.damping = 0.82f;
    concrete.loudnessDb = 0.0f;
    concrete.modalWeight = 0.22f;
    concrete.transientWeight = 0.90f;
    concrete.transientCutoffHz = 3000.0f;
    concrete.scrapeCutoffHz = 1350.0f;
    concrete.scrapeQ = 1.35f;
    concrete.rollCutoffHz = 230.0f;
    concrete.fractureCutoffHz = 2200.0f;
    concrete.nonlinearity = 0.42f;
    concrete.crackleRateHz = 100.0f;
    concrete.youngPa = 3.0e10f;
    concrete.yieldPa = 1.2e8f;
    concrete.lossFactor = 0.006f;
    concrete.stopWeight = 0.22f;
    concrete.modeRatios = {1.00f, 1.48f, 2.13f, 2.89f, 3.74f, 4.82f, 5.95f, 7.20f};
    concrete.modeDecays = {0.055f, 0.038f, 0.028f, 0.020f, 0.015f, 0.012f, 0.009f, 0.007f};
    concrete.modeGains  = {0.52f, 0.40f, 0.30f, 0.22f, 0.15f, 0.11f, 0.08f, 0.055f};
    registerMaterial(concrete);

    // 1: stone (Masonry — harder granite crack + crisp mineral modes)
    AudioMaterialDesc stone = concrete;
    stone.name = "stone";
    stone.hardness = 0.87f;
    stone.density = 2650.0f;
    stone.baseFreqHz = 360.0f;
    stone.damping = 0.74f;
    stone.modalWeight = 0.28f;
    stone.transientCutoffHz = 4000.0f;
    stone.scrapeCutoffHz = 1750.0f;
    stone.fractureCutoffHz = 2900.0f;
    stone.crackleRateHz = 115.0f;
    stone.youngPa = 5.0e10f;
    stone.yieldPa = 5.0e8f;
    stone.lossFactor = 0.004f;
    stone.stopWeight = 0.20f;
    stone.modeDecays = {0.068f, 0.048f, 0.034f, 0.024f, 0.018f, 0.014f, 0.010f, 0.008f};
    registerMaterial(stone);

    // 2: steel (Modal — long ringing inharmonic bar/slab/sphere modes)
    AudioMaterialDesc steel;
    steel.name = "steel";
    steel.archetype = AudioMaterialArchetype::Modal;
    steel.hardness = 0.96f;
    steel.density = 7850.0f;
    steel.baseFreqHz = 540.0f;
    steel.damping = 0.16f;
    steel.loudnessDb = 2.0f;
    steel.modalWeight = 0.95f;
    steel.transientWeight = 0.42f;
    steel.transientCutoffHz = 8200.0f;
    steel.scrapeCutoffHz = 3100.0f;
    steel.scrapeQ = 2.8f;
    steel.rollCutoffHz = 390.0f;
    steel.fractureCutoffHz = 4200.0f;
    steel.nonlinearity = 0.26f;
    steel.modeRatios = {1.00f, 2.756f, 4.18f, 5.404f, 6.92f, 8.93f, 11.2f, 13.8f};
    steel.modeDecays = {0.92f, 0.70f, 0.52f, 0.38f, 0.27f, 0.19f, 0.13f, 0.09f};
    steel.modeGains  = {0.72f, 0.56f, 0.44f, 0.32f, 0.22f, 0.15f, 0.10f, 0.07f};
    steel.youngPa = 2.0e11f;
    steel.yieldPa = 8.0e8f;
    steel.lossFactor = 0.00035f;
    steel.stopWeight = 0.09f;
    registerMaterial(steel);

    // 3: sheet_metal (Sheet — dense Chladni plate + buckling shimmer)
    AudioMaterialDesc sheet = steel;
    sheet.stopWeight = 0.0f;
    sheet.lossFactor = 0.0018f;
    sheet.name = "sheet_metal";
    sheet.archetype = AudioMaterialArchetype::Sheet;
    sheet.hardness = 0.88f;
    sheet.density = 7800.0f;
    sheet.baseFreqHz = 310.0f;
    sheet.damping = 0.34f;
    sheet.modalWeight = 0.70f;
    sheet.transientWeight = 0.18f;
    sheet.transientCutoffHz = 6800.0f;
    sheet.scrapeCutoffHz = 2600.0f;
    sheet.nonlinearity = 0.80f;
    sheet.modeRatios = {1.00f, 1.24f, 1.59f, 2.04f, 2.61f, 3.32f, 4.18f, 5.26f};
    sheet.modeDecays = {0.54f, 0.47f, 0.41f, 0.35f, 0.29f, 0.23f, 0.18f, 0.14f};
    sheet.modeGains  = {0.72f, 0.64f, 0.56f, 0.48f, 0.40f, 0.32f, 0.24f, 0.18f};
    registerMaterial(sheet);

    // 4: glass (Brittle — high-Q crystal modes + shard cascade on fracture)
    AudioMaterialDesc glass;
    glass.name = "glass";
    glass.archetype = AudioMaterialArchetype::Brittle;
    glass.hardness = 0.94f;
    glass.density = 2500.0f;
    glass.baseFreqHz = 1050.0f;
    glass.damping = 0.22f;
    glass.loudnessDb = 1.0f;
    glass.modalWeight = 0.88f;
    glass.transientWeight = 0.45f;
    glass.transientCutoffHz = 11000.0f;
    glass.scrapeCutoffHz = 4200.0f;
    glass.scrapeQ = 3.4f;
    glass.rollCutoffHz = 620.0f;
    glass.fractureCutoffHz = 6400.0f;
    glass.crackleRateHz = 135.0f;
    glass.modeRatios = {1.00f, 2.32f, 3.85f, 5.42f, 7.15f, 9.20f, 11.4f, 13.8f};
    glass.modeDecays = {0.62f, 0.44f, 0.32f, 0.23f, 0.16f, 0.11f, 0.08f, 0.055f};
    glass.modeGains  = {0.68f, 0.54f, 0.40f, 0.30f, 0.20f, 0.14f, 0.09f, 0.06f};
    glass.youngPa = 7.2e10f;
    glass.lossFactor = 0.001f;
    glass.stopWeight = 0.60f;
    registerMaterial(glass);

    // 5: wood (Modal — warm hollow oak knock + splintering fiber fracture)
    AudioMaterialDesc wood;
    wood.name = "wood";
    wood.archetype = AudioMaterialArchetype::Modal;
    wood.hardness = 0.52f;
    wood.density = 700.0f;
    wood.baseFreqHz = 360.0f;
    wood.damping = 0.58f;
    wood.loudnessDb = -1.0f;
    wood.modalWeight = 0.78f;
    wood.transientWeight = 0.46f;
    wood.transientCutoffHz = 2800.0f;
    wood.scrapeCutoffHz = 1050.0f;
    wood.scrapeQ = 1.7f;
    wood.rollCutoffHz = 220.0f;
    wood.fractureCutoffHz = 1750.0f;
    wood.nonlinearity = 0.22f;
    wood.crackleRateHz = 115.0f;
    wood.modeRatios = {1.00f, 1.62f, 2.42f, 3.32f, 4.38f, 5.55f, 6.82f, 8.20f};
    wood.modeDecays = {0.17f, 0.115f, 0.076f, 0.050f, 0.032f, 0.021f, 0.014f, 0.010f};
    wood.modeGains  = {0.74f, 0.52f, 0.34f, 0.22f, 0.13f, 0.08f, 0.05f, 0.03f};
    wood.youngPa = 1.2e10f;
    wood.yieldPa = 3.0e7f;
    wood.lossFactor = 0.010f;
    wood.stopWeight = 0.13f;
    registerMaterial(wood);

    // 6: asphalt (Masonry — dark gravelly thud)
    AudioMaterialDesc asphalt = concrete;
    asphalt.name = "asphalt";
    asphalt.hardness = 0.68f;
    asphalt.density = 2300.0f;
    asphalt.baseFreqHz = 215.0f;
    asphalt.damping = 0.88f;
    asphalt.modalWeight = 0.12f;
    asphalt.transientCutoffHz = 2000.0f;
    asphalt.scrapeCutoffHz = 1100.0f;
    asphalt.youngPa = 1.2e10f;
    asphalt.yieldPa = 4.0e7f;
    asphalt.lossFactor = 0.020f;
    asphalt.stopWeight = 0.18f;
    asphalt.modeDecays = {0.034f, 0.024f, 0.017f, 0.013f, 0.010f, 0.008f, 0.006f, 0.005f};
    registerMaterial(asphalt);

    // 7: earth (Masonry — heavily damped low thud + granular dirt)
    AudioMaterialDesc earth = concrete;
    earth.name = "earth";
    earth.hardness = 0.18f;
    earth.density = 1600.0f;
    earth.baseFreqHz = 115.0f;
    earth.damping = 0.95f;
    earth.loudnessDb = -3.0f;
    earth.modalWeight = 0.05f;
    earth.transientWeight = 0.95f;
    earth.transientCutoffHz = 650.0f;
    earth.scrapeCutoffHz = 560.0f;
    earth.scrapeQ = 0.9f;
    earth.rollCutoffHz = 140.0f;
    earth.fractureCutoffHz = 780.0f;
    earth.crackleRateHz = 65.0f;
    earth.stopWeight = 0.0f;
    earth.lossFactor = 0.0f;
    earth.modeDecays = {0.024f, 0.016f, 0.012f, 0.009f, 0.007f, 0.006f, 0.005f, 0.004f};
    registerMaterial(earth);

    // 8: plastic (Modal — soft contact, hollow damped thwack)
    AudioMaterialDesc plastic;
    plastic.name = "plastic";
    plastic.archetype = AudioMaterialArchetype::Modal;
    plastic.hardness = 0.24f;
    plastic.density = 1050.0f;
    plastic.baseFreqHz = 480.0f;
    plastic.damping = 0.72f;
    plastic.loudnessDb = -2.0f;
    plastic.modalWeight = 0.64f;
    plastic.transientWeight = 0.45f;
    plastic.transientCutoffHz = 1550.0f;
    plastic.scrapeCutoffHz = 1180.0f;
    plastic.scrapeQ = 1.5f;
    plastic.rollCutoffHz = 230.0f;
    plastic.fractureCutoffHz = 2200.0f;
    plastic.nonlinearity = 0.15f;
    plastic.crackleRateHz = 95.0f;
    plastic.youngPa = 2.4e9f;
    plastic.yieldPa = 4.5e7f;
    plastic.lossFactor = 0.035f;
    plastic.stopWeight = 0.0f;
    plastic.modeRatios = {1.00f, 1.72f, 2.65f, 3.68f, 4.90f, 6.10f, 7.45f, 8.90f};
    plastic.modeDecays = {0.11f, 0.075f, 0.05f, 0.032f, 0.02f, 0.014f, 0.010f, 0.007f};
    plastic.modeGains  = {0.68f, 0.44f, 0.28f, 0.18f, 0.11f, 0.07f, 0.045f, 0.03f};
    registerMaterial(plastic);
}

uint16_t AudioMaterialLibrary::registerMaterial(const AudioMaterialDesc& desc) {
    if (desc.name.empty()) return 0;
    auto it = byName_.find(desc.name);
    if (it != byName_.end()) {
        materials_[it->second] = desc;
        ++revision_[it->second];
        startCalibration(it->second);
        return it->second;
    }
    const uint16_t id = static_cast<uint16_t>(materials_.size());
    materials_.push_back(desc);
    refGain_.push_back(1.0f);
    calibrated_.push_back(0);
    revision_.push_back(0);
    pendingGain_.emplace_back();
    stopLevels_.emplace_back();
    stopLevelsReady_.push_back(0);
    pendingStopLevels_.emplace_back();
    byName_[desc.name] = id;
    startCalibration(id);
    return id;
}

uint16_t AudioMaterialLibrary::findOrDefault(std::string_view name) const {
    if (name.empty()) return 0;
    std::string key(name);
    auto it = byName_.find(key);
    if (it != byName_.end()) return it->second;
    if (warnedUnknown_.insert(key).second) {
        LOG_WARN("bro.audio: unknown material '%s' sounds as '%s'", key.c_str(), materials_[0].name.c_str());
    }
    return 0;
}

const AudioMaterialDesc& AudioMaterialLibrary::get(uint16_t id) const {
    return id < materials_.size() ? materials_[id] : materials_[0];
}

std::vector<std::string> AudioMaterialLibrary::names() const {
    std::vector<std::string> out;
    out.reserve(materials_.size());
    for (const auto& m : materials_) out.push_back(m.name);
    return out;
}

namespace {

float measureReferenceGain(std::shared_ptr<const broaudio::SynthGraph> graph,
                           broaudio::SynthTrigger trigger, float loudnessDb) {
    if (!graph) return 1.0f;
    broaudio::SynthRenderOptions ro;
    ro.sampleRate = 48000;
    ro.maxSeconds = 0.45;
    ro.compiled = false;
    ro.trigger = std::move(trigger);
    ro.excitations = {{0.005, 0, broaudio::SynthExciteMode::Impulse, 1.0f}};
    const std::vector<float> pcm = broaudio::renderSynth(graph, ro);
    if (pcm.empty()) return 1.0f;
    broaudio::ear::Clip clip;
    clip.samples = pcm;
    clip.sampleRate = 48000;
    clip.channels = 1;
    const auto meas = broaudio::ear::measure(clip);
    const float refDb = std::isfinite(meas.loudness)
                            ? static_cast<float>(meas.loudness)
                            : (meas.rmsDb > -90.0 ? static_cast<float>(meas.rmsDb) : -24.0f);
    const float diffDb = std::clamp(-18.0f - refDb, -24.0f, 24.0f) + loudnessDb;
    float gain = std::pow(10.0f, diffDb / 20.0f);
    float peak = 0.0f;
    for (float s : pcm) peak = std::max(peak, std::fabs(s));
    if (peak > 1e-4f) {
        const float maxGain = 0.42f / peak;
        if (gain > maxGain) gain = maxGain;
    }
    return gain;
}

} // namespace

void AudioMaterialLibrary::startCalibration(uint16_t id) {
    calibrated_[id] = 0;
    refGain_[id] = 1.0f;
    pendingGain_[id] = std::async(std::launch::async, measureReferenceGain, bodyGraphForMaterial(id),
                                  buildBodyTrigger(id, 1.0f, dynamics::BodyShape::Box, materials_[id].hardness, 1),
                                  materials_[id].loudnessDb)
                           .share();
    resetStopLevels(id);
}

void AudioMaterialLibrary::ensureCalibrated(uint16_t id) const {
    if (id >= materials_.size() || calibrated_[id]) return;
    calibrated_[id] = 1;
    if (pendingGain_[id].valid()) {
        refGain_[id] = pendingGain_[id].get();
        return;
    }
    refGain_[id] = measureReferenceGain(bodyGraphForMaterial(id),
                                        buildBodyTrigger(id, 1.0f, dynamics::BodyShape::Box, materials_[id].hardness, 1),
                                        materials_[id].loudnessDb);
}

float AudioMaterialLibrary::referenceGain(uint16_t materialId) const {
    const uint16_t id = materialId < materials_.size() ? materialId : 0;
    ensureCalibrated(id);
    return refGain_[id];
}

ContactPairAcoustics AudioMaterialLibrary::contactPair(uint16_t matA, uint16_t matB) const {
    const AudioMaterialDesc& A = get(matA);
    const AudioMaterialDesc& B = get(matB);
    ContactPairAcoustics out;
    const float hA = std::clamp(A.hardness, 0.02f, 1.0f);
    const float hB = std::clamp(B.hardness, 0.02f, 1.0f);
    out.effectiveHardness = (2.0f * hA * hB) / (hA + hB);
    const float zA = std::sqrt(std::max(10.0f, A.density) * hA);
    const float zB = std::sqrt(std::max(10.0f, B.density) * hB);
    const float invZ = 1.0f / std::max(1e-3f, (1.0f / zA) + (1.0f / zB));
    out.energyShareA = std::clamp((1.0f / zA) * invZ, 0.15f, 0.85f);
    out.energyShareB = 1.0f - out.energyShareA;
    out.impactAttackSec = std::clamp(0.00015f + 0.0045f * std::pow(1.0f - out.effectiveHardness, 2.0f), 0.00015f, 0.008f);
    const float baseCut = std::min(A.transientCutoffHz, B.transientCutoffHz);
    out.transientCutoffHz = std::clamp(baseCut * (0.22f + 1.15f * out.effectiveHardness * out.effectiveHardness),
                                       260.0f, 14000.0f);
    return out;
}

float AudioMaterialLibrary::characteristicDecaySec(uint16_t materialId, float sizeMetres) const {
    const AudioMaterialDesc& m = get(materialId);
    const float sz = std::clamp(sizeMetres, 0.05f, 16.0f);
    float base = m.modeDecays[0] * std::pow(sz, 0.78f);
    if (m.archetype == AudioMaterialArchetype::Masonry) base = std::max(base, 0.18f);
    if (m.archetype == AudioMaterialArchetype::Brittle) base = std::max(base, 0.28f);
    return std::clamp(base, 0.02f, 6.0f);
}

broaudio::SynthTrigger AudioMaterialLibrary::buildBodyTrigger(uint16_t materialId,
                                                              float sizeMetres,
                                                              dynamics::BodyShape shape,
                                                              float contactHardness,
                                                              uint32_t seed,
                                                              float massKg,
                                                              bool levelled) const {
    broaudio::SynthTrigger t;
    t.seed = seed;
    t.jitter = false;
    const auto& graph = bodyGraphForMaterial(materialId);
    if (!graph) return t;

    const AudioMaterialDesc& m = get(materialId);
    const float sz = std::clamp(sizeMetres, 0.05f, 16.0f);
    const float decayScale = std::pow(sz, 0.78f);
    const float H = contactHardness >= 0.0f ? std::clamp(contactHardness, 0.02f, 1.0f)
                                            : std::clamp(m.hardness, 0.02f, 1.0f);

    const bool stopHeard = hearsStop(materialId, shape, massKg);
    const bool isSphere = (shape == dynamics::BodyShape::Sphere);
    const float makeup = stopHeard && levelled ? stopMakeup(materialId, sizeMetres, massKg) : 1.0f;
    float contact = 0.0f;
    float effContact = 0.0f;
    if (stopHeard) {
        const float rContact = isSphere ? (0.5f * sz) : std::clamp(0.18f * sz, 0.006f, 0.5f * sz);
        const float mEff = isSphere ? massKg : (0.52f * massKg);
        const float es = 1.0f / ((1.0f - 0.25f * 0.25f) / std::max(1e6f, m.youngPa) +
                                 (1.0f - 0.2f * 0.2f) / 3.0e10f);
        const float hertz = 2.868f * std::pow(mEff * mEff / (rContact * es * es * 3.0f), 0.2f);
        const float py = m.yieldPa > 0.0f ? std::min(m.yieldPa, 1.2e8f) : 1.2e8f;
        const float plastic = 1.5707963f * std::sqrt(mEff / (3.1415927f * py * rContact));
        contact = std::clamp(std::max(hertz, plastic + 0.4f * hertz), 0.0001f, 0.05f);
        // Smooth spheres suppress modes over the full plastic+elastic contact duration;
        // corner/edge impacts on blocks unload sharply along the geometric mean with Hertz.
        effContact = isSphere ? contact : std::clamp(std::sqrt(std::max(1e-9f, hertz * contact)), 0.0001f, 0.03f);
    }

    const float shearSpeed = std::sqrt(std::max(1e6f, m.youngPa) / (2.5f * std::max(100.0f, m.density)));
    float freq = 420.0f;
    if (stopHeard) {
        // Spheres vibrate at Lamb's (2,0) spheroidal root (0.845 c_s / D); rectangular blocks
        // and capsules vibrate in lower flexural bending modes across their aspect ratio.
        const float shapeK = isSphere ? 0.845f : (shape == dynamics::BodyShape::Capsule ? 0.480f : 0.295f);
        freq = std::clamp(shapeK * shearSpeed / sz, 28.0f, 16000.0f);
    } else {
        const float shapeFreqScale = (shape == dynamics::BodyShape::Rod)  ? 1.12f
                                   : (shape == dynamics::BodyShape::Slab) ? 0.64f
                                                                          : 1.0f;
        freq = std::clamp((m.baseFreqHz * shapeFreqScale) / std::pow(sz, 0.95f), 28.0f, 9500.0f);
    }

    const float impAttack = std::clamp(0.00015f + 0.0042f * std::pow(1.0f - H, 2.0f), 0.00014f, 0.0075f);
    const float baseImpDecay = m.archetype == AudioMaterialArchetype::Masonry ? 0.010f : 0.0018f;
    const float impDecay = stopHeard
        ? std::clamp(8.0f * effContact, 0.0015f, 0.045f)
        : std::clamp(baseImpDecay + 0.012f * (1.0f - H) * std::sqrt(sz), 0.0015f, 0.045f);
    const float transientCut = stopHeard
        ? std::clamp(m.transientCutoffHz * 0.001f / effContact, 220.0f, 14500.0f)
        : std::clamp(m.transientCutoffHz * (0.20f + 1.15f * H * H) / std::pow(sz, 0.35f), 220.0f, 14500.0f);

    const auto& g = *graph;
    pushParam(g, t, "imp.attack", impAttack);
    pushParam(g, t, "imp.decay", impDecay);
    pushParam(g, t, "impLp.cutoff", transientCut);
    pushParam(g, t, "res.freq", freq);

    const float hitTau = std::clamp(1.0f / (6.2831853f * 2.0f * transientCut), 0.00002f, 0.001f);
    pushParam(g, t, "hit.decay", hitTau);
    const bool darkHit = m.archetype == AudioMaterialArchetype::Masonry || m.archetype == AudioMaterialArchetype::Sheet;
    pushParam(g, t, "hitLp.cutoff", (darkHit ? 0.45f : 0.72f) * transientCut);

    float hitArea = (m.archetype == AudioMaterialArchetype::Sheet ? 0.25f : 0.49f) *
                    std::sqrt(impDecay / (2.0f * 48000.0f));
    if (m.archetype == AudioMaterialArchetype::Masonry) {
        const float pink = 0.49f * pinkGain(freq);
        const float lambda = std::clamp(m.crackleRateHz * 1.4f, 40.0f, 260.0f);
        const float L = 0.0042f / 6.9078f;
        const float wL = 6.2831853f * freq * L;
        const float grains = 0.70f * 0.70f * lambda * 0.4375f * L * L / (1.0f + wL * wL);
        hitArea = std::sqrt(impDecay / 2.0f * (pink * pink / 48000.0f + grains));
    }
    pushParam(g, t, "resIn.inputs.0.weight", hitArea / hitTau);
    pushParam(g, t, "impTr.inputs.0.weight", 0.80f * 0.577f * std::sqrt(impDecay / (2.0f * 48000.0f)) / hitTau);

    const float subCut = std::clamp(freq * 0.60f, 70.0f, 300.0f);
    pushParam(g, t, "subSrc.inputs.0.weight",
              stopHeard ? 0.0f : 0.44f * std::sqrt(impDecay / (4.4f * subCut)) / hitTau);

    if (stopHeard) {
        constexpr float k60 = 6.9078f;
        constexpr float twoPi = 6.2831853f;
        const float R = 0.5f * sz;
        const float kaHz = std::clamp(343.0f / (twoPi * R), 20.0f, 4000.0f);
        const float rise = 0.20f * effContact;
        pushParam(g, t, "stopV.attack", k60 * rise);
        pushParam(g, t, "stopV.decay", k60 * (1.4f * R / 343.0f));
        pushParam(g, t, "stopLp.cutoff", std::min(20000.0f, 1.0f / (twoPi * rise)));
        pushParam(g, t, "stopHp.cutoff", kaHz);
        const char* stopIn = m.archetype == AudioMaterialArchetype::Masonry ? "out.inputs.7.weight"
                           : m.archetype == AudioMaterialArchetype::Modal   ? "out.inputs.5.weight"
                                                                             : "out.inputs.6.weight";
        pushParam(g, t, stopIn, m.stopWeight * makeup);
    }

    const auto ratios = modeRatiosForShape(m.modeRatios, shape, stopHeard);
    for (int i = 0; i < kMaterialModeCount; ++i) {
        const float ratio = ratios[static_cast<size_t>(i)];
        const float modeHz = std::max(20.0f, freq * ratio);
        const float modeBright = i == 0 ? 1.0f : std::pow(0.38f + 0.62f * H, static_cast<float>(i) * 0.52f);

        float decay = m.modeDecays[static_cast<size_t>(i)] * decayScale;
        if (stopHeard && m.lossFactor > 0.0f) {
            const float physT60 = 2.2f / std::max(1e-4f, m.lossFactor * modeHz);
            // Loss-factor T60 damps high-frequency small solids physically while bounding large low-loss rings.
            decay = isSphere ? std::min(decay, physT60) : std::min(decay * 1.8f, physT60);
        }
        decay = std::clamp(decay, 0.004f, 8.0f);
        const float gain = m.modeGains[static_cast<size_t>(i)] * modeBright;

        const std::string pfx = "res.modes." + std::to_string(i);
        pushParam(g, t, (pfx + ".ratio").c_str(), ratio);
        pushParam(g, t, (pfx + ".decay").c_str(), decay);
        pushParam(g, t, (pfx + ".gain").c_str(), gain);
    }

    pushParam(g, t, "slBp.cutoff", std::clamp(m.scrapeCutoffHz / std::pow(sz, 0.3f), 180.0f, 9000.0f));
    pushParam(g, t, "slBp.q", m.scrapeQ);
    pushParam(g, t, "rlLp.cutoff", std::clamp(m.rollCutoffHz * 1.45f / std::pow(sz, 0.35f), 90.0f, 2400.0f));
    pushParam(g, t, "frBp.cutoff", std::clamp(m.fractureCutoffHz / std::pow(sz, 0.25f), 300.0f, 11000.0f));
    pushParam(g, t, "rlImp.rate", std::clamp(48.0f / std::pow(sz, 0.40f), 16.0f, 110.0f));

    const float fTScale = isSphere ? 2.0f : 0.72f;
    const float fT = stopHeard ? (fTScale * freq * effContact) : 0.0f;
    const float cT = stopHeard ? (2.0f * transientCut * effContact) : 0.0f;
    const float resOutWeight = makeup * m.modalWeight / (1.0f + fT * fT);
    pushParam(g, t, "out.inputs.0.weight", resOutWeight);
    pushParam(g, t, "out.inputs.1.weight", makeup * m.transientWeight / (1.0f + cT * cT));

    // Compensate continuous scrape, roll, and fracture modal excitation for `resOutWeight`
    // (which carries `makeup` on stopHeard bodies) so continuous friction adds subtle natural
    // body resonance rather than overpowering surface friction texture with a pure modal drone.
    const float invResGain = 1.0f / std::max(0.15f, resOutWeight);
    const float resCouple = std::clamp(m.modalWeight * (0.022f + 0.038f * H) * invResGain, 0.0005f, 0.12f);
    const float fracCouple = std::clamp(m.modalWeight * 0.075f * invResGain, 0.001f, 0.16f);
    const float nl = std::clamp(m.nonlinearity, 0.0f, 4.0f);
    switch (m.archetype) {
    case AudioMaterialArchetype::Modal:
        pushParam(g, t, "impShp.drive", 1.0f + 1.8f * nl * (0.4f + 0.6f * H));
        pushParam(g, t, "slImp.rate", std::clamp(65.0f + 95.0f * H, 25.0f, 190.0f));
        pushParam(g, t, "frImp.rate", std::clamp(m.crackleRateHz / std::pow(sz, 0.2f), 45.0f, 220.0f));
        pushParam(g, t, "resIn.inputs.3.weight", resCouple * 0.55f);
        pushParam(g, t, "resIn.inputs.4.weight", resCouple * 0.28f);
        pushParam(g, t, "resIn.inputs.5.weight", fracCouple);
        break;
    case AudioMaterialArchetype::Masonry:
        pushParam(g, t, "subLp.cutoff", subCut);
        pushParam(g, t, "subShp.drive", 1.15f + 2.2f * nl);
        pushParam(g, t, "impImp.rate", std::clamp(m.crackleRateHz * 1.45f, 45.0f, 260.0f));
        pushParam(g, t, "slImp.rate", std::clamp(110.0f + 90.0f * H, 45.0f, 230.0f));
        pushParam(g, t, "frImp.rate", std::clamp(m.crackleRateHz / std::pow(sz, 0.2f), 35.0f, 220.0f));
        pushParam(g, t, "fr.decay", std::clamp(0.14f + 0.08f * std::sqrt(sz), 0.08f, 0.45f));
        pushParam(g, t, "resIn.inputs.2.weight", resCouple * 0.80f);
        pushParam(g, t, "resIn.inputs.3.weight", resCouple * 0.45f);
        pushParam(g, t, "resIn.inputs.4.weight", fracCouple);
        break;
    case AudioMaterialArchetype::Sheet:
        pushParam(g, t, "shFold.drive", 0.72f + 1.55f * nl);
        pushParam(g, t, "shHp.cutoff", std::clamp(freq * 4.5f, 1050.0f, 4200.0f));
        pushParam(g, t, "slImp.rate", std::clamp(80.0f + 75.0f * H, 35.0f, 190.0f));
        pushParam(g, t, "resIn.inputs.3.weight", resCouple * 0.50f);
        pushParam(g, t, "resIn.inputs.4.weight", resCouple * 0.28f);
        break;
    case AudioMaterialArchetype::Brittle:
        pushParam(g, t, "frImp.rate", std::clamp(m.crackleRateHz / std::pow(sz, 0.15f), 50.0f, 260.0f));
        pushParam(g, t, "shardRes.freq", std::clamp(2900.0f / std::pow(sz, 0.3f), 1800.0f, 5200.0f));
        pushParam(g, t, "slImp.rate", std::clamp(110.0f + 85.0f * H, 50.0f, 210.0f));
        pushParam(g, t, "resIn.inputs.3.weight", resCouple * 0.40f);
        pushParam(g, t, "resIn.inputs.4.weight", resCouple * 0.22f);
        break;
    default:
        break;
    }
    return t;
}

broaudio::SynthTrigger AudioMaterialLibrary::buildClusterTrigger(uint16_t materialId,
                                                                 float eventRateHz,
                                                                 float energy,
                                                                 float meanSizeM,
                                                                 uint32_t seed) const {
    broaudio::SynthTrigger t;
    t.seed = seed;
    t.jitter = false;
    if (!clusterGraph_) return t;

    const AudioMaterialDesc& m = get(materialId);
    const float sz = std::clamp(meanSizeM, 0.08f, 10.0f);
    const auto& g = *clusterGraph_;
    pushParam(g, t, "cr.rate", std::clamp(eventRateHz, 1.0f, 220.0f));
    pushParam(g, t, "cr.length", std::clamp(0.004f + 0.012f * std::sqrt(sz), 0.002f, 0.06f));
    pushParam(g, t, "bp.cutoff", std::clamp(m.transientCutoffHz * 0.55f / std::pow(sz, 0.4f), 220.0f, 8000.0f));
    pushParam(g, t, "bp.q", std::clamp(0.9f + (1.0f - m.damping) * 2.5f, 0.8f, 4.0f));
    pushParam(g, t, "bed.cutoff", std::clamp(260.0f / std::pow(sz, 0.3f), 80.0f, 1200.0f));
    const float bedWeight = std::clamp(0.10f + 0.25f * std::min(1.0f, energy), 0.05f, 0.45f);
    pushParam(g, t, "out.inputs.1.weight", bedWeight);
    return t;
}

} // namespace bro::engine
