// osl_ui_snapshot in.wav out.png [input_gain_dB] [scale] [param=value ...] : plays a file through the real
// processor at UI frame rate, ticking the editor, then renders the editor to a PNG. For docs and visual review.
#include <juce_audio_formats/juce_audio_formats.h>
#include "../Source/PluginEditor.h"

namespace {

struct Options {
    juce::File input, output;
    float scale = 2.f;
    std::vector<std::pair<juce::String, float>> parameters;
};

Options parseOptions(const juce::StringArray& args) {
    const auto folder = juce::File::getCurrentWorkingDirectory();
    Options options;
    options.input = folder.getChildFile(args[0]);
    options.output = folder.getChildFile(args[1]);
    if (args.size() > 2)
        options.parameters.push_back({"input_gain", args[2].getFloatValue()});
    if (args.size() > 3)
        options.scale = args[3].getFloatValue();
    for (int i = 4; i < args.size(); ++i)
        options.parameters.push_back({args[i].upToFirstOccurrenceOf("=", false, false),
                                      args[i].fromFirstOccurrenceOf("=", false, false).getFloatValue()});
    return options;
}

// Plays the first 90 % of the audio, one UI frame at a time.
void play(OsLimiterProcessor& processor, OsLimiterEditor& editor, const juce::AudioBuffer<float>& audio, double fs) {
    const int frame = static_cast<int>(fs / 60), end = static_cast<int>(audio.getNumSamples() * 0.9);
    juce::AudioBuffer<float> block(2, frame);
    juce::MidiBuffer midi;
    for (int start = 0; start + frame <= end; start += frame) {
        for (int ch = 0; ch < 2; ++ch)
            block.copyFrom(ch, 0, audio, ch, start, frame);
        processor.processBlock(block, midi);
        editor.tick();
    }
}

void writePng(const juce::Image& image, const juce::File& file) {
    file.deleteFile();
    juce::FileOutputStream stream(file);
    juce::PNGImageFormat().writeImageToStream(image, stream);
    std::printf("wrote %s (%dx%d)\n", file.getFullPathName().toRawUTF8(), image.getWidth(), image.getHeight());
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::puts("usage: osl_ui_snapshot in.wav out.png [gain_db] [scale] [k=v...]");
        return 1;
    }
    const juce::ScopedJuceInitialiser_GUI juceInitialiser;
    const Options options = parseOptions(juce::StringArray(argv + 1, argc - 1));

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(options.input));
    if (!reader) {
        std::fprintf(stderr, "cannot read %s\n", options.input.getFullPathName().toRawUTF8());
        return 2;
    }
    const int frames = static_cast<int>(reader->lengthInSamples);
    juce::AudioBuffer<float> audio(2, frames);
    reader->read(&audio, 0, frames, 0, true, true);

    OsLimiterProcessor processor;
    for (const auto& [id, value] : options.parameters)
        if (auto* parameter = processor.apvts.getParameter(id))
            parameter->setValueNotifyingHost(parameter->convertTo0to1(value));
    juce::MessageManager::getInstance()->runDispatchLoopUntil(50);  // let async engine rebuilds land
    processor.prepareToPlay(reader->sampleRate, 512);

    OsLimiterEditor editor(processor);
    editor.setSize(OsLimiterEditor::kW, OsLimiterEditor::kH);
    play(processor, editor, audio, reader->sampleRate);
    const auto start = juce::Time::getMillisecondCounterHiRes();
    for (int i = 0; i < 20; ++i)
        editor.createComponentSnapshot(editor.getLocalBounds(), true, options.scale);
    std::printf("%.1f ms to draw everything\n", (juce::Time::getMillisecondCounterHiRes() - start) / 20);
    writePng(editor.createComponentSnapshot(editor.getLocalBounds(), true, options.scale), options.output);
    return 0;
}
