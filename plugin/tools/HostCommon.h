// Plugin hosting shared by osl_host_render and osl_shootout: load a VST3/AU, set parameters by id or
// name, render a stereo buffer offline with the plugin's latency compensated.
// Values: plain units for our own (ranged) params, "@0.5" = normalised 0..1, "#text" = parsed by the
// plugin from display text (e.g. "Gain=#+4.0 dB" for third-party plugins).
#pragma once
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>

namespace oslhost {

struct Host {
    juce::AudioPluginFormatManager fm;
    juce::OwnedArray<juce::PluginDescription> descs;

    // Returns an error message, or empty on success.
    juce::String find(const juce::String& path) {
        if (fm.getNumFormats() == 0)
            fm.addDefaultFormats();
        descs.clear();
        for (auto* f : fm.getFormats())
            if (descs.isEmpty() && f->fileMightContainThisPluginType(path))
                f->findAllTypesForFile(descs, path);
        return descs.isEmpty() ? "no plugin found in " + path : juce::String();
    }

    std::unique_ptr<juce::AudioPluginInstance> create(double fs, int block, juce::String& err) {
        return fm.createPluginInstance(*descs[0], fs, block, err);
    }
};

// Set "id=value" (id may be the parameter id or its name, "_" for spaces). Returns false if unknown.
inline bool setParam(juce::AudioPluginInstance& plug, const juce::String& id, const juce::String& vs) {
    const bool raw = vs.startsWith("@"), text = vs.startsWith("#");
    const float v = vs.trimCharactersAtStart("@#").getFloatValue();
    bool found = false;
    for (auto* p : plug.getParameters())
        if (auto* hp = dynamic_cast<juce::HostedAudioProcessorParameter*>(p))
            if (hp->getParameterID() == id || p->getName(100).equalsIgnoreCase(id.replace("_", " "))) {
                auto* r = dynamic_cast<juce::RangedAudioParameter*>(p);
                const float norm = raw    ? v
                                   : text ? p->getValueForText(vs.substring(1))
                                          : (r ? r->convertTo0to1(v) : p->getValueForText(vs));
                p->setValueNotifyingHost(norm);
                found = true;
            }
    return found;
}

// Call before setting parameters (the order osl_host_render has always used).
inline void configure(juce::AudioPluginInstance& plug, double fs, int block = 512) {
    plug.setPlayConfigDetails(2, 2, fs, block);
}

// Prepare and render `in` (2 x n) into `out` (2 x n), latency compensated. configure() and the
// parameters must already be set.
inline int render(juce::AudioPluginInstance& plug, const juce::AudioBuffer<float>& in, juce::AudioBuffer<float>& out,
                  double fs, int block = 512) {
    const int n = in.getNumSamples();
    plug.setNonRealtime(true);
    plug.prepareToPlay(fs, block);
    juce::Thread::sleep(300);  // let async engine rebuilds land
    juce::MessageManager::getInstance()->runDispatchLoopUntil(300);
    const int lat = plug.getLatencySamples();
    out.setSize(2, n);
    out.clear();
    juce::MidiBuffer midi;
    juce::AudioBuffer<float> buf(2, block);
    for (int s = 0; s < n + lat; s += block) {
        const int m = std::min(block, n + lat - s);
        buf.setSize(2, m, false, false, true);
        for (int c = 0; c < 2; ++c) {
            buf.clear(c, 0, m);
            const int k = std::max(0, std::min(m, n - s));
            if (k > 0)
                buf.copyFrom(c, 0, in, c, s, k);
        }
        plug.processBlock(buf, midi);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < m; ++i) {
                const int o = s + i - lat;
                if (o >= 0 && o < n)
                    out.setSample(c, o, buf.getSample(c, i));
            }
    }
    plug.releaseResources();
    return lat;
}

}  // namespace oslhost
