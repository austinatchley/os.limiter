// zl_host_render: load any VST3 (or AU on macOS), render a WAV through it offline.
//   zl_host_render plugin.vst3|.component in.wav out.wav [param=value ...]
//   zl_host_render plugin.vst3 --list-params          (names, ids, current value text)
// Values: plain units for our own (ranged) params, "@0.5" = normalised 0..1, "#text" = parsed by the
// plugin from display text (e.g. "Gain=#+4.0 dB" for third-party plugins).
// Output is latency-compensated. Used for parity tests and for loudness-matched shootouts against
// other limiters (zlimiter/shootout.py).
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>

int main(int argc, char** argv) {
    juce::ScopedJuceInitialiser_GUI init;
    if (argc < 3 || (argc < 4 && juce::String(argv[2]) != "--list-params")) {
        std::fprintf(stderr, "usage: zl_host_render plugin in.wav out.wav [id=value ...] | plugin --list-params\n"); return 1;
    }
    juce::AudioPluginFormatManager fm; fm.addDefaultFormats();
    juce::OwnedArray<juce::PluginDescription> descs;
    for (auto* f : fm.getFormats())
        if (descs.isEmpty() && f->fileMightContainThisPluginType(argv[1])) f->findAllTypesForFile(descs, argv[1]);
    if (descs.isEmpty()) { std::fprintf(stderr, "no plugin found in %s\n", argv[1]); return 2; }

    if (juce::String(argv[2]) == "--list-params") {
        juce::String err;
        auto plug = fm.createPluginInstance(*descs[0], 48000, 512, err);
        if (!plug) { std::fprintf(stderr, "load failed: %s\n", err.toRawUTF8()); return 4; }
        std::printf("%s (latency %d)\n", descs[0]->name.toRawUTF8(), plug->getLatencySamples());
        for (auto* p : plug->getParameters()) {
            auto* hp = dynamic_cast<juce::HostedAudioProcessorParameter*>(p);
            std::printf("  %-32s id=%-20s value=%s\n", p->getName(100).toRawUTF8(),
                        hp ? hp->getParameterID().toRawUTF8() : "", p->getCurrentValueAsText().toRawUTF8());
        }
        return 0;
    }

    juce::AudioFormatManager afm; afm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> rd(afm.createReaderFor(juce::File(argv[2])));
    if (!rd) { std::fprintf(stderr, "cannot read %s\n", argv[2]); return 3; }
    const double fs = rd->sampleRate; const int n = static_cast<int>(rd->lengthInSamples), block = 512;

    juce::String err;
    auto plug = fm.createPluginInstance(*descs[0], fs, block, err);
    if (!plug) { std::fprintf(stderr, "load failed: %s\n", err.toRawUTF8()); return 4; }
    plug->setPlayConfigDetails(2, 2, fs, block);
    for (int i = 4; i < argc; ++i) {
        juce::String kv(argv[i]); auto id = kv.upToFirstOccurrenceOf("=", false, false);
        auto vs = kv.fromFirstOccurrenceOf("=", false, false);
        bool raw = vs.startsWith("@"), text = vs.startsWith("#");
        float v = vs.trimCharactersAtStart("@#").getFloatValue();
        bool found = false;
        for (auto* p : plug->getParameters())
            if (auto* hp = dynamic_cast<juce::HostedAudioProcessorParameter*>(p))
                if (hp->getParameterID() == id || p->getName(100).equalsIgnoreCase(id.replace("_", " "))) {
                    auto* r = dynamic_cast<juce::RangedAudioParameter*>(p);
                    float norm = raw ? v : text ? p->getValueForText(vs.substring(1))
                                                : (r ? r->convertTo0to1(v) : p->getValueForText(vs));
                    p->setValueNotifyingHost(norm); found = true;
                }
        if (!found) { std::fprintf(stderr, "unknown param %s\n", id.toRawUTF8()); return 5; }
    }
    plug->setNonRealtime(true);
    plug->prepareToPlay(fs, block);
    juce::Thread::sleep(300);                                  // let async engine rebuilds land
    juce::MessageManager::getInstance()->runDispatchLoopUntil(300);
    const int lat = plug->getLatencySamples();

    juce::AudioBuffer<float> in(2, n + lat), out(2, n);
    in.clear(); rd->read(&in, 0, n, 0, true, true);
    juce::MidiBuffer midi; juce::AudioBuffer<float> buf(2, block);
    for (int s = 0; s < n + lat; s += block) {
        int m = std::min(block, n + lat - s);
        buf.setSize(2, m, false, false, true);
        for (int c = 0; c < 2; ++c) buf.copyFrom(c, 0, in, c, s, m);
        plug->processBlock(buf, midi);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < m; ++i) { int o = s + i - lat; if (o >= 0 && o < n) out.setSample(c, o, buf.getSample(c, i)); }
    }
    juce::File(argv[3]).deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(new juce::FileOutputStream(juce::File(argv[3])), fs, 2, 32, {}, 0));
    w->writeFromAudioSampleBuffer(out, 0, n);
    std::fprintf(stderr, "rendered %d samples, plugin latency %d\n", n, lat);
    plug->releaseResources();
    return 0;
}
