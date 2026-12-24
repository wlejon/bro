/**
 * =============================================================================
 * bro.ear - judge how a clip sounds, as numbers and pictures
 * =============================================================================
 *
 * Offline analysis of a finished clip, so a script (or an agent) can decide
 * whether one variant sounds better than another without listening:
 *
 *   bro.ear.measure(clip, opts?)          a report: timing, loudness, spectrum,
 *                                         tonality, and the pure partials that
 *                                         ring (the "sounds synthetic" signature)
 *   bro.ear.transcribe(clip, opts?)       the clip event by event: each hit's leading
 *                                         edge, attack click, octave levels and decays,
 *                                         and a one-line text per event
 *   bro.ear.load(clip, opts?)             the decoded samples, mono at the clip's rate
 *                                         (the decoder a Worker has)
 *   bro.ear.compare(clip, reference, opts?)  distance from a reference recording,
 *                                         overall and per component; lower = closer
 *   bro.ear.spectrogram(clipOrClips, opts?)  an RGBA image with labelled axes,
 *                                         several clips on one time and dB scale
 *   bro.ear.reference(spec)               what physics says a sphere or box dropped on a
 *                                         floor sounds like, with the contact, modes and notes
 *   bro.ear.check(clip, reference, opts?) how a clip differs from a reference, event
 *                                         against event, scaled by audibility
 *   bro.ear.readImpact(clip, opts?)       the physics an impact sounds like: stiffness,
 *                                         size, contact time, ringing, with 80% intervals
 *                                         and a misfit score
 *   bro.ear.cues(clip, opts?)             material (loss factor), modes vs formants,
 *                                         pitch glide, bounce timing vs levels
 *   bro.ear.loudness(clip, opts?)         loudness in sone / phon (ISO 532-1, stationary
 *                                         and time-varying) and sharpness in acum (DIN 45692)
 *   bro.ear.cochleagram(clipOrClips, opts?)  a picture shaped like hearing: specific
 *                                         loudness over Bark and time, N(t) under it
 *   bro.ear.decompose(clip, opts?)        the sound as SynthGraph parts (harmonic and
 *                                         noise: envelope, resonances, flutter, pitch)
 *                                         and the graph that plays them
 *   bro.ear.quality(clip, opts?)          what is wrong with a sound, from the signal
 *                                         alone: clipping, clicks, DC, aperiodic share,
 *                                         fold-back (aliasing), band balance; verdicts
 *   bro.ear.fit(graph, opts)              search a SynthGraph's parameters until
 *                                         its render meets a target (a reference,
 *                                         measurements, a scorer, CLAP prompts)
 *   bro.ear.spatial(clip, opts?)          where a stereo clip places its sound: time and
 *                                         level between the ears, how alike they are,
 *                                         the angle, over time
 *   bro.ear.loadClap(dir?)                the CLAP text-prompt scorer (ML builds
 *                                         only; see the section at the end)
 *   bro.ear.beat(audio, opts)             the beat's phase at a known period, a
 *                                         spectral- or energy-flux comb (ML builds
 *                                         only; bro.music.beat, music-endless-api.js)
 *
 * measure / transcribe / compare / spectrogram / reference / check / readImpact /
 * fit / loudness / cochleagram / quality / decompose live in broaudio (include/broaudio/ear/ear.h,
 * ear/check.h, ear/fit.h, ear/hearing.h, ear/quality.h, ear/decompose.h, reference/impact.h and reference/reader.h hold the C++
 * contract) and are
 * always built into `bro` and present in Worker realms. They run synchronously on the calling thread,
 * need no AudioContext and no audio device, and are DETERMINISTIC: the same
 * input gives the same numbers and the same pixels, so a loop of "generate a
 * variant, score it, keep the better one" is reproducible headless.
 *
 * CLIPS. Every `clip` argument is any of
 *   - a path string ("sfx/hit.wav"): decoded with the same loaders as
 *     AudioContext.decodeAudioFile (wav / flac / mp3 / ogg / opus), resolved
 *     like fs.* paths (relative to the app); a path the app may not read
 *     throws an Error with code 'EACCES' and `path` (spectrogram's `path`
 *     PNG asks to write the same way);
 *   - an AudioBuffer;
 *   - {samples: Float32Array, sampleRate, channels?}: interleaved samples,
 *     which is what decodeAudioFile and the bro.tts synthesizers return;
 *   - a bare Float32Array (mono), with `opts.sampleRate` giving its rate.
 * Multichannel clips are averaged to mono before analysis, except by `spatial`.
 *
 * UNITS. Times are seconds; levels are dBFS (0 dB = a full-scale sample for
 * peaks, the RMS of a full-scale square wave for RMS, so a full-scale sine is
 * 0 dB peak / -3 dB RMS; silence floors at -120); frequencies are Hz. A value
 * that does not exist for a clip (t60 of a sound that does not decay, LUFS of
 * silence) is null.
 *
 * @example
 *   // Keep the variant that is closest to a real recording.
 *   const ref = 'refs/marimba_c5.wav';
 *   let best = null;
 *   for (let i = 0; i < 20; i++) {
 *     const clip = renderVariant(i);                   // {samples, sampleRate}
 *     const d = bro.ear.compare(clip, ref);
 *     if (!best || d.score < best.d.score) best = { i, d, clip };
 *   }
 *   console.log('best', best.i, JSON.stringify(best.d));
 *   bro.ear.spectrogram([best.clip, ref], { labels: ['best', 'reference'],
 *                                           path: 'out/best_vs_ref.png' });
 *
 * @example
 *   // Is it ringing like a sine bell?
 *   const m = bro.ear.measure(clip);
 *   if (m.ringing.ringScore > 0.6)
 *     console.log('a few pure partials ring for', m.ringing.weightedRingTime.toFixed(2), 's',
 *                 'inharmonicity', m.ringing.inharmonicity.toFixed(2));
 */

// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * @typedef {string|AudioBuffer|Float32Array|{samples: Float32Array, sampleRate: number, channels?: number}} EarClip
 */

/**
 * @typedef {Object} EarMeasureOptions
 * @property {number} [sampleRate]      rate of a bare Float32Array clip
 * @property {number} [tailFloorDb=-60] the tail ends where the envelope stays below
 *                                      (envelope peak + tailFloorDb), or 6 dB over the
 *                                      noise floor, whichever is higher
 * @property {number} [maxPartials=8]   how many partials to list (strongest first)
 * @property {number} [slices=8]        how many equal slices the timeline has
 */

/**
 * One slice of the coarse timeline.
 * @typedef {Object} EarSlice
 * @property {number} time        slice start (s)
 * @property {number} duration
 * @property {number} rmsDb
 * @property {number} centroidHz  of the slice's average power spectrum
 * @property {number} flatness    ditto: 0 = pure tone .. ~1 = white noise
 * @property {number} tonality    tonal share of the slice's energy
 */

/**
 * A tracked sinusoidal partial: a spectral peak at least 15 dB over the
 * local median spectrum, continuous in frequency (within max(1 bin, 2.5 %))
 * from frame to frame for at least 60 ms (~100 ms analysis window). A
 * partial that stops and starts again (a repeated note) is two entries.
 * @typedef {Object} EarPartial
 * @property {number} freqHz          energy-weighted mean frequency
 * @property {number} peakDb          its loudest amplitude, dBFS (a sine of amplitude A reads
 *                                    20·log10 A; a fast decay reads up to ~1.5 dB low, the
 *                                    analysis window averaging over it)
 * @property {number} startTime
 * @property {number} peakTime
 * @property {number} endTime         last frame it is tracked in
 * @property {number} ringTime        peakTime to the last frame within 60 dB of peakDb
 * @property {number} decayRate       dB per second after the peak (least squares; 0 = steady)
 * @property {number|null} t60        60 / decayRate; null when it does not decay
 * @property {number} stabilityCents  energy-weighted frequency deviation
 * @property {number} energyShare     its energy / the whole clip's energy
 * @property {number|null} ratio      freqHz / ringing.f0Hz
 */

/**
 * The "a few pure tones ring on" summary. ringScore near 1 is a sparse set
 * of long-ringing, pure partials; with inharmonicity well above 0 as well
 * (partials that are not a harmonic series, like a free bar's 1 : 2.76 :
 * 5.40) it is the signature of a sound that reads as synthetic: a sine bell,
 * a modal xylophone model. Real acoustic hits usually spread their energy
 * over more partials and noise, so their sparsity and tonality are lower.
 * @typedef {Object} EarRinging
 * @property {number} count              distinct partial frequencies within 30 dB of the strongest
 * @property {number} sparsity           energy of the 3 strongest partial frequencies / all tonal energy
 * @property {number} strongestRingTime  ringTime of the most energetic partial
 * @property {number} weightedRingTime   energy-weighted mean ringTime of the counted partials
 * @property {number|null} f0Hz          the fundamental that best explains them as a harmonic series
 * @property {number} inharmonicity      0 = exact harmonics of f0Hz .. 1 = unrelated. Twice the
 *                                       amplitude-weighted mean distance of each partial's harmonic
 *                                       number from an integer; f0 candidates are f/k for the 3
 *                                       strongest partials and k = 1..6, costed at that distance
 *                                       + 0.05 per step of k
 * @property {number} ringScore          tonality × sparsity × min(1, weightedRingTime / 0.5 s)
 */

/**
 * The measure() report. The envelope is the RMS of 10 ms windows every 5 ms.
 * @typedef {Object} EarMeasurement
 * @property {number} sampleRate       the clip's own rate
 * @property {number} channels         before the mono mixdown
 * @property {number} duration
 * @property {number} peakTime         time of the largest |sample|
 * @property {number} envelopePeakTime time of the loudest envelope frame
 * @property {number} onsetTime        first envelope frame within 30 dB of the envelope peak
 * @property {number} attackTime       envelopePeakTime - onsetTime
 * @property {number} tailTime         envelopePeakTime to where the envelope stays below the
 *                                     tail threshold (see tailFloorDb)
 * @property {'floor'|'noise'|'end'} tailEnd  what ended the tail: the tailFloorDb level, the
 *                                     noise floor, or the end of the clip (still ringing)
 * @property {number|null} noiseFloorDb  10th percentile of the envelope, when it is at least
 *                                     20 dB under the peak and a plateau (the frames after the
 *                                     peak within 3 dB of it fall slower than 3 dB/s)
 * @property {number} decayRate        dB/s: slope of the Schroeder energy-decay curve from
 *                                     -5 dB to -35 dB (or 60 % of the tail's depth, if that is
 *                                     at least 15 dB); 0 when there is no such span
 * @property {number|null} t60         60 / decayRate (extrapolated reverberation-style T60)
 * @property {number} peakDb           sample peak
 * @property {number} envelopePeakDb   loudest 10 ms RMS
 * @property {number} rmsDb            whole-clip RMS
 * @property {number|null} lufs        ITU-R BS.1770-4 integrated loudness of the mono clip:
 *                                     K-weighted, 400 ms blocks at 75 % overlap, -70 LUFS
 *                                     absolute and -10 LU relative gates (one block when the
 *                                     clip is shorter than 400 ms). A full-scale 1 kHz sine
 *                                     reads -3.01. null when nothing passes the absolute gate.
 *                                     Under 400 ms its one block is the clip's energy over the
 *                                     clip's own length, so silence around the sound lowers
 *                                     it: judge short clips by lufsShort / loudness
 * @property {number|null} lufsShort   short-clip loudness, meaningful at any length: the
 *                                     loudest 100 ms window of the K-weighted signal (a clip
 *                                     under 100 ms counts as zero-padded to one window), LUFS
 *                                     units. Independent of silence around the sound, exactly
 *                                     +6.02 dB per doubling of level, a steady sound reads its
 *                                     lufs (the 1 kHz sine -3.01 even at 300 ms), and clicks
 *                                     shorter than 100 ms read by their energy (twice as long,
 *                                     ~+3 dB), as the ear integrates them. null under -70
 * @property {number|null} loudness    the loudness the ear judges by: lufsShort under 400 ms,
 *                                     lufs from 800 ms, and between them a blend in dB weighted
 *                                     by the duration (continuous in the clip's length).
 *                                     compare() normalises by it and fit() can target it
 * @property {number} centroidHz       spectral centroid of the long-term average power
 *                                     spectrum (frames within 60 dB of the loudest)
 * @property {number} flatness         spectral flatness (geometric / arithmetic mean power,
 *                                     30 Hz .. min(16 kHz, Nyquist)) of the same spectrum:
 *                                     ~0 for a tone, ~0.9+ for white noise
 * @property {number} tonality         share of the clip's energy in tracked partials (0..1)
 * @property {EarSlice[]} timeline     `slices` equal slices over the clip
 * @property {EarPartial[]} partials   strongest (by energy) first, at most maxPartials
 * @property {EarRinging} ringing
 */

/**
 * @typedef {Object} EarTranscribeOptions
 * @property {number} [sampleRate]       rate of a bare Float32Array clip
 * @property {number} [minGapSec=0.03]   onsets closer than this merge into one event
 * @property {number} [thresholdDb=-40]  an onset must reach within this of the clip's peak
 * @property {number} [maxEvents=32]
 */

/**
 * One octave band of an event. The event's span is split into octaves at
 * 63, 125, 250, 500, 1k, 2k, 4k, 8k and 16k Hz by a zero-phase partition of
 * its spectrum (raised-cosine crossovers from one centre to the next; the
 * lowest band reaches down to DC, the highest up to Nyquist), so a band's
 * time resolution is what an octave allows: ~30 ms at 63–125 Hz, under 1 ms
 * from 2 kHz. A band above the clip's Nyquist reads levelDb -120, t60 null.
 * @typedef {Object} EarBandDecay
 * @property {number} centerHz
 * @property {number} levelDb    the band's share of the event's energy, dB (the bands sum to 0 dB)
 * @property {number} attackDb   the band's share of the attack window's energy, dB
 * @property {number|null} t60   Schroeder decay of the band from its loudest 10 ms, fitted from
 *                               -5 to -25 dB (or as far as the band falls above its floor, when
 *                               that spans >= 10 dB); the floor is the band's quietest 10 ms after
 *                               its peak, no lower than 80 dB under the loudest band. null when the
 *                               band's peak is within 20 dB of that floor
 * @property {number} decayRate  dB/s, the fitted slope (0 without a fit)
 */

/**
 * One event (an impact, a note, a swell). Events start where a ripple-free
 * envelope (the largest |sample| per 0.5 ms, held over 20 ms) reaches
 * thresholdDb of the clip's peak and stands 10 dB above the lowest it fell
 * to since the previous event's peak; a ring that does not rise again 10 dB
 * is one event. An event spans from 0.5 ms before its onset to 0.5 ms before
 * the next event's onset (or the clip's end). The attack window is onset
 * - 0.5 ms .. onset + 5 ms; its spectrum (and the body's) is of the window
 * with 2 ms half-cosine tapers outside it, so cutting through a low swing
 * does not fake high-frequency energy.
 * @typedef {Object} EarEvent
 * @property {number} onsetTime         first sample at 10% of the event's peak amplitude (or twice
 *                                      the level the previous event had decayed to, if higher)
 * @property {number} peakTime          the event's largest |sample|
 * @property {number} riseTime          10% -> 90% of the peak, seconds: the leading edge's sharpness
 *                                      (a rock on concrete is well under 1 ms)
 * @property {number} peakDb            sample peak, dBFS
 * @property {number} energyDb          10·log10(Σx² / sampleRate): dBFS RMS over a 1 s equivalent
 * @property {number} duration          onset to where the event falls 60 dB below its peak (or its end)
 * @property {number} attackCentroidHz  spectral centroid of the attack window
 * @property {number} bodyCentroidHz    spectral centroid of onset + 5 ms .. onset + 100 ms (or the
 *                                      event's end); 0 when that is empty
 * @property {number} attackHighDb      energy above 2 kHz in the attack window / the event's
 *                                      energy, dB: the click (a bright crack reads ~-10, none < -40)
 * @property {number} lowShareDb        energy below 200 Hz / the event's energy, dB
 * @property {number} tonality          tonal share of the event's energy (0..1)
 * @property {EarBandDecay[]} bands     9 octave bands, 63 Hz .. 16 kHz
 * @property {EarPartial[]} partials    tracked partials inside the event (clip times; energyShare of
 *                                      the event), strongest first, at most 6
 * @property {string} text              one line: see EarTranscript.text
 */

/**
 * @typedef {Object} EarTranscript
 * @property {number} sampleRate
 * @property {number} duration
 * @property {EarEvent[]} events  in time order
 * @property {string} text        a header line ("transcript 48000 Hz 0.500 s 1 event") and one line
 *                                per event, e.g.
 *   t=0.100s peak -4.4dBFS rise 0.08ms dur 0.040s attack 3.0kHz body 3.0kHz hi(>2k) -1dB
 *   lo(<200) -24dB tonal 0.00 | bands 63:-27 125:-27 ... 4k:-2 8k:-29 16k:-53 | t60 2k:0.041
 *   4k:0.041 | partials none
 *                                (on one line). bands lists the bands below Nyquist as label:levelDb;
 *                                t60 lists the bands that have one and a levelDb of at least -30 dB;
 *                                partials lists freq(t60), "-" for one that does not decay
 */

/**
 * @typedef {Object} EarCompareOptions
 * @property {number} [sampleRate]    rate of bare Float32Array clips
 * @property {boolean} [align=true]   align the onsets before comparing
 * @property {number} [maxShift=0.05] seconds of refinement around the onset alignment
 * @property {{envelope?: number, spectrum?: number, tonality?: number}} [weights]
 *                                    component weights of `score`
 *                                    (default 0.35 / 0.45 / 0.20)
 */

/**
 * compare() result. Both clips are brought to the lower of their two sample
 * rates (broaudio's polyphase resampler), each normalised to -23 on one
 * loudness scale for both (Measurement.loudness's blend weighted by the
 * *shorter* clip's duration: lufsShort when either clip is under 400 ms, lufs
 * when both are 800 ms or longer; -23 dBFS RMS when either has none), so
 * level never counts, and a short click and the same click with silence
 * after it are equally loud, and
 * onset-aligned (first envelope frame within 30 dB of its peak, then the
 * lag within ±maxShift with the smallest envelope distance). Lengths may
 * differ: the shorter clip counts as silence past its end, so ringing
 * longer or shorter than the reference is a real difference. Components are
 * dimensionless: ~0 is a match, ~1 is "very different" (they may exceed 1).
 * @typedef {Object} EarComparison
 * @property {number} score           weights.envelope·envelope + weights.spectrum·spectrum
 *                                    + weights.tonality·tonality (0.35 / 0.45 / 0.20);
 *                                    0 for a clip against itself
 * @property {number} envelope        envelopeDb / 30
 * @property {number} spectrum        (spectrogramDb + ltasDb) / 2 / 20
 * @property {number} tonality        0.5·|tonalityDiff| + 0.3·min(1, |log2 ringTimeRatio| / 2)
 *                                    + 0.2·|inharmonicityDiff|
 * @property {number} sampleRate      the rate the comparison ran at
 * @property {number} offsetTime      how much later the clip starts than the reference (s)
 * @property {number} loudnessDiffDb  clip loudness - reference loudness on that scale, before
 *                                    normalisation
 * @property {'lufs'|'lufsShort'|'blend'|'rms'} loudnessScale  the scale loudnessDiffDb and the
 *                                    normalisation used
 * @property {number} envelopeDb      mean |difference| of the two peak-relative envelopes
 *                                    (floored at -60 dB) over frames where either is above the floor
 * @property {number} spectrogramDb   mean |difference| of 40-band mel spectrograms (40 Hz ..
 *                                    min(16 kHz, Nyquist), dB floored 80 dB under the louder
 *                                    clip), over frames where either is within 60 dB of its peak
 * @property {number} ltasDb          mean |difference| of the 40-band long-term spectra, each
 *                                    normalised to its own total power (spectral balance alone)
 * @property {number} centroidRatio   clip centroid / reference centroid (>1 = brighter)
 * @property {number} tonalityDiff    clip tonality - reference tonality (>0 = more tonal)
 * @property {number} ringTimeRatio   (clip ringing.weightedRingTime + 0.05) / (reference's + 0.05)
 * @property {number} inharmonicityDiff
 * @property {number} durationDiff    clip tail end - reference tail end, after alignment (s)
 */

/**
 * @typedef {Object} EarSpectrogramOptions
 * @property {number} [sampleRate]         rate of bare Float32Array clips
 * @property {number} [width=800]          plot width of each panel, px
 * @property {number} [height=256]         plot height of each panel, px
 * @property {'stack'|'side'} [layout='stack']  panels one above another (times line up
 *                                         vertically) or side by side
 * @property {'log'|'mel'|'linear'} [scale='log']  frequency axis
 * @property {number} [minHz=30]           bottom of a log / mel axis (linear starts at 0)
 * @property {number} [maxHz]              top of the axis; default the lowest Nyquist of the clips
 * @property {number} [dbRange=80]         colour span below the top of the scale
 * @property {number} [maxDb]              top of the colour scale, dBFS; default the loudest bin of
 *                                         all clips, so every panel shares one scale
 * @property {number} [fftSize]            default ~43 ms at the clip's rate (2048 at 44.1/48 kHz)
 * @property {number} [fontScale=2]        pixel size of the 5x7 label font (1..4)
 * @property {string[]} [labels]           a title per clip (default: a path's file name, else "clip N");
 *                                         each panel's title also shows its duration
 * @property {string} [path]               also write a PNG here (through bro.image.encodePngFile
 *                                         when present, else a built-in uncompressed writer),
 *                                         resolved like fs.* paths
 */

/**
 * spectrogram() result: ImageData-shaped (width, height, data), plus where
 * each panel's plot area is and the shared scales. Colours are magma
 * (black = dbRange under the top, pale yellow = top). The time axis spans
 * 0 .. duration (the longest clip) in every panel with seconds labels and a
 * trailing "s"; a shorter clip's panel is hatched grey after its end. The
 * frequency axis is labelled in Hz (100, 1k, 10k), the colour bar in dBFS.
 * @typedef {Object} EarSpectrogram
 * @property {number} width
 * @property {number} height
 * @property {Uint8ClampedArray} data   RGBA, row-major, top row first
 * @property {number} duration
 * @property {number} minHz
 * @property {number} maxHz
 * @property {number} minDb
 * @property {number} maxDb
 * @property {{label: string, x: number, y: number, width: number, height: number,
 *             duration: number, sampleRate: number}[]} panels
 * @property {string} [path]            present when a PNG was written
 */

/**
 * An isotropic elastic material for bro.ear.reference: a name (granite, alias
 * stone; concrete; steel, alias sheet_metal; glass; oak, alias wood;
 * aluminium; brick; marble; rubber) or the constants, a `name` filling the
 * ones left out.
 * @typedef {string|{name?: string, youngPa?: number, poisson?: number, density?: number,
 *                   lossFactor?: number, yieldPa?: number}} EarMaterial
 *   lossFactor: structural loss factor eta (a mode at f rings t60 = 2.2 / (eta f) s).
 *   yieldPa: the limiting (peak) contact pressure past which the contact flows or crushes; 0 = never.
 */

/**
 * @typedef {Object} EarReferenceSpec
 * @property {'sphere'|'box'} [shape='sphere']  'box': a rectangular solid (block, beam, slab, pane)
 * @property {EarMaterial} material
 * @property {EarMaterial} [floor='concrete']
 * @property {number} [radius]               m; required for a sphere, a TypeError for a box
 * @property {number[]} [size]               [lx, ly, lz] m; required for a box, a TypeError for a sphere
 * @property {number} [mass]                 kg; default density x volume. A scene's mass may differ: give it,
 *                                           and the result notes the mismatch
 * @property {number} [speed]                impact speed, m/s (a box: the centre's downward speed)
 * @property {number} [dropHeight]           fall before contact, m (instead of speed)
 * @property {number} [restitution]          0..1 adds a damping term so the contact ends at that restitution;
 *                                           left out, the restitution is whatever the contact law gives
 * @property {number} [maxImpacts]           bounces simulated; default 1 for a sphere, 20 for a box (a box
 *                                           also stops once it has too little energy left to bounce 5 cm/s)
 * @property {{distance?: number, elevationDeg?: number, azimuthDeg?: number}} [observer]  from the contact
 *                                           point (a box: the floor point under its centre); default 1 m
 *                                           at 45°; azimuthDeg (box only) about the vertical from world x
 * @property {boolean} [floorMirror=true]    the floor reflects (false: the body alone in free air)
 * @property {number} [duration=2]           s
 * @property {number} [sampleRate=48000]
 * @property {number} [maxModeHz=22000]
 * @property {number} [maxModes]              a sphere: 0 = every mode below maxModeHz, > 0 only the lowest
 *                                            this many (a soft or large sphere has hundreds, and each costs
 *                                            time); a box: the lowest this many, 1..400, default 40
 * @property {number[]} [orientation]        box: unit quaternion [w, x, y, z], body to world, at first touch;
 *                                           the default (identity) lands flat on the box's -z face
 * @property {number[]} [rotationDeg]        box, instead of orientation: [rx, ry, rz], degrees about the world
 *                                           x, then y, then z axes
 * @property {number[]} [angularVelocity]    box: [x, y, z] rad/s, world frame, at first touch
 * @property {number} [edgeRadius]           box: radius of curvature of its corners and edges, m: each contact
 *                                           cap's Hertz radius; default 3 mm, or a quarter of the smallest
 *                                           dimension if less (a pane)
 * @property {number} [edgeSpacing=0.02]     box: between contact caps along an edge, m (the corners always
 *                                           have one); 0 = corners only. A flat landing bears on the caps
 *                                           along the face's rim, so its stiffness grows with their number
 * @property {number} [maxContactTime=0.3]   box: s of touching in all, past which it is taken to have settled
 */

/**
 * @typedef {Object} EarReferenceContact
 * @property {number} time            first touch, s
 * @property {number} duration        s (a box: until 0.2 ms pass with no contact cap pushing)
 * @property {number} approachSpeed   m/s (a box: its centre's downward speed at touch; negative if rising)
 * @property {number} reboundSpeed    m/s (a box: its centre's upward speed at separation, 0 if still falling)
 * @property {number} restitution     a box: sqrt(rigid kinetic energy after / before), rotation included
 *                                    (above 1 when gravity does work through a long rocking contact)
 * @property {number} peakForce       N (a box: the total floor force)
 * @property {number} maxIndent       m (a box: its most indented cap)
 * @property {number} contactRadius   m, at the peak
 * @property {number} meanPressure    Pa
 * @property {boolean} yielded        went past the limiting contact pressure
 * @property {number} plasticWork     J lost in the contact
 * @property {number} modalEnergy     J left ringing in the body when it separates
 * @property {number} forceBandHz     where the force pulse's spectrum falls 20 dB under its DC value (first contact only)
 */

/**
 * @typedef {Object} EarReference
 * @property {'sphere'|'box'} shape
 * @property {number[]} [size]           a box's [lx, ly, lz], m
 * @property {{samples: Float32Array, sampleRate: number, channels: number}} pressure
 *   sound pressure in pascals at the observer (so 0 dBFS in measure() reads 94 dB SPL)
 * @property {{samples: Float32Array, sampleRate: number, channels: number}} rigid  the sphere's sudden stop
 * @property {{samples: Float32Array, sampleRate: number, channels: number}} modal  its vibration modes
 * @property {{samples: Float32Array, sampleRate: number, channels: number}} force
 *   the first contact's force in newtons, touch to separation, at 8 x sampleRate
 * @property {number} sampleRate
 * @property {number} peakPa
 * @property {number} peakSplDb
 * @property {number} rigidEnergyShare   of the pressure energy
 * @property {number} massUsed
 * @property {number} speedUsed
 * @property {EarMaterial} material      the constants used
 * @property {EarMaterial} floor
 * @property {EarReferenceContact[]} contacts
 * @property {{degree: number, overtone: number, freqHz: number, modalMass: number, t60: number,
 *             energy: number, radiatedPeakPa: number, radiatedEnergyShare: number}[]} modes
 *   the sphere's axisymmetric spheroidal modes, lowest first; energy after the first contact; the
 *   radiated figures are each mode's free ring after the contacts. For a box: degree is the mode's
 *   parity class (bit 0 set = odd under the x = 0 mirror, bit 1 y, bit 2 z), overtone its rank in
 *   that class, modalMass for its shape scaled to unit largest surface displacement
 * @property {{hertzDuration: number, hertzPeakForce: number, hertzMeanPressure: number,
 *             yieldSpeed: number, effectiveModulus: number, materialMass: number, massRatio: number,
 *             lowestModeHz: number, contactToModePeriod: number}} predictions
 *   closed forms before simulating; contactToModePeriod = first contact duration x lowest mode
 *   frequency (well above 1: the modes barely ring)
 * @property {string[]} notes            what was assumed or looks off (mass vs size, yield, what is left out)
 * @property {string} text               all of the above as a short report
 */

/**
 * @typedef {Object} EarCheckOptions
 * @property {number} [clipEvent]        which event of the clip to compare (default the loudest)
 * @property {number} [referenceEvent]   which event of the reference (default the loudest)
 * @property {number} [sampleRate]       for bare Float32Array clips
 */

/**
 * @typedef {Object} EarFinding
 * @property {string} feature    rise, attackCentroid, bodyCentroid, attackHigh, lowShare, band<Hz>,
 *                               t60_<Hz>, duration, tonality or events
 * @property {number|null} clip
 * @property {number|null} reference
 * @property {number|null} difference  octaves for frequencies, log2 ratio for times, dB for levels
 * @property {number|null} severity    difference / its audibility threshold
 * @property {boolean} audible         |severity| >= 1
 * @property {string} message
 */

/**
 * @typedef {Object} EarCheck
 * @property {EarFinding[]} findings     every compared feature, worst first
 * @property {number} audible            how many are audible
 * @property {string} text               the audible findings, one line each with its severity, then a
 *                                       reference() result's notes
 * @property {string} clipTranscript     transcribe(clip).text
 * @property {string} referenceTranscript
 */

/**
 * @typedef {Object} EarReadImpactOptions
 * @property {string} [weights]          a reader file, resolved like a clip path; default the reader in data/impact_reader.bin of the
 *   broaudio tree bro was built from (pass a path where that tree is not present)
 * @property {boolean} [levelTrusted]    the clip is sound pressure in pascals at 1 m, as reference()'s
 *   pressure is, so its absolute level means something: adds speed and energy (default false)
 * @property {number} [sampleRate]       for bare Float32Array clips
 */

/**
 * One quantity in natural units: the reader's central value and its 80% interval.
 * @typedef {Object} EarImpactQuantity
 * @property {number} value   the median (exp of the mean for a quantity read in logs)
 * @property {number} low
 * @property {number} high
 */

/**
 * @typedef {Object} EarImpactQuantities
 * @property {EarImpactQuantity} lowestModeHz  the sphere's slowest vibration mode
 * @property {EarImpactQuantity} contactTime   s, the first contact's duration
 * @property {EarImpactQuantity} radius        m
 * @property {EarImpactQuantity} waveSpeed     m/s, sqrt(Young's modulus / density)
 * @property {EarImpactQuantity} lossFactor    the material's structural loss factor (t60 = 2.2 / (eta f))
 * @property {EarImpactQuantity} youngPa       Young's modulus, Pa (stiffness)
 * @property {EarImpactQuantity} mass          kg
 * @property {EarImpactQuantity} restitution   rebound speed / impact speed
 * @property {EarImpactQuantity} ringingShare  share of the sound energy in the modes' ringing (vs the
 *   contact's click)
 * @property {EarImpactQuantity} [speed]       m/s at impact; only with levelTrusted
 * @property {EarImpactQuantity} [energy]      J at impact; only with levelTrusted
 */

/**
 * @typedef {Object} EarImpactLabel
 * @property {string} label      the reader's label: logLowestMode, logContact, logRadius, logWaveSpeed,
 *   logLoss, logYoung, logMass, restitution, modalShare, logSpeed, logEnergy (logs natural, SI units)
 * @property {number} mean       in the label's units; for restitution and modalShare the median
 * @property {number} sd         in the units the network models (logit units for restitution and modalShare)
 * @property {number} low        the 80% interval, in the label's units
 * @property {number} high
 * @property {boolean} reported  false for speed and energy without a trusted level
 */

/**
 * @typedef {Object} EarImpactReading
 * @property {boolean} ok                false for a silent clip (no quantities, no labels)
 * @property {number} misfitPercentile   0..100: where the clip falls among held-out drops for its
 *   distance from the training drops (the larger of two: the network's last hidden layer under
 *   their Mahalanobis distance, and the grid's residual outside the training grids' principal
 *   components); about 50 for a typical drop, 99+ when no drop the reader was trained on sounds
 *   like the clip and the quantities are extrapolation
 * @property {boolean} levelUsed
 * @property {number|null} levelDb       the clip's energy, 10 log10(sum p^2 / rate)
 * @property {EarImpactQuantities} quantities
 * @property {EarImpactLabel[]} labels   the raw estimates, in the reader's order
 * @property {string} text               the misfit and the quantities, one line each with the interval
 */

// ── Namespaces ───────────────────────────────────────────────────────────────

/**
 * Measure one clip.
 * @param {EarClip} clip
 * @param {EarMeasureOptions} [opts]
 * @returns {EarMeasurement}
 * @throws {TypeError} for a value that is not a clip, or a bare Float32Array without opts.sampleRate
 * @throws {Error} when a path does not decode
 *
 * @example
 *   const m = bro.ear.measure('sfx/bell.wav');
 *   console.log(m.lufs, m.tailTime, m.t60, m.tonality);
 *   for (const p of m.partials) console.log(p.freqHz.toFixed(1), p.ringTime.toFixed(2), p.ratio);
 */
bro.ear.measure = function(clip, opts) {};

/**
 * The clip event by event, in the terms a listener judges a hit by: how
 * sharp each leading edge is, whether its first milliseconds carry a
 * high-frequency click, where its energy sits by octave and how long each
 * octave rings. measure() summarises the whole clip (one centroid, one
 * T60), which hides the ~10 ms where a material's identity lives.
 * @param {EarClip} clip
 * @param {EarTranscribeOptions} [opts]
 * @returns {EarTranscript}
 * @throws {TypeError} for a value that is not a clip, or a bare Float32Array without opts.sampleRate
 * @throws {Error} when a path does not decode
 *
 * @example
 *   const t = bro.ear.transcribe('out/stone_on_concrete.wav');
 *   console.log(t.text);
 *   for (const e of t.events)
 *     if (e.riseTime > 0.002 || e.attackHighDb < -30) console.log('no crack at', e.onsetTime);
 */
bro.ear.transcribe = function(clip, opts) {};

/**
 * A decoded clip.
 * @typedef {Object} EarLoadedClip
 * @property {Float32Array} samples  mono (multichannel input averaged)
 * @property {number} sampleRate     the file's own rate; not resampled
 * @property {number} channels       always 1
 * @property {number} duration       seconds
 */

/**
 * The clip as every analysis here sees it: decoded and mixed to mono at its
 * own rate. In a Worker this is the decoder (AudioContext.decodeAudioFile is
 * main-thread only).
 * @param {EarClip} clip
 * @param {{sampleRate?: number}} [opts]  the rate of a bare Float32Array clip
 * @returns {EarLoadedClip}
 * @throws {TypeError} for a value that is not a clip, or a bare Float32Array without opts.sampleRate
 * @throws {Error} when a path does not decode
 *
 * @example
 *   const { samples, sampleRate } = bro.ear.load('refs/voice.flac');
 *   const xvector = qwen.embedSpeaker(samples, sampleRate);
 */
bro.ear.load = function(clip, opts) {};

/**
 * How far `clip` is from `reference`. Lower is closer; the components say
 * what differs (envelope = timing and decay shape, spectrum = timbre and
 * balance, tonality = how pure and how long-ringing the partials are) and
 * the detail fields say in which direction.
 * @param {EarClip} clip
 * @param {EarClip} reference
 * @param {EarCompareOptions} [opts]
 * @returns {EarComparison}
 *
 * @example
 *   const d = bro.ear.compare(variant, 'refs/real_knock.wav');
 *   if (d.ringTimeRatio > 1.5) console.log('rings too long');
 *   if (d.centroidRatio > 1.3) console.log('too bright');
 */
bro.ear.compare = function(clip, reference, opts) {};

/**
 * Draw one clip, or several on one shared time, frequency and dB scale.
 * @param {EarClip|EarClip[]} clipOrClips
 * @param {EarSpectrogramOptions} [opts]
 * @returns {EarSpectrogram}
 *
 * @example
 *   const img = bro.ear.spectrogram([variant, ref], { labels: ['variant', 'ref'],
 *                                                     path: 'out/compare.png' });
 *   // or draw it: ctx.putImageData(new ImageData(img.data, img.width, img.height), 0, 0);
 */
bro.ear.spectrogram = function(clipOrClips, opts) {};

/**
 * What physics says a solid sphere dropped onto a floor sounds like: a
 * reference to judge a designed or realtime sound against, computed rather
 * than recorded, with every stage kept so the result says why. The contact
 * is elastic-plastic (Hertz up to the softer material's limiting contact
 * pressure, Thornton's model past it, so the restitution is predicted),
 * integrated with the sphere's rigid motion and its exact spheroidal
 * vibration modes; the sound is the exact pressure the sphere radiates as it
 * stops and as each mode rings, with the floor as a rigid mirror. Left out:
 * the floor's own vibration, friction, fracture and crushing noise, rolling.
 * Takes well under a second for a 2 s result.
 *
 * With shape 'box' it is a rectangular solid (block, beam, slab, pane) that
 * can land flat, on an edge or on a corner, bounce and rock: a rigid body in
 * 6 DOF with its free-free elastic modes from finite elements (27-node
 * bricks; the lowest maxModes), touching the floor through Thornton caps of
 * radius edgeRadius at its corners and every edgeSpacing along its edges (a
 * face lying flat bears on its rim; no friction). Its sound blends two
 * limits: below ka 0.5 (a = half its largest side) the compact monopole and
 * dipole (the air it carries along from potential flow), above ka 2 each
 * face that faces the observer as a baffled piston (Rayleigh); narrow faces
 * (a beam's sides, a pane's edges) come out louder than a free body's there,
 * most below the coincidence frequency; a face turned to the floor nearly
 * cancels the opposite one through the floor's mirror at low frequency, so a
 * slab lying flat rings about 10 dB under its free-field level. A
 * 40-mode stone slab with the defaults (2 s, up to 20 contacts) takes 2 to 3 s; a
 * pane or thin sheet tumbling through its contacts up to about 8 s. A note
 * says when maxImpacts stopped a body still moving.
 * @param {EarReferenceSpec} spec
 * @returns {EarReference}
 * @throws {TypeError} for a missing radius (sphere) or size (box) or material, an unknown material
 *   name, or a field of the other shape
 * @throws {RangeError} for a spec the simulation rejects (radius, speed, observer inside the body, ...)
 *
 * @example
 *   const ref = bro.ear.reference({ material: 'stone', floor: 'concrete', radius: 0.34, mass: 14, dropHeight: 2.1 });
 *   console.log(ref.text);   // contacts, the loudest modes, notes such as "the contact is plastic"
 *   console.log(bro.ear.check(myStoneClip, ref).text);
 * @example
 *   // a granite slab landing on one corner
 *   const slab = bro.ear.reference({ shape: 'box', material: 'granite', size: [0.4, 0.3, 0.03],
 *                                    rotationDeg: [10, -12, 0], dropHeight: 0.5 });
 */
bro.ear.reference = function(spec) {};

/**
 * How `clip` differs from `reference`, one event of each (the loudest by
 * default) compared feature by feature from their transcripts: leading
 * edge, attack and body centroids, the attack's energy above 2 kHz, the
 * share below 200 Hz, each octave's level and decay, length and tonality.
 * Each finding is scaled by a rough audibility threshold (a factor of 2 in
 * rise time, a fifth of an octave, 3–4 dB, 30 % in decay, 0.15 tonal
 * share). Loudness is not compared. `reference` may be a reference() result,
 * whose pressure is used and whose notes are appended to the text.
 * @param {EarClip} clip
 * @param {EarClip|EarReference} reference
 * @param {EarCheckOptions} [opts]
 * @returns {EarCheck}
 *
 * @example
 *   const c = bro.ear.check(bro.audio.renderReplay(capture), bro.ear.reference(spec));
 *   if (c.audible) console.log(c.text);  // e.g. "[5.4] 63 Hz octave -3 dB vs -24 dB of the event: 22 dB too strong"
 */
bro.ear.check = function(clip, reference, opts) {};

/**
 * What sphere drop an impact sound is: a small trained network that reads
 * the clip's onset-aligned band-energy grid (24 critical bands by 16
 * log-spaced frames over the first 450 ms) as the physics of a solid sphere
 * dropped on concrete, the reference() model, and says how sure it is. Use
 * it as a sensor: is this hit stiff stone or soft rubber, how big, how long
 * the contact, how much of it rings. Each quantity comes with an 80%
 * interval (calibrated on held-out drops); the quantities sounds pin down
 * are the lowest mode, contact time, radius, wave speed, loss factor,
 * stiffness, mass, restitution and ringing share. Density, Poisson's ratio
 * and hollowness are not read: drops that sound alike disagree on them.
 * Speed and energy need the absolute level, so they are only read with
 * `levelTrusted`. The reader was trained on clean drops and on the same
 * drops heard the way a recording of a game's mix hears them: rendered as
 * audio through random listening chains (1-15 m with air absorption, early
 * reflections and a reverb tail, pan, head shadow or HRTF mixed to mono,
 * mild EQ, quieter other impacts and a noise bed, a limiter or clipping,
 * 44.1/48 kHz, 16-bit), so a drop recorded from bro's live mix reads as a
 * drop, with wider intervals where the chain hides what it says. It knows
 * one drop at a time. Noise bursts and white or pink noise read with a high
 * misfitPercentile; steady tones, brown noise and sweeps often read in the
 * 60s to 90s (a low, lightly damped mode in a reverberant room is nearly a
 * steady tone), so a middling misfit does not make a clip a drop. Where the
 * misfit is high the quantities mean little. The first call loads the reader file; later calls with the same
 * file reuse it.
 * @param {EarClip} clip
 * @param {EarReadImpactOptions} [opts]
 * @returns {EarImpactReading}
 * @throws {TypeError} for a missing clip or a weights option that is not a string
 * @throws {RangeError} when the reader file cannot be read
 *
 * @example
 *   const r = bro.ear.readImpact('sfx/stone_drop.wav');
 *   console.log(r.text);
 *   if (r.misfitPercentile < 95 && r.quantities.youngPa.value < 1e8) console.log('reads as soft');
 *   const ref = bro.ear.reference({ material: 'rubber', radius: 0.05, speed: 2 });
 *   bro.ear.readImpact(ref.pressure, { levelTrusted: true }).quantities.speed;  // {value, low, high} in m/s
 */
bro.ear.readImpact = function(clip, opts) {};

/**
 * @typedef {Object} EarCuesPartial
 * @property {number} freqHz
 * @property {number} t60          seconds to fall 60 dB
 * @property {number} lossFactor   2.2 / (freqHz · t60)
 * @property {number} levelDb      its peak, dB under the event's strongest partial
 */

/**
 * @typedef {Object} EarCuesBounce
 * @property {number} time              its onset, s
 * @property {number} peakDb            its peak, dBFS
 * @property {number} gapBefore         since the previous hit's onset, s (0 for the first)
 * @property {number} impliedSpeed      m/s into this hit by gravity (g · gap / 2); 0 for the first
 * @property {number} impliedHeight     m, the rebound height that flight means
 * @property {number} levelChangeDb     its peak against the previous hit's
 * @property {number} expectedChangeDb  20·log10 of the speed ratio (0 before the third hit)
 */

/**
 * @typedef {Object} EarCues
 * @property {EarCuesPartial[]} partials  ringing partials of the loudest event within 40 dB of its strongest
 * @property {number} lossFactor          their level-weighted median; 0 when nothing rings long enough
 * @property {string} material            'metal or glass' (< 0.002), 'stone or ceramic' (< 0.01), 'wood' (< 0.03), 'plastic or rubber', or ''
 * @property {number} resonantShare       0..1: the body's energy (5–150 ms after onset) in bins 10 dB over the third-octave median
 * @property {number} resonanceBands      separate narrow peaks 15 dB over that median, within 30 dB of the strongest
 * @property {number[]} resonanceHz       their frequencies, strongest first
 * @property {{freqHz:number, prominenceDb:number}[]} formants  broad peaks of the third-octave envelope 4 dB or more over its two-octave trend, most prominent first
 * @property {number} glideOctaves        the dominant frequency's drift over the first 80 ms (while within 20 dB of the loudest frame)
 * @property {number} glideStartHz
 * @property {number} glideEndHz
 * @property {EarCuesBounce[]} bounces    every event, in time order
 * @property {number} impliedRestitution  median ratio of successive gaps (0 with fewer than three hits)
 * @property {number} bounceMismatchDb    rms of levelChangeDb − expectedChangeDb from the third hit on (0 if too few)
 * @property {string} text                a few lines in words
 */

/**
 * Cues listeners use to tell what made an impact, read straight off the
 * clip with no physical model: the loss factor of each ringing partial
 * (material), narrow modes against broad formants against a smooth
 * spectrum (something ringing, a hollow or cupped colour, a solid stop),
 * a pitch glide in the first 80 ms, and for several hits, the speeds and
 * restitution their timing implies under gravity against how their
 * levels fall.
 * @param {EarClip} clip
 * @param {{sampleRate?: number}} [opts]  the rate of a bare sample array
 * @returns {EarCues}
 *
 * @example
 *   console.log(bro.ear.cues('sfx/stone_drop.wav').text);
 *   // material: loss factor 0.0036 over 5 ringing partials, like stone or ceramic
 *   // resonances: 11% of the body in narrow peaks, 4 separate bands (...): no narrow modes
 */
bro.ear.cues = function(clip, opts) {};

// ── bro.ear.loudness / cochleagram - hearing models ─────────────────────────
//
// Perceptual measurements on standardised scales, from broaudio
// (include/broaudio/ear/hearing.h):
//   - loudness in sone and loudness level in phon by Zwicker's model as
//     ISO 532-1:2017 specifies it, both methods: stationary (N, LN, the
//     specific loudness N'(z) over 0.1 .. 24 Bark) and time-varying (the
//     loudness envelope N(t) every 2 ms, Nmax, N5, each event's peak). It is
//     a port of the standard's Annex A.4 program and agrees with it to float
//     precision on all 25 Annex B test signals;
//   - sharpness in acum per DIN 45692, from the specific loudness;
//   - the cochleagram: N'(z, t) as a picture, critical-band rate against
//     time, the envelope N(t) under it.
// Loudness in sone is not measure().loudness (that is LUFS, a level meter);
// sone doubles when a sound is heard as twice as loud (1 sone = a 1 kHz
// tone at 40 dB SPL; +10 phon = twice the sone).
//
// LEVEL. The model needs sound pressure. `fullScaleDbSpl` declares what the
// samples mean: the SPL a sample RMS of 1.0 stands for. The default, 94,
// reads samples as pascals (1.0 = 1 Pa; 94 dB is the calibrator convention
// for 1 Pa), so a full-scale sine is ~91 dB SPL. Game or synth output has no
// SPL of its own: pass the playback level it is assumed to have (e.g. 80
// for "a signal of RMS 1.0 plays at 80 dB SPL", which puts a full-scale sine
// at 77 dB) and report it with the numbers, since
// sone depend on level non-linearly. Both functions resample to 48 kHz (the
// standard's filter bank rate).

/**
 * @typedef {Object} EarLoudnessOptions
 * @property {number} [sampleRate]         the rate of a bare Float32Array clip
 * @property {number} [fullScaleDbSpl=94]  SPL (dB re 20 uPa) of a sample RMS of 1.0
 * @property {'free'|'diffuse'} [field='free']  sound field (ISO 532-1's two)
 * @property {number} [timeSkip=0]         stationary method: seconds left out at the start
 *                                         (the Annex A.4 program's time skip, e.g. 0.2 for a
 *                                         steady sound)
 * @property {boolean} [events=true]       find events (transcribe()'s onsets) and report each one's peak
 * @property {boolean} [specific=false]    also return N'(z, t) for every 2 ms frame (`specificTime`)
 */

/**
 * One event: transcribe()'s onset to the next onset (or the clip's end).
 * The rise and fall are read in half-loudness terms (half of Nmax = 10 phon
 * down) on N(t), linear between 2 ms frames, null when the level is not
 * reached within the event. The model's temporal weighting (3.5 ms and 70 ms
 * low-passes on total loudness) sets floors: riseTime ~6 ms for a tone
 * switched on dead, fallTime ~30 ms for one stopped dead, decayTime ~0.13 s
 * for a sustained sound stopped dead (a click too short to charge the 70 ms
 * low-pass reads less, ~70 ms for a ball hitting concrete). A swell reads a
 * riseTime over 0.1 s; a ring a fallTime and decayTime well above the floors.
 * @typedef {Object} EarLoudnessEvent
 * @property {number} onsetTime   s
 * @property {number} endTime     s
 * @property {number} peakTime    where N(t) peaks within the event, s
 * @property {number} Nmax        that peak, sone
 * @property {number} LNmax       its loudness level, phon
 * @property {number|null} sharpness  DIN 45692 sharpness at the peak, acum
 * @property {number|null} riseTime   N(t) from 10% to 50% of Nmax, s
 * @property {number|null} fallTime   from the peak down to 50% of Nmax, s
 * @property {number|null} decayTime  from the peak down to 10% of Nmax, s
 */

/**
 * loudness() result. Specific loudness arrays hold 240 values, bin i at
 * z = (i + 1) * 0.1 Bark. A value that does not exist is null (sharpness
 * of a pattern under 0.1 sone, everything of an empty clip).
 * @typedef {Object} EarLoudness
 * @property {number} fullScaleDbSpl    the level the samples were read at
 * @property {'free'|'diffuse'} field
 * @property {number} duration          s
 * @property {number|null} N            stationary loudness, sone: from the clip's mean square per
 *                                      third-octave band (after timeSkip). Meant for steady sounds;
 *                                      for one impact it spreads the impact's energy over the
 *                                      clip's length (trailing silence lowers it), so use Nmax
 * @property {number|null} LN           its loudness level, phon (40 + 10 log2 N from 1 sone;
 *                                      40 (N + 0.0005)^0.35 below, at least 3)
 * @property {number|null} sharpness    DIN 45692 sharpness of the stationary N'(z), acum:
 *                                      0.11 * sum(N' g(z) z dz) / sum(N' dz), g = 1 up to 15.8 Bark,
 *                                      0.15 e^(0.42 (z - 15.8)) + 0.85 above; 1 acum = narrow-band
 *                                      noise one critical band wide at 1 kHz, 60 dB
 * @property {Float32Array} specific    stationary N'(z), sone/Bark
 * @property {number[]} thirdOctaveDb   the 28 third-octave band levels it used, dB SPL,
 *                                      bands centred 25 Hz .. 12.5 kHz
 * @property {number} timeStep          0.002 (s per envelope frame)
 * @property {number} frames            envelope length
 * @property {Float32Array} envelope    time-varying loudness N(t), sone; frame k at k * timeStep
 * @property {number|null} Nmax         its largest value, sone
 * @property {number|null} NmaxTime     where, s
 * @property {number|null} LNmax        phon
 * @property {number|null} N5          loudness exceeded 5% of the time, sone, over every frame as the
 *                                      Annex A.4 program computes it (silence around the sound counts)
 * @property {number|null} LN5          phon
 * @property {number|null} sharpnessAtNmax  acum, of N'(z) at NmaxTime
 * @property {Float32Array} specificAtNmax  N'(z) at NmaxTime
 * @property {Float32Array} [specificTime]  with opts.specific: N'(z, t), frames x 240, frame-major
 *                                      (after the model's nonlinear decay; the temporal weighting applies
 *                                      to N(t) only, so a frame's Bark integral is not exactly envelope[k])
 * @property {EarLoudnessEvent[]} events
 * @property {string} text              one line for the clip and one per event, e.g.
 *   "loudness free field, 1.0 = 94 dB SPL: N 28.72 sone (88.4 phon), S 1.38 acum; Nmax 35.30 sone
 *    (91.4 phon) at 0.016s, N5 9.59 sone, S(Nmax) 1.24 acum" (on one line), then
 *   "event t=0.008s Nmax 35.30 sone (91.4 phon) at 0.016s rise 2ms fall 11ms decay 73ms S 1.24 acum"
 */

/**
 * @typedef {Object} EarCochleagramOptions
 * @property {number} [sampleRate]          the rate of bare Float32Array clips
 * @property {number} [fullScaleDbSpl=94]   as loudness()
 * @property {'free'|'diffuse'} [field='free']
 * @property {number} [width=800]           plot area of each panel, pixels
 * @property {number} [height=240]          the Bark axis (240 = one row per 0.1 Bark)
 * @property {number} [envelopeHeight=72]   the N(t) strip under each panel (0 = none)
 * @property {'stack'|'side'} [layout='stack']
 * @property {'linear'|'log'} [timeScale='linear']  a log axis spreads out the first
 *                                          milliseconds of impacts
 * @property {number} [logStart=0.005]      a log axis's left edge, s
 * @property {number} [fromOnset]           cut each clip to start this many s before its first
 *                                          event's onset, so hits at different times line up
 *                                          (and a log axis reads time since the hit); left out,
 *                                          each clip runs from its start
 * @property {number} [maxSpecific]         top of the colour scale, sone/Bark (default: the largest
 *                                          N'(z, t) of all clips)
 * @property {number} [maxLoudness]         top of the N(t) strips, sone (default: the largest Nmax)
 * @property {number} [fontScale=2]         pixel size of the 5x7 label font (1..4)
 * @property {string[]} [labels]            a title per clip (default: a path's file name, else "clip N")
 * @property {string} [path]                also write a PNG here, as spectrogram's path
 */

/**
 * cochleagram() result: ImageData-shaped, plus where each panel and strip
 * is, the shared scales and each clip's numbers.
 * @typedef {Object} EarCochleagram
 * @property {number} width
 * @property {number} height
 * @property {Uint8ClampedArray} data   RGBA, row-major, top row first
 * @property {number} duration          the shared time axis's end, s
 * @property {number} maxSpecific       the colour scale's top, sone/Bark
 * @property {number} maxLoudness       the N(t) strips' top, sone
 * @property {number} fullScaleDbSpl
 * @property {'free'|'diffuse'} field
 * @property {{label: string, x: number, y: number, width: number, height: number,
 *             envelopeY: number, envelopeHeight: number, duration: number,
 *             Nmax: number|null, NmaxTime: number|null, N5: number|null, LNmax: number|null,
 *             sharpnessAtNmax: number|null}[]} panels
 * @property {string} [path]            present when a PNG was written
 */

/**
 * Loudness (ISO 532-1, Zwicker; stationary and time-varying) and sharpness
 * (DIN 45692) of a clip at a declared level.
 * @param {EarClip} clip
 * @param {EarLoudnessOptions} [opts]
 * @returns {EarLoudness}
 * @throws {TypeError} for a bad clip or a `field` other than 'free' / 'diffuse'
 *
 * @example
 *   // Game output, assuming a signal of RMS 1.0 plays at 85 dB SPL.
 *   const l = bro.ear.loudness('sfx/door_slam.wav', { fullScaleDbSpl: 85 });
 *   console.log(l.text);
 *   for (const e of l.events)
 *     console.log(e.onsetTime.toFixed(3), e.Nmax.toFixed(1), 'sone',
 *                 e.riseTime > 0.1 ? 'swells in' : 'starts hard',
 *                 e.sharpness > 2 ? 'sharp' : 'dull');
 */
bro.ear.loudness = function(clip, opts) {};

/**
 * A picture shaped like hearing: each clip's time-varying specific loudness
 * N'(z, t), critical-band rate (Bark) up the side, time across, with the
 * loudness envelope N(t) as a strip under it, so what stands out to the eye
 * stands out to the ear. Panels share the time axis (the longest clip; a
 * shorter clip is hatched past its end), the Bark axis and the scales.
 * Reading it:
 *   - left axis: frequency in Hz (50, 100, ..., 10k) at its place on the
 *     model's Bark axis; right axis: Bark 0 .. 24; time in seconds below;
 *   - colour: specific loudness, linear in sone/Bark (magma: black = 0,
 *     pale yellow = the top, shown on the colour bar), so quiet tails are
 *     faint as they are faint to the ear. The model spreads a tone over the
 *     whole critical band it falls in, plus a slope upwards (upward
 *     masking), so a pure tone is a band ~1 Bark tall, not a line;
 *   - the strip: N(t) in sone, with a dashed line at N5;
 *   - each title: the label and duration, Nmax (phon) and when, N5 and the
 *     sharpness at Nmax.
 * @param {EarClip|EarClip[]} clipOrClips
 * @param {EarCochleagramOptions} [opts]
 * @returns {EarCochleagram}
 * @throws {TypeError} for a bad clip, layout, timeScale or field
 *
 * @example
 *   bro.ear.cochleagram([variant, 'refs/knock.wav'], { labels: ['variant', 'recording'],
 *                                                      timeScale: 'log', path: 'out/cochlea.png' });
 */
bro.ear.cochleagram = function(clipOrClips, opts) {};

// ── bro.ear.fit - search a SynthGraph's parameters against a target ─────────
//
// Every number in a SynthGraph description is a named parameter
// (docs/audio-synth-graph-api.js). fit() renders the graph at candidate
// values, scores each render against a target, and searches for the values
// with the lowest distance. The distance is a weighted sum of
//
//   reference   bro.ear.compare(render, reference).score        × weights.reference (1)
//   measures    per measure() field, a unitless distance        × its own weight (1)
//   bands       per band, |band level - db| / 10                 × its own weight (1)
//   scorer      your function's distance per clip               × weights.scorer (1)
//   clap        1 - the CLAP score of prompt `index`             × weights.clap (1)
//
// Give at least one. They compose by plain addition, so a reference plus a
// CLAP prompt means "sound like this recording, and like 'a wooden knock' to
// CLAP": weigh them so neither swamps the other (compare scores sit near
// 0.05 for a close match and 0.3+ for a different sound; a measure term is 1
// for "clearly off": an octave, twice or half the time, 10 dB, 0.25 of a 0..1
// fraction).
//
// SEARCH. CMA-ES (covariance matrix adaptation, the standard method for 1 to
// ~30 continuous parameters with rough, non-smooth objectives) in a unit
// cube: each parameter's range maps linearly or logarithmically onto 0..1,
// so frequencies and times move by ratios. When a run converges or stalls
// (under 5 % better over its last 20 + 50·n/population generations) it
// restarts from a random point with twice the population, while budget
// remains; the best candidate of all runs is the result. The start (each
// param's `start`) is itself a candidate of the first generation, so a fit
// started from a good guess never ends worse than that guess; from a guess, a
// smaller `sigma` and `restarts: false` keep the search near it. Every candidate of a
// generation renders and is scored in parallel on native threads (the
// renders are thread-safe and bit-identical to the live voice).
//
// DETERMINISM. For a given `seed` the result, its history and its clip are
// identical bit for bit whatever `threads` is, sync or async. maxSeconds stops
// at a generation boundary, so a timed run is a prefix of the untimed one.
//
// JITTER. Renders use jitter: false by default, so the objective is a plain
// function of the parameters. With jitter: true each candidate renders once
// per render seed (`seeds`) and scores the mean; the same seeds serve every
// candidate, so the objective is still deterministic, and the fit prefers
// values that sound right across the graph's shot-to-shot variation. Noise
// nodes draw from the seed either way (seeds: 1 renders seed 1).
//
// EXTERNAL SCORERS. broaudio cannot link brosoundml, so CLAP joins through
// the JS layer: `clap.model` is anything with score(clip, prompts, opts?)
// returning {scores} (bro.ear.loadClap's ClapModel is), and embedText when
// it has one (string prompts are embedded once, up front). A `scorer`
// function works the same way for anything else. Both run on the JS thread,
// once per generation, over the whole generation's clips (population × seeds
// clips, candidate-major) - in the async form too, where the search thread
// hands the batch over and waits. A ClapModel scores ~50 ms per clip on the
// GPU, so a CLAP term costs about that per evaluation; keep the budget modest,
// or fit against a reference / measures first and add CLAP for a final pass
// started from those values (params[i].start).
//
// ASYNC. With opts.onDone the call returns an AsyncHandle at once and runs
// the search on a native thread. onProgress / onDone and the scorer calls run
// on the calling thread when the host ticks (bro's frame pump calls
// broaudio's tickAsyncJobs) or inside handle.wait(). cancel() stops at the
// next generation; onDone still fires, with the best result so far and
// {cancelled: true}. Bad options throw from the call itself, as in the sync
// form. Do not wait() on a fit from inside its own scorer or onProgress.
//
//   const g = new SynthGraph(knockDescription);
//   const r = bro.ear.fit(g, {
//     params: ['body.cutoff', 'body.decay', { name: 'res.freq', min: 200, max: 900 }],
//     reference: 'refs/knock.wav',
//     measures: { attackTime: 0.002 },
//     maxEvaluations: 800,
//   });
//   console.log(r.distance, JSON.stringify(r.params));
//   const buf = g.render(r.render);                 // the same samples as r.clip

/**
 * One searched parameter, the long form. Every field but `name` is optional.
 * Defaults: scale 'auto' is 'log' when the declared value is > 0 and the
 * graph's own range for it is non-negative and reaches at least 10
 * (frequencies, times, ratios, q, drive), else 'linear'. A log range defaults
 * to declared/4 .. declared×4 (two octaves either way); a linear one to the
 * graph's whole range when that spans at most 10 (pulse width, damping,
 * feedback), else declared ± |declared| (0 .. 2× for a positive value, so a
 * gain keeps its sign), or -1 .. 1 around 0 - always inside the graph's
 * range. Give ranges for anything that matters: sweep endpoints and mix
 * weights are plain numbers to the graph and default to linear.
 * @typedef {Object} EarFitParam
 * @property {string} name        the parameter's name (SynthGraph.paramNames)
 * @property {number} [min]
 * @property {number} [max]
 * @property {'auto'|'log'|'linear'} [scale='auto']  'log' needs min > 0
 * @property {number} [start]     where the first run starts; default the declared
 *                                value, clamped into the range
 */

/**
 * A measure() field to hit. `name` (the key in `measures`) is one of
 *   Hz, |log2(measured / target)|:            centroidHz, f0Hz (ringing.f0Hz),
 *                                             partialHz (the strongest partial)
 *   seconds, |log2((m + 2 ms) / (t + 2 ms))|: attackTime, onsetTime, envelopePeakTime,
 *                                             peakTime, tailTime, t60, weightedRingTime,
 *                                             strongestRingTime
 *   dB/s, |log2((|m| + 1) / (|t| + 1))|:      decayRate
 *   dB, |m - t| / 10:                         peakDb, envelopePeakDb, rmsDb, lufs,
 *                                             lufsShort, loudness
 *   0..1, |m - t| / 0.25:                     flatness, tonality, inharmonicity,
 *                                             ringScore, sparsity
 * A value the render does not have (t60 of a sound that does not decay,
 * partialHz with no partial) costs 2. Level fields (peakDb, rmsDb, lufs,
 * lufsShort, loudness) read the render as it is: loudness is not normalised
 * as compare() normalises it. For a cue that may render shorter than 400 ms
 * (UI clicks, ticks), target `loudness` (or `lufsShort`), not `lufs`: a
 * sub-block render's lufs is its energy over its own length, so a fit to it
 * trades level against decay time and tail length.
 * @typedef {number|{value: number, weight?: number, scale?: number}} EarFitMeasure
 *   `scale` replaces the divisor (1 octave, 1 doubling, 10 dB, 0.25).
 */

/**
 * @typedef {Object} EarFitOptions
 * @property {Array<string|EarFitParam>|Object<string, true|EarFitParam>} [params]
 *   what to search (at most 64); default every parameter not in `fixed`
 * @property {Object<string, number>|string[]} [fixed]  held at these values (an array
 *   holds the named parameters at their declared values). A parameter neither
 *   searched nor fixed keeps its declared value.
 * @property {EarClip} [reference]           compare() every render against it
 * @property {EarCompareOptions} [compare]   {align, maxShift, weights} for that comparison
 * @property {Object<string, EarFitMeasure>} [measures]
 * @property {{minHz: number, maxHz: number, db: number, weight?: number}[]} [bands]
 *   a band's share of the render's power, dB (10·log10(band power / total) of the
 *   long-term spectrum): {minHz: 2000, maxHz: 8000, db: -12} asks for a sixteenth
 *   of the power between 2 and 8 kHz
 * @property {function({samples: Float32Array, sampleRate: number, channels: 1}[]): ArrayLike<number>} [scorer]
 *   one distance per clip, lower is closer; a non-finite one counts as 2
 * @property {{model: ClapModel, prompts: ClapPrompt[], index?: number, weight?: number,
 *             options?: ClapClipOptions}} [clap]
 *   distance 1 - scores[index] (default 0); include anti-prompts, since CLAP's
 *   scores are relative to the prompts given. `options` (pad, long) go to score()
 * @property {{reference?: number, scorer?: number, clap?: number}} [weights]  default 1 each
 * @property {number} [maxEvaluations=1000]  candidates to evaluate at most; the fit stops when
 *   the next generation would pass it
 * @property {number} [maxSeconds]           wall-clock budget, checked between generations
 * @property {number} [stopAt]               stop once the best distance is at or below this
 * @property {number} [population]           candidates per generation; default
 *   2·(4 + floor(3·ln n)), at least 10 (14 for 3 parameters, 20 for 8)
 * @property {number} [sigma=0.25]           the first step, as a fraction of each range
 * @property {number} [seed=1]               the search's random seed
 * @property {number} [threads]              render threads; default the core count (max 32)
 * @property {boolean} [restarts=true]       restart converged runs with a bigger population
 * @property {boolean} [jitter=false]        render with the graph's jitter
 * @property {number|number[]} [seeds=1]     render seeds: a count (1..n) or a list; a
 *   candidate's distance is the mean over them
 * @property {number} [sampleRate]           render rate; default the reference's, else 48000.
 *   Also the rate of a bare Float32Array reference
 * @property {number} [maxDuration]          render cap, s; default 2 × the reference + 0.25,
 *   else 10 (most voices end by themselves first)
 * @property {boolean} [compiled=true]       render through the compiled kernels (same samples)
 * @property {{length: number, crossfade?: number, start?: number, snap?: boolean,
 *             curve?: 'auto'|'power'|'linear', releaseFade?: number}} [loop]
 *   every candidate renders one period of this seamless loop (SynthGraph.render's
 *   `loop`, see audio-synth-graph-api.js LOOPS) instead of a one-shot; maxDuration
 *   is unused. With snap (the default) periodic rates move to whole cycles per
 *   period (including one fed by a mix / mul of numbers), so a searched
 *   frequency lands on the snapped grid. The search itself runs over the
 *   unsnapped values (the distance is flat between grid points); with jitter
 *   off the result reports the SNAPPED values the clip plays, in params,
 *   searched[].value and render.params, so they round-trip:
 *   graph.values(r.render) equals r.params, and graph.render(r.render) is r.clip.
 *   With jitter on, the reported values are the pre-jitter, pre-snap ones
 *   (each seed snaps its own jittered values)
 * @property {function(EarFitProgress): (boolean|void)} [onProgress]  after every generation;
 *   in the sync form, returning false cancels
 * @property {function(?EarFitResult, {cancelled: boolean, error?: string})} [onDone]
 *   run asynchronously (see ASYNC above); the call returns an AsyncHandle
 */

/**
 * @typedef {Object} EarFitProgress
 * @property {number} generation       generations done
 * @property {number} evaluations
 * @property {number} restarts
 * @property {number} best             best distance so far
 * @property {number} generationBest   best of this generation
 * @property {number} sigma            the step size, unit-range units
 * @property {number} seconds
 * @property {Object<string, number>} params  the best values so far
 */

/**
 * @typedef {Object} EarFitResult
 * @property {Object<string, number>} params  every value to override to reproduce `clip`:
 *   the searched parameters' best values and the fixed ones
 * @property {{name: string, value: number, min: number, max: number,
 *             scale: 'log'|'linear', start: number}[]} searched   ranges as resolved
 * @property {number} distance
 * @property {{reference: number|null, comparison?: EarComparison,
 *             measures: Object<string, {target: number, measured: number|null, distance: number}>,
 *             bands: {minHz: number, maxHz: number, target: number, measured: number,
 *                     distance: number}[],
 *             external: number|null}} terms
 *   the best candidate's terms, unweighted, from its render at the first seed;
 *   `external` is the scorer + clap part as summed (weighted), averaged over the seeds
 * @property {number} evaluations
 * @property {number} generations
 * @property {number} restarts
 * @property {number} population       of the first run
 * @property {number} seconds
 * @property {'evaluations'|'time'|'stopAt'|'converged'|'cancelled'|'scorer'} stop
 *   'converged': converged with no budget left for a restart (or restarts: false)
 * @property {{generation: number, evaluations: number, best: number,
 *             generationBest: number, sigma: number, seconds: number}[]} history
 * @property {{samples: Float32Array, sampleRate: number, channels: 1}} clip  the best render
 * @property {{params: Object<string, number>, seed: number, jitter: boolean,
 *             sampleRate: number, maxDuration: number, loop?: object}} render
 *   SynthGraph.render options that reproduce `clip` bit for bit (`loop` when the
 *   fit rendered loops)
 */

/**
 * Search `graph`'s parameters for the render closest to the target.
 * Synchronous unless opts.onDone is given.
 * @param {SynthGraph|Object|string} graph  an instance, or a description
 * @param {EarFitOptions} opts
 * @returns {EarFitResult|AsyncHandle}
 * @throws {TypeError} for a bad option, an unknown parameter or measurement, or no target;
 *   the message starts with "bro.ear.fit: " and the option's path
 * @throws {RangeError} for a number out of range (an inverted range, a log range reaching 0)
 * @throws whatever `scorer`, a CLAP model's score() or onProgress throws (sync form; the
 *   async form reports it as onDone's `error`)
 *
 * @example
 *   // Recover a pluck from a recording, then check it by ear and eye.
 *   const g = new SynthGraph(pluckDesc);
 *   const r = bro.ear.fit(g, { params: ['o.freq', 'o.ratio', 'ie.decay', 'ae.decay'],
 *                              reference: 'refs/pluck.wav', maxEvaluations: 1500, stopAt: 0.01 });
 *   bro.ear.spectrogram([r.clip, 'refs/pluck.wav'], { labels: ['fit', 'ref'], path: 'out/fit.png' });
 *
 * @example
 *   // Hit measurements, keep the pitch, average over the graph's jitter.
 *   const r = bro.ear.fit(g, { fixed: { 'o.freq': 220 }, jitter: true, seeds: 4,
 *                              measures: { centroidHz: 1800, t60: { value: 0.6, weight: 2 } } });
 *
 * @example
 *   // Let CLAP steer, asynchronously, with progress.
 *   const clap = bro.ear.loadClap();
 *   const h = bro.ear.fit(g, {
 *     params: ['body.cutoff', 'body.decay', 'crack.gain'],
 *     clap: { model: clap, prompts: ['a wooden door knock', 'a xylophone', 'static noise'],
 *             options: { pad: 'silence' } },
 *     measures: { tailTime: 0.25 },
 *     maxEvaluations: 300,
 *     onProgress: p => console.log(p.evaluations, p.best.toFixed(3)),
 *     onDone: (r, info) => console.log(info.cancelled ? 'cancelled' : 'done', r.distance, r.params),
 *   });
 */
bro.ear.fit = function(graph, opts) {};

// ── bro.ear.loadClap - CLAP prompt scorer (brosoundml; ML builds only) ───────
//
// laion/larger_clap_general (HTSAT-base audio tower + RoBERTa text tower,
// 512-d joint space), hand-written on brotensor in brosoundml and pinned
// against transformers' ClapModel to ~1e-6 on embeddings (brosoundml
// docs/clap.md). brosoundml mounts loadClap and ClapModel onto the same
// `bro.ear` object (always built into `bro`). GPU by default: ~50 ms per 10 s
// window on the GPU, several seconds on CPU.
//
// Weights: brosoundml/weights/clap (scripts/download-clap.sh, then
// scripts/convert-clap.py). With no `dir`, loadClap looks under the root
// bro.tts.setAssetRoot set, then ../brosoundml, ./brosoundml and the CWD.
//
// Anti-prompts are the point: score a cannon against "heavy cannon firing",
// "metal footstep" AND "xylophone", and a synthetic-sounding variant shows up
// as mass moving onto the anti-prompt.
//
//   const clap = bro.ear.loadClap();
//   const prompts = ['heavy cannon firing', 'metal footstep', 'a xylophone'];
//   const text = clap.embedText(prompts);          // cache across a loop
//   for (const v of variants) {
//       const r = clap.score(v, text);             // cached embeddings in, same order
//       if (r.scores[0] > best) { best = r.scores[0]; keep = v; }
//   }

/**
 * A CLAP clip. Close to EarClip but not identical: a path must be a 16-bit
 * PCM WAV (decode other formats with AudioContext.decodeAudioFile first); a
 * bare Float32Array is at `opts.sampleRate` (default 48000). Channels are
 * averaged and any rate is resampled to 48 kHz.
 * @typedef {string|Float32Array|AudioBuffer|{samples: Float32Array, sampleRate: number, channels?: number}} ClapClip
 */

/**
 * A prompt: a string, or a Float32Array(512) text embedding from embedText.
 * @typedef {string|Float32Array} ClapPrompt
 */

/**
 * @typedef {Object} ClapClipOptions
 * @property {number} [sampleRate=48000] -  Rate of a bare Float32Array clip.
 * @property {'mean'|'crop'} [long='mean'] -  Clips over 10 s: 'mean' averages
 *   the embeddings of evenly spaced 10 s windows covering head and tail
 *   (deterministic; transformers crops at a random offset instead); 'crop'
 *   embeds one window.
 * @property {number} [cropAt] -  Window start in seconds for long: 'crop'
 *   (default: centred).
 * @property {'silence'|'repeat'|'auto'} [pad='auto'] -  Clips under 10 s:
 *   how they are filled out to the 10 s window. 'repeat' is the reference
 *   front-end (transformers' "repeatpad", the checkpoint's own
 *   preprocessor_config): the clip is tiled as many whole times as fit, then
 *   zeros, so a 0.3 s gunshot becomes 33 shots in a row and CLAP hears a
 *   drum loop or a rhythm. 'silence' places the clip once at the start and
 *   fills the rest with zeros (transformers' "pad"), so a one-shot is scored
 *   as one event. 'auto', the default, is 'silence' for clips under 2 s
 *   (measured at 48 kHz after resampling) and 'repeat', as the reference
 *   does, from 2 s to 10 s. Before 'auto', every short clip was repeated.
 *   Pass 'repeat' to get transformers' embedding of a short clip exactly.
 *   Clips over 10 s are never padded, so the option does nothing for them.
 *   Scores under different pads are not comparable; keep one choice across
 *   a comparison.
 * @property {function(*, {cancelled: boolean, error?: string})} [onDone] -
 *   Run on a work thread and call back with the result; the call then
 *   returns an AsyncHandle (as the other bro.tts / bro.stt async calls do)
 *   instead of the result. Without it the call blocks. One call at a time
 *   per model; a second while one runs throws.
 */

/**
 * @typedef {Object} ClapScore
 * @property {Float32Array} scores -  softmax(similarities * logitScale): one
 *   0..1 score per prompt, in order, summing to 1 over the prompts given. It
 *   is relative: it says which prompt the clip is closest to among THESE
 *   prompts, so always include anti-prompts.
 * @property {Float32Array} similarities -  Raw cosine similarity per prompt
 *   (-1..1), comparable across calls with different prompt lists.
 * @property {Float32Array} logits -  similarities * logitScale.
 * @property {Float32Array} embedding -  The clip's unit-length audio
 *   embedding (512); pass to scoreEmbedding to rescore without re-running
 *   the audio tower.
 * @property {number} bestIndex -  Index of the highest score.
 * @property {string|null} best -  That prompt's text; null when it was given
 *   as a cached embedding.
 */

class ClapModel {
  /** @readonly @type {boolean} */ loaded;
  /** 'CUDA', 'Vulkan', 'Metal' or 'CPU' (as the other bro.tts / bro.stt models report it). @readonly @type {string} */ device;
  /** 48000. @readonly @type {number} */ sampleRate;
  /** 512. @readonly @type {number} */ embeddingSize;
  /** 10: the audio tower's window. @readonly @type {number} */ windowSeconds;
  /** exp(learned logit scale), about 38.7. @readonly @type {number} */ logitScale;

  /**
   * @param {ClapClip} clip
   * @param {ClapPrompt|Array<ClapPrompt>} prompts
   * @param {ClapClipOptions} [opts]
   * @returns {ClapScore}
   */
  score(clip, prompts, opts) {}

  /**
   * @param {ClapClip} clip
   * @param {ClapClipOptions} [opts]
   * @returns {Float32Array} unit-length, 512
   */
  embedAudio(clip, opts) {}

  /**
   * @param {string|Array<string>} prompts
   * @param {{onDone?: Function}} [opts]
   * @returns {Float32Array|Array<Float32Array>|AsyncHandle} one embedding, or one per prompt
   */
  embedText(prompts, opts) {}

  /**
   * score() for an audio embedding already in hand.
   * @param {Float32Array} embedding
   * @param {ClapPrompt|Array<ClapPrompt>} prompts
   * @param {{onDone?: Function}} [opts]
   * @returns {ClapScore|AsyncHandle}
   */
  scoreEmbedding(embedding, prompts, opts) {}

  /** Frees the weights; the model is unusable afterwards. */
  dispose() {}
}

/**
 * Loads CLAP. Blocking unless `opts.onReady` is given, in which case it loads
 * on a work thread, returns an AsyncHandle, and calls onReady(model) or
 * onError(message).
 * `new bro.ear.ClapModel()` throws; the class is exported for instanceof.
 * A `dir` given (and a WAV path handed to score / embedAudio) asks read access
 * first; refused, the call throws an Error with code 'EACCES' and `path` (name
 * 'PermissionRevoked' for a revoked grant).
 * @param {string} [dir] -  A converted checkpoint directory (model.safetensors +
 *   tokenizer files); defaults as described above.
 * @param {{device?: 'cuda'|'vulkan'|'metal'|'cpu', onReady?: function(ClapModel), onError?: function(string)}} [opts]
 * @returns {ClapModel|AsyncHandle}
 */
bro.ear.loadClap = function(dir, opts) {};

/**
 * Estimate the beat's phase at a known period (same function as `bro.music.beat`, see docs/music-endless-api.js).
 * @param {Float32Array|{samples: Float32Array, sampleRate?: number}} audio
 * @param {Object} opts
 * @returns {Object}
 */
bro.ear.beat = function(audio, opts) {};

/**
 * Stereo / binaural spatial analysis preserving both channels (no mono mixdown):
 * measures ITD (regularized GCC-PHAT), IACC, broadband & band-split ILD,
 * spherical-head azimuth (`-90..+90` deg, `+` = right; it can't tell front from
 * behind; low sounds read by the low law, 3a/c sin, high ones by Woodworth's), and delay-aligned Mid/Side
 * spectral metrics (`alignedCentroidHz`, `highBandShareDb`, `sideToMidDb`, `combLossDb`).
 * @param {EarClip} clip
 * @param {{sampleRate?: number, channels?: number, maxItdSec?: number, headRadiusMeters?: number, speedOfSound?: number, slices?: number}} [opts]
 * @returns {{sampleRate: number, channels: number, duration: number, leftRmsDb: number, rightRmsDb: number, itdSec: number, iacc: number, ildDb: number, ildLowDb: number, ildHighDb: number, azimuthDeg: number|null, azimuthConfidence: number, alignedCentroidHz: number, highBandShareDb: number, sideToMidDb: number, combLossDb: number, timeline: {time: number, duration: number, rmsDb: number, ildDb: number, itdSec: number, iacc: number, azimuthDeg: number|null, alignedCentroidHz: number}[]}}
 */
bro.ear.spatial = function(clip, opts) {};

/**
 * What is wrong with a sound, from the signal alone (broaudio
 * include/broaudio/ear/quality.h): no model of real recordings, so a
 * synthesized or broken sound reads as plainly as a recorded one. Mono.
 *
 * - Faults: `clippedPercent` (samples at |x| >= 0.999), `flatTopRuns` (3+
 *   equal samples over 0.5), `dcOffset`, `clickTimes` (s, at most 32: a jump
 *   8x the RMS of the jumps within 5 ms and 3x any other within 25 ms, so the
 *   step a low saw repeats every period is no click).
 * - Periodicity, over 30 ms frames within 40 dB of the loudest (normalized
 *   autocorrelation, pitch 45..1500 Hz): `voicedPercent` (correlation >= 0.5),
 *   `periodicity` (median correlation), `hnrDb` and `f0Hz` (medians of the
 *   voiced frames), `noisePercent` (energy-weighted 1 - correlation).
 * - Aliasing, over 340 ms Blackman-Harris frames whose pitch holds within
 *   0.5 %: a harmonic k f0 past Nyquist folds to fs - k f0, a grid shifted
 *   (fs mod f0) from the harmonics, read where it lies 5 bins or more from
 *   them (clear of their leakage). `aliasDb` is its energy above 1 kHz less that on a control grid
 *   between (where noise and inharmonic partials lie as much), dB of the
 *   frames' energy (-120 for none); `aliasContrastDb` the two grids' ratio;
 *   `aliasSpread` the share of the grid's points 6 dB over their control.
 *   null with no steady pitched frame (`steadyFrames` 0). A gliding sound's
 *   fold-back shows instead as lost periodicity: compare a SynthGraph's
 *   quality at 48 kHz with its render at 192 kHz. Only for a graph without
 *   noise (noise and voice breath): their white noise has a fixed power per
 *   sample, so at 192 kHz only a quarter of it falls under 24 kHz and the
 *   render reads more periodic for that alone.
 * - `bands`: energy in dB of the total under 250 Hz (`lowDb`), 250..2k
 *   (`midDb`), 2..6k (`presenceDb`), over 6k (`airDb`).
 * - `roughness`: the RMS of the envelope's 20..150 Hz flutter over its mean
 *   (a growl's rasp, a low pitch's buzz): a character, read by no verdict.
 *
 * `verdicts` (and `text`, them joined, or 'clean'), each with its number:
 * clipped (> 0.01 %), flat-topped, clicks, DC offset (|mean| > 0.01),
 * aliased (aliasDb > -45, contrast > 6 dB, spread >= 0.3), noisy (> 35 %
 * aperiodic), dull (air < -40 and presence < -25 dB), harsh (presence >
 * -6 dB), fizzy (air > -10 dB).
 * @example
 *   const q = bro.ear.quality(graph.render({ seed: 1 }));
 *   q.text;   // 'aliased (fold-back at -29.6 dB, over 100% of its grid)'
 * @param {EarClip} clip
 * @param {{sampleRate?: number}} [opts]  the rate of a bare Float32Array
 * @returns {{sampleRate: number, duration: number, clippedPercent: number, flatTopRuns: number, dcOffset: number, clickTimes: number[], voicedPercent: number, periodicity: number, hnrDb: number|null, f0Hz: number|null, noisePercent: number, aliasDb: number|null, aliasContrastDb: number|null, aliasSpread: number, steadyFrames: number, bands: {lowDb: number, midDb: number, presenceDb: number, airDb: number}, roughness: number, verdicts: string[], text: string}}
 */
bro.ear.quality = function(clip, opts) {};

/**
 * One part of a decomposition: a source (a pitch's harmonics, or noise)
 * through resonances, under an envelope and a flutter.
 * @typedef {Object} EarDecompPart
 * @property {'harmonic'|'noise'} kind
 * @property {number} energyShare   of the sound's energy, 0..1
 * @property {number} onset         s: first frame within 30 dB of the part's peak
 * @property {number} peakTime      s
 * @property {number} end           s: last frame within 30 dB of its peak
 * @property {{time: number, value: number}[]} envelope  dB under the part's
 *   peak (floored at -60), kept within 1 dB where 48 points allow
 * @property {number[]} spectrumDb  the long-term spectrum on `bandHz`, dB of
 *   its strongest band: power per harmonic for the harmonic part (read
 *   between harmonics too), power density for noise: the source's filter
 * @property {number} tiltDbPerOctave  the spectrum's least-squares slope
 * @property {{hz: number, bandwidthHz: number, gainDb: number}[]} resonances
 *   peaks standing 3 dB or more over the tilt line, strongest first (at most
 *   6): centre, -3 dB width, height over the line
 * @property {number|null} f0Hz     harmonic part: median pitch
 * @property {number|null} f0MinHz  5th percentile
 * @property {number|null} f0MaxHz  95th percentile
 * @property {{time: number, value: number}[]} f0Contour  Hz, within 0.01
 *   octave where 48 points allow (empty for noise)
 * @property {number|null} subharmonicDb  half-harmonic peaks against the
 *   harmonics (a growl's octave-down rattle reads near -10)
 * @property {number|null} flutterHz       rate of the level's wobble faster
 *   than 8 Hz and slower than 0.6x the pitch (from its zero crossings)
 * @property {number} flutterDepthDb       its rms, dB
 * @property {number} flutterRegularity    its correlation one period on: 1 an
 *   engine's putter, 0 a rasp
 */

/**
 * A sound as the parts a SynthGraph is built from, and that graph (broaudio
 * include/broaudio/ear/decompose.h). Mono; no model of real recordings.
 *
 * Each 5 ms frame's energy is split, frequency by frequency, into a
 * harmonic part (on the harmonics of the tracked pitch) and a noise part
 * (everything else). A frame is voiced where the autocorrelation reaches
 * 0.45, and stays voiced down to 0.25 (a rough voice's correlation dips);
 * gaps up to 60 ms are voiced, runs under 25 ms are not. The pitch of a
 * voiced frame is a harmonic sieve's: each candidate (50..1000 Hz) scored by its
 * harmonics up to 4 kHz on the frame's whitened spectrum (each bin over its
 * +-150 Hz mean, less 1, so a loud formant counts as one harmonic and a
 * place between harmonics counts against), over the square root of their
 * count, and the frames' best candidates joined by the path that scores
 * most less a cost per octave moved; then moved twice by where the first 12
 * harmonics' peaks sit (a fast glide's lag). A jump in it (over 1.4 times:
 * a rough voice's skipped or doubled pulse) shorter than 8 periods and 40
 * ms, between stretches that agree, takes the line between them: the
 * harmonics cannot be read over it, and played it moves them an octave.
 * Longer jumps (a growl's period doubling or tripling) stay, and no
 * harmonic reading or table frame is taken across one. Its pulses are found one by one
 * (in each pitched stretch, from the strongest peak of the signal's power
 * above 300 Hz, a pulse a period at a time each way, each where its cycle
 * best matches the last one's within 0.8..1.25 of the pitch's period), so
 * every period, early or late, is one cycle. The signal's fast level motion
 * (per octave group, every 2 ms: its power over one period against the same
 * over 60 ms - a roar's rattle, a rasp's gating) is divided out, and the
 * harmonics are read from a pulse-synchronous spectrum of what is left: the
 * signal resampled to a fixed number of samples per cycle over at least 8
 * cycles and 40 ms, so a gliding or rough voice's harmonics stand still; a
 * harmonic counts as far as its lobe stands half as much again over the
 * floor and holds nine tenths in its middle three bins, as a steady
 * sinusoid does (a noise band ringing at a pitch spreads wider and stays
 * noise), fading out a little under either (a harmonic near the line does
 * not blink between frames). A recording of two things at once decomposes into parts
 * that sit apart: nothing is separated, what is there is described.
 *
 * Each part with `minShare` (0.03) of the energy is read for its envelope,
 * long-term spectrum (tilt, resonances), flutter and, harmonic, its pitch;
 * `text` says it in words. `graph` is a SynthGraph description with a layer
 * per part (`h`, `n`). The harmonic layer is a `partials` node on a `track`
 * of the pulses (each period at its own rate, so the oscillator's cycles
 * are the analysis's) whose frames are each harmonic's measured amplitude
 * and phase (up to 64; rms over +-10 ms), so each pulse falls where the
 * original's did, in its shape; its gain makes its render's A-weighted
 * energy the harmonic part's. The noise layer is white noise through a flat
 * `bank` (each band a steady carrier) of bands an ERB wide and an ERB apart
 * from 40 Hz (a narrower noise band wavers slowly; a wider one fills the
 * gaps between formants) whose
 * gains every 10 ms are solved (non-negative least squares on relative
 * error, over the bands' responses as the split reads them) against the
 * noise's bands (its level over all bands followed frame by frame, each
 * band's share averaged over the time its width needs to read steadily).
 * Both tables are written every 2 ms with the motion multiplied back in
 * (the noise's read over two cycles of each octave's lowest frequency
 * rather than a period, so noise pulsed by a voice's pulses bursts with
 * them). The noise layer is then fitted to what the clip holds beyond the
 * harmonic layer's render, band by band (split without the motion divided
 * out): its A-weighted level, each band corrected four times by its render
 * frame by frame (both read over +-25 ms, or longer where a band's width
 * needs it, so a sound's fading tail gets its own colour and level), its
 * level again. The motion, read from the clip, carries in each octave
 * the chance flicker of whatever noise shares it, which the noise layer's
 * carriers add again and the harmonics should not have: per octave, the
 * motion in every layer is taken to the power whose render's fast level
 * movement (4 ms levels about their 56 ms mean) is the clip's, and each
 * layer has its fitted level again.
 * `resynthesis` is the graph's render; `explained` how much of what
 * the ear hears in the original it reproduces: the sum of the smaller over
 * the sum of the larger of their ISO 532-1 specific loudness N'(z, t) (as
 * bro.ear.loudness, 1.0 = 94 dB SPL), cell by cell over 0.1 Bark, each cell
 * averaged over 10 ms (the ear's temporal window; where in its period a
 * voice's pulse falls does not count). A clean voice explains about 0.99;
 * the noise layer's noise is its own, not the original's, so a noisy sound
 * scores lower (a bandpassed noise about 0.86, a gated one 0.85, recorded
 * roars, growls and grunts 0.80..0.87).
 *
 * About 0.5..1.5 s for a 2.5 s clip with `resynthesize` (renders), well
 * under that without.
 * @example
 *   const d = bro.ear.decompose('refs/roar.wav');
 *   d.text;   // 'noise 57%: tilt -6.7 dB/oct, resonances 122 4232 Hz, ...; harmonic 43%: pitch 92..130 Hz, ...'
 *   const g = new SynthGraph(d.graph);   // plays it
 * @param {EarClip} clip
 * @param {{sampleRate?: number, resynthesize?: boolean, minShare?: number}} [opts]
 * @returns {{sampleRate: number, duration: number, bandHz: number[], parts: EarDecompPart[], graph: Object|null, resynthesis: {samples: Float32Array, sampleRate: number, channels: number}|null, explained: number|null, text: string}}
 */
bro.ear.decompose = function(clip, opts) {};
