// Music for the first start, from the player's own package: loops from all over stage 2, "Fireworks for Lovers".
#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace rex::filesystem {
class IFileSystem;
}

namespace e4 {

/** 48 kHz stereo, each one phrase of 16 beats long. */
using StageLoops = std::array<std::vector<int16_t>, 7>;

constexpr size_t kPhraseFrames = 48000 * 8;  // 16 beats at 120 per minute

/** False when the package does not hold them as expected. */
bool ReadStageLoops(rex::filesystem::IFileSystem& files, StageLoops& loops);

/**
 * Plays the loops as the game does: each recording once per phrase, started again on the beat. They are a little
 * shorter than the phrase, so repeating them end to end would stumble.
 */
class LoopPlayer {
 public:
  explicit LoopPlayer(StageLoops loops) : loops_(std::move(loops)) {}
  /** The loop to go to at the next bar. */
  void SetLoop(size_t loop) { next_ = loop < loops_.size() ? loop : loops_.size() - 1; }
  void ToggleMute() { mute_ = !mute_; }
  void FadeOut() { stop_ = true; }
  /** Writes stereo frames. False once it has faded out. */
  bool Fill(int16_t* out, size_t frames);

 private:
  StageLoops loops_;
  std::atomic<size_t> next_{0};
  std::atomic<bool> mute_{false}, stop_{false};
  size_t loop_ = 0, before_ = 0, at_ = 0;
  float volume_ = 0, sound_ = 1, blend_ = 1;
};

}  // namespace e4
