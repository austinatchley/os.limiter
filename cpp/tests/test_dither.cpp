// Dither (Dither.h): rounding error that is noise, whatever the signal.
#include "Helpers.h"

#include "osl/Dither.h"

namespace {

constexpr int kFrames = 200000;

test::Audio dithered(test::Audio audio, int bits, int blockSize = kFrames) {
    osl::Dither dither;
    dither.reset();
    dither.setBits(bits);
    for (int start = 0; start < audio.frames(); start += blockSize)
        dither.process(&audio.left[start], &audio.right[start], std::min(blockSize, audio.frames() - start));
    return audio;
}

double stepsPerUnit(int bits) {
    return std::pow(2.0, bits - 1);
}

}  // namespace

TEST_CASE("dither that is off changes nothing") {
    const test::Audio input = test::bassAndNoise(kFrames, 1);
    const test::Audio output = dithered(input, osl::Dither::kOff);
    CHECK(output.left.items == input.left.items);
    CHECK(output.right.items == input.right.items);
}

TEST_CASE("dithered samples are whole steps of the bit depth, and never beyond full scale") {
    for (const int bits : {16, 24}) {
        CAPTURE(bits);
        const test::Audio output = dithered(test::bassAndNoise(kFrames, 1), bits);  // peaks above full scale
        bool whole = true;
        for (const float sample : output.left) {
            const double steps = static_cast<double>(sample) * stepsPerUnit(bits);
            whole = whole && steps == std::round(steps);
        }
        CHECK(whole);
        CHECK(test::samplePeak(output) <= 1.0);
    }
}

TEST_CASE("the rounding error has the same average and power wherever the signal lies between two steps") {
    for (const int bits : {16, 24})
        for (const double position : {0.0, 0.25, 0.5, 0.8}) {
            CAPTURE(bits);
            CAPTURE(position);
            const double steps = stepsPerUnit(bits);
            const test::Audio output = dithered(test::Audio(kFrames, static_cast<float>(position / steps)), bits);
            double sum = 0, power = 0;
            for (const float sample : output.left) {
                const double error = static_cast<double>(sample) * steps - position;
                sum += error;
                power += error * error;
            }
            CHECK(std::abs(sum / kFrames) < 0.01);
            CHECK(std::abs(power / kFrames - 0.25) < 0.01);
        }
}

TEST_CASE("the dither noise differs between the channels") {
    const test::Audio output = dithered(test::Audio(kFrames), 16);
    double cross = 0;
    for (int i = 0; i < kFrames; ++i)
        cross += static_cast<double>(output.left[i]) * static_cast<double>(output.right[i]);
    CHECK(std::abs(cross * stepsPerUnit(16) * stepsPerUnit(16) / kFrames) < 0.01);
}

TEST_CASE("dither does not depend on the block size") {
    const test::Audio input = test::bassAndNoise(kFrames, 1);
    CHECK(dithered(input, 24, 333).right.items == dithered(input, 24).right.items);
}
