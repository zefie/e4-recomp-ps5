// The player's own songs for S4: the files in the music folder.
#pragma once
#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include <rex/types.h>

struct E4Song {
  std::string file;  // name in the folder
  std::u16string title, artist;
  u64 size = 0;
  double seconds = 0, bpm = 0, first_beat = 0;  // 0 seconds: not known yet
  bool bad = false;                             // cannot be played
  double gain = 0;                              // 0: made as loud as the game's music
};
struct E4Sound {
  E4Song song;
  std::vector<i16> pcm;  // stereo, 44100 Hz. Its end may still be silent while the worker fills it
  std::atomic<bool> known{true};  // before that only the names in song are right
};

/** Songs that come with the app, with everything about them known. Their files are relative to the music folder. */
void E4SongsPresets(std::vector<E4Song> songs);
/** Those whose file is there. */
std::vector<E4Song> E4Presets();
/**
 * Looks into the folder again. Its worker then finds the tempo of new songs while E4SongsBusy is on,
 * which it is except in an S4 game.
 */
void E4SongsScan();
void E4SongsBusy(bool on);
std::vector<E4Song> E4Songs();
/** Asks for a song's sound. The last one asked for counts. */
void E4SongLoad(const std::string& file);
/** The sound that was asked for, once, when its beginning is there. Null before. */
std::shared_ptr<E4Sound> E4SongTake();
