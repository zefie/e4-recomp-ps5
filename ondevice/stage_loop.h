// Music for the first start, from the player's own package: the first loop of stage 2, "Fireworks for Lovers".
#pragma once
#include <cstdint>
#include <vector>

namespace rex::filesystem {
class IFileSystem;
}

namespace e4 {

/** 48 kHz stereo that repeats without a seam. Empty when the package does not hold it as expected. */
std::vector<int16_t> ReadStageLoop(rex::filesystem::IFileSystem& files);

}  // namespace e4
