// osl::Block - the audio block and the per-sample signals the stages hand to each other.
#pragma once
#include "Dsp.h"

namespace osl {

using Samples = IndexedVector<double>;

struct StereoSamples {
    Samples channel[2];
    Samples& operator[](int ch) { return channel[ch]; }
    const Samples& operator[](int ch) const { return channel[ch]; }
};

// Gain signals are dB of reduction, >= 0. Each stage reads the one before its own.
struct Block {
    int frames = 0;
    double thresholdDb = 0;

    StereoSamples audio;        // after the input gain
    StereoSamples overDb;       // detector: how far the level is over the threshold
    StereoSamples linkedDb;     // linker: the same, shared between the channels
    StereoSamples heldDb;       // window: held for the length of the window
    StereoSamples envelopeDb;   // release
    StereoSamples reductionDb;  // smoother: the stage-1 gain reduction

    Samples linkAmount;     // linker: 0 = independent channels, 1 = fully linked (readout)
    Samples windowMs;       // window: hold time (readout)
    Samples tpReductionDb;  // TP stage: extra gain reduction (readout)

    void prepare(int maxFrames) {
        for (auto* signal : {&audio, &overDb, &linkedDb, &heldDb, &envelopeDb, &reductionDb})
            for (auto& samples : signal->channel)
                samples.assign(maxFrames, 0.0);
        for (auto* samples : {&linkAmount, &windowMs, &tpReductionDb})
            samples->assign(maxFrames, 0.0);
    }
};

}  // namespace osl
