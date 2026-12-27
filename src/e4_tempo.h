// Finds the tempo of a song.
#pragma once
#include <span>
#include <rex/types.h>

struct E4Tempo {
  double bpm = 120;
  double first_beat = 0;  // seconds, within the first bar of four
  bool found = false;
};
/** @param pcm interleaved stereo at 44100 Hz. @param known the tempo if it is known, else 0. */
E4Tempo E4FindTempo(std::span<const i16> pcm, double known = 0);
