#pragma once

// TerrainManager internals shared by its translation units: the FastNoise2
// node tree behind noise_ (built in configure(), sampled by the heightmap
// generator).

#include "scene/nodes/terrain_manager.h"

#include <FastNoise/FastNoise.h>

#include <algorithm>

namespace bro::scene {

// -------------------------------------------------------------------------
// NoiseState — wraps FastNoise2 node tree
// -------------------------------------------------------------------------

struct TerrainManager::NoiseState {
    FastNoise::SmartNode<> node;
    FastNoise::SmartNode<> continentNode;  // large-scale amplitude modulation
    FastNoise::SmartNode<> mountainNode;   // enormous mountain pass
    float maxAmplitude = 1.0f;
    float mountainMaxAmplitude = 1.0f;

    // Every source runs at feature scale 1: the sampling step generateHeightmap
    // passes already carries the frequency (cell size × frequency), and
    // FastNoise2's default scale of 100 would divide it a hundredfold more.
    static FastNoise::SmartNode<FastNoise::Simplex> unitSimplex() {
        auto s = FastNoise::New<FastNoise::Simplex>();
        s->SetScale(1.0f);
        return s;
    }

    void build(const TerrainConfig& cfg) {
        auto simplex = unitSimplex();
        auto fbm = FastNoise::New<FastNoise::FractalFBm>();
        fbm->SetSource(simplex);
        fbm->SetOctaveCount(cfg.noiseOctaves);
        fbm->SetGain(cfg.noiseGain);
        fbm->SetLacunarity(cfg.noiseLacunarity);
        node = fbm;

        float amp = 0.0f;
        float g = 1.0f;
        for (int i = 0; i < cfg.noiseOctaves; i++) {
            amp += g;
            g *= cfg.noiseGain;
        }
        maxAmplitude = std::max(amp, 1.0f);

        // Continental noise: low-frequency simplex for regional variation
        if (cfg.continentFrequency > 0.0f) {
            auto csimplex = unitSimplex();
            auto cfbm = FastNoise::New<FastNoise::FractalFBm>();
            cfbm->SetSource(csimplex);
            cfbm->SetOctaveCount(3);
            cfbm->SetGain(0.5f);
            cfbm->SetLacunarity(2.0f);
            continentNode = cfbm;
        } else {
            continentNode = nullptr;
        }

        // Mountain pass: enormous low-frequency features
        if (cfg.mountainFrequency > 0.0f) {
            auto msimplex = unitSimplex();
            auto mfbm = FastNoise::New<FastNoise::FractalFBm>();
            mfbm->SetSource(msimplex);
            mfbm->SetOctaveCount(cfg.mountainOctaves);
            mfbm->SetGain(0.5f);
            mfbm->SetLacunarity(2.0f);
            mountainNode = mfbm;

            float mamp = 0.0f;
            float mg = 1.0f;
            for (int i = 0; i < cfg.mountainOctaves; i++) {
                mamp += mg;
                mg *= 0.5f;
            }
            mountainMaxAmplitude = std::max(mamp, 1.0f);
        } else {
            mountainNode = nullptr;
        }
    }
};

} // namespace bro::scene
