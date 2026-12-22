// osl_convert: read any file the C++ tools read (WAV, AIFF/AIFC, FLAC) and write it as 32-bit float
// WAV with the same rate and channels. Also the test hook for the readers (tests/test_formats.py).
//   osl_convert in.flac out.wav
#include <cstdio>
#include <exception>

#include "osl/Wav.h"

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: osl_convert in.{wav,aif,aiff,flac} out.wav\n");
        return 1;
    }
    try {
        osl::Wav w = osl::readAudio(argv[1]);
        osl::writeWav(argv[2], w);
        std::printf("%s: %d Hz, %d ch, %zu frames\n", argv[1], w.fs, w.ch, w.d.size() / static_cast<size_t>(w.ch));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 2;
    }
    return 0;
}
