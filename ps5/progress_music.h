// Plays the music of the first start until the engine needs the sound output.
#pragma once
#include <cstdint>
#include <vector>

namespace e4 {

/** Repeats 48 kHz stereo in a thread of its own. Without a sound output nothing happens. */
void PlayMusic(std::vector<int16_t> loop);
/** Fades out and gives the output back. */
void StopMusic();

}  // namespace e4
