// osl_host_render: load any VST3 (or AU on macOS), render a file through it offline.
//   osl_host_render plugin.vst3|.component in.wav out.wav [param=value ...]
//   osl_host_render plugin.vst3 --list-params          (names, ids, current value text)
// Values: plain units for our own (ranged) params, "@0.5" = normalised 0..1, "#text" = parsed by the
// plugin from display text (e.g. "Gain=#+4.0 dB" for third-party plugins).
// Output is latency-compensated. Used for parity tests; osl_shootout does the same in-process.
#include "HostCommon.h"
#include "osl/offline/CommandLine.h"

namespace {

int listParameters(oslhost::PluginFile& file) {
    const auto plugin = file.create(48000);
    std::printf("%s (latency %d)\n", file.name().toRawUTF8(), plugin->getLatencySamples());
    for (auto* parameter : plugin->getParameters()) {
        const auto* hosted = dynamic_cast<juce::HostedAudioProcessorParameter*>(parameter);
        std::printf("  %-32s id=%-20s value=%s\n", parameter->getName(100).toRawUTF8(),
                    hosted ? hosted->getParameterID().toRawUTF8() : "", parameter->getCurrentValueAsText().toRawUTF8());
    }
    return 0;
}

juce::AudioBuffer<float> readFile(const juce::File& file, double& sampleRate) {
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (!reader)
        throw std::runtime_error(("cannot read " + file.getFullPathName()).toStdString());
    sampleRate = reader->sampleRate;
    const int frames = static_cast<int>(reader->lengthInSamples);
    juce::AudioBuffer<float> audio(2, frames);
    reader->read(&audio, 0, frames, 0, true, true);
    return audio;
}

void writeFile(const juce::File& file, const juce::AudioBuffer<float>& audio, double sampleRate) {
    file.deleteFile();
    const std::unique_ptr<juce::AudioFormatWriter> writer(
        juce::WavAudioFormat().createWriterFor(new juce::FileOutputStream(file), sampleRate, 2, 32, {}, 0));
    if (!writer)
        throw std::runtime_error(("cannot write " + file.getFullPathName()).toStdString());
    writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
}

int run(int argc, char** argv) {
    const auto pathFrom = [](const char* text) {
        return juce::File::getCurrentWorkingDirectory().getChildFile(juce::String::fromUTF8(text));
    };
    oslhost::PluginFile file(argv[1]);
    if (juce::String(argv[2]) == "--list-params")
        return listParameters(file);

    double sampleRate = 0;
    const auto input = readFile(pathFrom(argv[2]), sampleRate);
    const auto plugin = file.create(sampleRate);
    for (int i = 4; i < argc; ++i) {
        const juce::String setting(argv[i]);
        oslhost::setParameter(*plugin, setting.upToFirstOccurrenceOf("=", false, false),
                              setting.fromFirstOccurrenceOf("=", false, false));
    }
    writeFile(pathFrom(argv[3]), oslhost::render(*plugin, input, sampleRate), sampleRate);
    std::fprintf(stderr, "rendered %d samples, plugin latency %d\n", input.getNumSamples(),
                 plugin->getLatencySamples());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const juce::ScopedJuceInitialiser_GUI juceInitialiser;
    if (argc < 3 || (argc < 4 && juce::String(argv[2]) != "--list-params")) {
        std::fprintf(stderr, "usage: osl_host_render plugin in.wav out.wav [id=value ...] | plugin --list-params\n");
        return 1;
    }
    return osl::runTool([&] { return run(argc, argv); });
}
