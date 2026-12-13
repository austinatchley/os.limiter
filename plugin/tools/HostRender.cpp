// zl_host_render: load a VST3 (the real plugin binary), render a WAV through it offline.
//   zl_host_render plugin.vst3 in.wav out.wav [param_id=value ...]   (values in display units)
// Output is latency-compensated. Used for plugin-vs-engine parity and batch listening renders.
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>

int main(int argc, char** argv) {
    juce::ScopedJuceInitialiser_GUI init;
    if (argc < 4) { std::fprintf(stderr, "usage: zl_host_render plugin.vst3 in.wav out.wav [id=value ...]\n"); return 1; }
    juce::AudioPluginFormatManager fm; fm.addFormat(new juce::VST3PluginFormat());
    juce::OwnedArray<juce::PluginDescription> descs;
    juce::VST3PluginFormat vst3; vst3.findAllTypesForFile(descs, argv[1]);
    if (descs.isEmpty()) { std::fprintf(stderr, "no plugin found in %s\n", argv[1]); return 2; }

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
        bool raw = vs.startsWith("@");                         // @0.5 = normalised value (choices)
        float v = vs.trimCharactersAtStart("@").getFloatValue();
        bool found = false;
        for (auto* p : plug->getParameters())
            if (auto* hp = dynamic_cast<juce::HostedAudioProcessorParameter*>(p))
                if (hp->getParameterID() == id || p->getName(100).equalsIgnoreCase(id.replace("_", " "))) {
                    auto* r = dynamic_cast<juce::RangedAudioParameter*>(p);
                    float norm = raw ? v : (r ? r->convertTo0to1(v) : p->getValueForText(juce::String(v)));
                    p->setValueNotifyingHost(norm); found = true;
                }
        if (!found) { std::fprintf(stderr, "unknown param %s\n", id.toRawUTF8()); return 5; }
    }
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
