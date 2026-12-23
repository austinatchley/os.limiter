// What every component provides, whatever its slot:
//
//   static constexpr const char* kName;   the name in presets and on the command line
//   static constexpr const char* kDoc;    one line for `osl_bench list`
//   void prepare(double fs, int maxFrames, double character, const SlotConfig&);   may allocate
//   void configure(double fs, double character, const SlotConfig&);                real-time safe, keeps state
//   void reset();                                                                  clears state
//   int latency() const;                                                           samples
//   void process(Block&);                                                          real-time safe
//
// The TP stage works sample by sample instead: `double process(double& left, double& right, double ceilingDb)`
// replaces the samples in place and returns the gain reduction in dB.
//
// New component: write it here, then add it to its slot's variant in Stages.h. That list drives presets, the
// tools and the tests.
#pragma once
#include "../Block.h"
#include "../Config.h"

namespace osl {

// For components with no settings, state or latency.
struct StatelessStage {
    void prepare(double, int, double, const SlotConfig&) {}
    void configure(double, double, const SlotConfig&) {}
    void reset() {}
    int latency() const { return 0; }
};

}  // namespace osl
