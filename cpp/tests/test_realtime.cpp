// The audio path: no allocation, and the same output whatever the host's block size.
#include <atomic>
#include <cstdlib>
#include <new>

#include "Helpers.h"

namespace {
std::atomic<int> allocations{0};
std::atomic<bool> countAllocations{false};
}  // namespace

void* operator new(std::size_t size) {
    if (countAllocations)
        ++allocations;
    if (void* memory = std::malloc(size))
        return memory;
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept {
    std::free(memory);
}
void operator delete(void* memory, std::size_t) noexcept {
    std::free(memory);
}

TEST_CASE("the block size does not change the output") {
    constexpr int kMaxBlock = 4096;
    const test::Audio input = test::bassAndNoise(3 * 48000, 1);
    for (const auto& variant : test::allVariants()) {
        const auto renderInBlocksOf = [&](int blockSize) {
            osl::Limiter limiter;
            limiter.prepare(48000, kMaxBlock, variant.config());
            test::Audio audio = input;
            test::process(limiter, audio, blockSize);
            return audio;
        };
        const test::Audio reference = renderInBlocksOf(kMaxBlock);
        for (const int blockSize : {1, 7, 64, 333, 1024}) {
            CAPTURE(variant.name);
            CAPTURE(blockSize);
            const test::Audio output = renderInBlocksOf(blockSize);
            CHECK(output.left.items == reference.left.items);
            CHECK(output.right.items == reference.right.items);
        }
    }
}

TEST_CASE("processing and live parameter changes never allocate") {
    constexpr int kBlockSize = 512, kBlocks = 200;
    const test::Audio input = test::bassAndNoise(kBlocks * kBlockSize, 1);
    for (const auto& variant : test::allVariants()) {
        osl::Limiter limiter;
        limiter.prepare(48000, kBlockSize, variant.config());
        test::Audio audio = input;

        allocations = 0;
        countAllocations = true;
        for (int block = 0; block < kBlocks; ++block) {
            if (block % 10 == 0) {
                limiter.setCharacter((block % 30) / 30.0);
                limiter.setInputGainDb(block % 7);
                limiter.setCeilingDb(-0.6 - 0.1 * (block % 3));
                limiter.setSlotParam("linker", "min", (block % 20) / 20.0);
            }
            limiter.process(&audio.left[block * kBlockSize], &audio.right[block * kBlockSize], kBlockSize);
        }
        countAllocations = false;

        CAPTURE(variant.name);
        CHECK(allocations == 0);
    }
}
