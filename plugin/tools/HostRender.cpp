// osl_host_render: load any VST3 (or AU on macOS), render a WAV through it offline.
//   osl_host_render plugin.vst3|.component in.wav out.wav [param=value ...]
//   osl_host_render plugin.vst3 --list-params          (names, ids, current value text)
// Values: plain units for our own (ranged) params, "@0.5" = normalised 0..1, "#text" = parsed by the
// plugin from display text (e.g. "Gain=#+4.0 dB" for third-party plugins).
// Output is latency-compensated. Used for parity tests and by osl_shootout (osl_shootout
// does the same in-process, see HostCommon.h).
#include "HostCommon.h"

int main(int argc, char** argv) {
    juce::ScopedJuceInitialiser_GUI init;
    if (argc < 3 || (argc < 4 && juce::String(argv[2]) != "--list-params")) {
        std::fprintf(stderr, "usage: osl_host_render plugin in.wav out.wav [id=value ...] | plugin --list-params\n");
        return 1;
    }
    oslhost::Host host;
    if (auto e = host.find(argv[1]); e.isNotEmpty()) {
        std::fprintf(stderr, "%s\n", e.toRawUTF8());
        return 2;
    }

    if (juce::String(argv[2]) == "--list-params") {
        juce::String err;
        auto plug = host.create(48000, 512, err);
        if (!plug) {
            std::fprintf(stderr, "load failed: %s\n", err.toRawUTF8());
            return 4;
        }
        std::printf("%s (latency %d)\n", host.descs[0]->name.toRawUTF8(), plug->getLatencySamples());
        for (auto* p : plug->getParameters()) {
            auto* hp = dynamic_cast<juce::HostedAudioProcessorParameter*>(p);
            std::printf("  %-32s id=%-20s value=%s\n", p->getName(100).toRawUTF8(),
                        hp ? hp->getParameterID().toRawUTF8() : "", p->getCurrentValueAsText().toRawUTF8());
        }
        return 0;
    }

    juce::AudioFormatManager afm;
    afm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> rd(afm.createReaderFor(juce::File(argv[2])));
    if (!rd) {
        std::fprintf(stderr, "cannot read %s\n", argv[2]);
        return 3;
    }
    const double fs = rd->sampleRate;
    const int n = static_cast<int>(rd->lengthInSamples), block = 512;

    juce::String err;
    auto plug = host.create(fs, block, err);
    if (!plug) {
        std::fprintf(stderr, "load failed: %s\n", err.toRawUTF8());
        return 4;
    }
    oslhost::configure(*plug, fs, block);
    for (int i = 4; i < argc; ++i) {
        juce::String kv(argv[i]);
        auto id = kv.upToFirstOccurrenceOf("=", false, false), vs = kv.fromFirstOccurrenceOf("=", false, false);
        if (!oslhost::setParam(*plug, id, vs)) {
            std::fprintf(stderr, "unknown param %s\n", id.toRawUTF8());
            return 5;
        }
    }
    juce::AudioBuffer<float> in(2, n), out;
    in.clear();
    rd->read(&in, 0, n, 0, true, true);
    const int lat = oslhost::render(*plug, in, out, fs, block);
    juce::File(argv[3]).deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w(
        wav.createWriterFor(new juce::FileOutputStream(juce::File(argv[3])), fs, 2, 32, {}, 0));
    w->writeFromAudioSampleBuffer(out, 0, n);
    std::fprintf(stderr, "rendered %d samples, plugin latency %d\n", n, lat);
    return 0;
}
