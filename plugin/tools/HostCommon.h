// Plugin hosting shared by osl_host_render and osl_shootout: load a VST3/AU, set parameters by id or
// name, render a stereo buffer offline with the plugin's latency compensated. Errors are exceptions.
#pragma once
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include <stdexcept>

namespace oslhost {

constexpr int kBlockSize = 512;

// A plugin file, ready to make instances of.
class PluginFile {
public:
    explicit PluginFile(const juce::String& path) {
        formats_.addDefaultFormats();
        for (auto* format : formats_.getFormats())
            if (found_.isEmpty() && format->fileMightContainThisPluginType(path))
                format->findAllTypesForFile(found_, path);
        if (found_.isEmpty())
            throw std::runtime_error(("no plugin found in " + path).toStdString());
    }

    juce::String name() const { return found_[0]->name; }

    std::unique_ptr<juce::AudioPluginInstance> create(double fs) {
        juce::String error;
        auto plugin = formats_.createPluginInstance(*found_[0], fs, kBlockSize, error);
        if (!plugin)
            throw std::runtime_error(("load failed: " + error).toStdString());
        plugin->setPlayConfigDetails(2, 2, fs, kBlockSize);
        return plugin;
    }

private:
    juce::AudioPluginFormatManager formats_;
    juce::OwnedArray<juce::PluginDescription> found_;
};

// "@0.5" = normalised 0..1; "#text" = parsed by the plugin from display text (e.g. "#+4.0 dB" for third-party
// plugins); otherwise plain units for our own (ranged) parameters, display text for the others.
inline float normalisedValue(const juce::AudioProcessorParameter& parameter, const juce::String& value) {
    if (value.startsWith("@"))
        return value.substring(1).getFloatValue();
    if (value.startsWith("#"))
        return parameter.getValueForText(value.substring(1));
    if (const auto* ranged = dynamic_cast<const juce::RangedAudioParameter*>(&parameter))
        return ranged->convertTo0to1(value.getFloatValue());
    return parameter.getValueForText(value);
}

// `id` is the parameter's id, or its name with "_" for spaces.
inline void setParameter(juce::AudioPluginInstance& plugin, const juce::String& id, const juce::String& value) {
    bool found = false;
    for (auto* parameter : plugin.getParameters()) {
        const auto* hosted = dynamic_cast<juce::HostedAudioProcessorParameter*>(parameter);
        if (!hosted)
            continue;
        if (hosted->getParameterID() == id || parameter->getName(100).equalsIgnoreCase(id.replace("_", " "))) {
            parameter->setValueNotifyingHost(normalisedValue(*parameter, value));
            found = true;
        }
    }
    if (!found)
        throw std::runtime_error(("unknown param " + id).toStdString());
}

// Renders a stereo buffer; the result is as long and lined up with it. Set the parameters first.
inline juce::AudioBuffer<float> render(juce::AudioPluginInstance& plugin, const juce::AudioBuffer<float>& input,
                                       double fs) {
    plugin.setNonRealtime(true);
    plugin.prepareToPlay(fs, kBlockSize);
    juce::Thread::sleep(300);  // let async engine rebuilds land
    juce::MessageManager::getInstance()->runDispatchLoopUntil(300);

    // Silence behind the input flushes the plugin's latency.
    const int frames = input.getNumSamples(), latency = plugin.getLatencySamples();
    juce::AudioBuffer<float> audio(2, frames + latency);
    audio.clear();
    for (int ch = 0; ch < 2; ++ch)
        audio.copyFrom(ch, 0, input, ch, 0, frames);

    juce::MidiBuffer midi;
    for (int start = 0; start < audio.getNumSamples(); start += kBlockSize) {
        const int count = std::min(kBlockSize, audio.getNumSamples() - start);
        juce::AudioBuffer<float> block(audio.getArrayOfWritePointers(), 2, start, count);
        plugin.processBlock(block, midi);
    }
    plugin.releaseResources();

    juce::AudioBuffer<float> output(2, frames);
    for (int ch = 0; ch < 2; ++ch)
        output.copyFrom(ch, 0, audio, ch, latency, frames);
    return output;
}

}  // namespace oslhost
