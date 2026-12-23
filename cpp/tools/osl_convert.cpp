// osl_convert: read any file the C++ tools read (WAV, AIFF/AIFC, FLAC) and write it as 32-bit float
// WAV with the same rate and channels. Also the test hook for the readers (tests/test_formats.py).
//   osl_convert in.flac out.wav
#include "osl/offline/AudioFile.h"
#include "osl/offline/CommandLine.h"

static int convert(const char* inputPath, const char* outputPath) {
    const osl::AudioFile file = osl::readAudio(inputPath);
    osl::writeWav(outputPath, file);
    std::printf("%s: %d Hz, %d ch, %lld frames\n", inputPath, file.sampleRate, file.channels,
                static_cast<long long>(file.frames()));
    return 0;
}

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: osl_convert in.{wav,aif,aiff,flac} out.wav\n");
        return 1;
    }
    return osl::runTool([&] { return convert(argv[1], argv[2]); });
}
