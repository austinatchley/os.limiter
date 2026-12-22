// osl_ui_snapshot in.wav out.png [input_gain_dB] [scale] : plays a file through the real processor
// at UI frame rate, ticking the editor, then renders the editor to a PNG. For docs and visual review.
#include <juce_audio_formats/juce_audio_formats.h>
#include "../Source/PluginEditor.h"

int main(int argc, char** argv) {
    if (argc < 3) {
        std::puts("usage: osl_ui_snapshot in.wav out.png [gain_db] [scale] [k=v...]");
        return 1;
    }
    juce::ScopedJuceInitialiser_GUI gui;
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> rd(fm.createReaderFor(juce::File(argv[1])));
    if (!rd)
        return 2;
    juce::AudioBuffer<float> audio(2, (int)rd->lengthInSamples);
    rd->read(&audio, 0, (int)rd->lengthInSamples, 0, true, true);
    double fs = rd->sampleRate;

    OsLimiterProcessor proc;
    auto setParam = [&](const juce::String& id, float v) {
        if (auto* p = proc.apvts.getParameter(id))
            p->setValueNotifyingHost(p->convertTo0to1(v));
    };
    if (argc > 3)
        setParam("input_gain", (float)std::atof(argv[3]));
    float scale = argc > 4 ? (float)std::atof(argv[4]) : 2.f;
    for (int i = 5; i < argc; ++i) {
        auto kv = juce::StringArray::fromTokens(argv[i], "=", "");
        if (kv.size() == 2)
            setParam(kv[0], kv[1].getFloatValue());
    }
    juce::MessageManager::getInstance()->runDispatchLoopUntil(50);  // let async engine rebuilds land
    proc.prepareToPlay(fs, 512);
    std::unique_ptr<juce::AudioProcessorEditor> ed(proc.createEditor());
    auto* zed = dynamic_cast<OsLimiterEditor*>(ed.get());
    ed->setSize(OsLimiterEditor::kW, OsLimiterEditor::kH);

    const int frame = (int)(fs / 60);
    juce::AudioBuffer<float> blk(2, frame);
    juce::MidiBuffer midi;
    const int stop = (int)(audio.getNumSamples() * 0.9);
    for (int s = 0; s + frame <= stop; s += frame) {
        for (int c = 0; c < 2; ++c)
            blk.copyFrom(c, 0, audio, c, s, frame);
        proc.processBlock(blk, midi);
        zed->tick();
    }
    auto img = ed->createComponentSnapshot(ed->getLocalBounds(), true, scale);
    juce::File out(argv[2]);
    out.deleteFile();
    juce::FileOutputStream os(out);
    juce::PNGImageFormat().writeImageToStream(img, os);
    std::printf("wrote %s (%dx%d)\n", argv[2], img.getWidth(), img.getHeight());
    return 0;
}
