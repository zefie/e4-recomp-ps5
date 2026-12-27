// S4's music: more presets than the game's two, and the player's own songs behind "Play Ur Muzik". Both are shown in the
// game's preset list and play in place of the first preset's recording, while the beat clock gets their tempo.
// See e4_songs.cpp for the files.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>

#include <rex/filesystem/file.h>
#include <rex/filesystem/file_open.h>
#include <rex/filesystem/file_system.h>
#include <rex/kernel/title_runtime.h>
#include <rex/kernel/xma_override.h>
#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>

#include "e4_online.h"
#include "e4_songs.h"
#include "generated/default/e4_funcs.h"

namespace {

constexpr u32 kBeatsPerBar = 4;

constexpr u32 kS4 = 0x828B9808;         // +1 on, +4 what it does, +856 the preset
constexpr u32 kPreset = kS4 + 856;
constexpr u32 kClock = 0x8284BB58;      // the beat clock
constexpr u32 kPads = 0x881792F0;       // +5 and +117 are up
constexpr u32 kRecording = 479, kCue = 15;  // the first preset's
constexpr u32 kRunsPresets = 5;

/** What plays in place of the recording. */
struct Track {
  std::u16string title, artist, kind, number;
  double bpm = 120, first_beat = 0;
  std::shared_ptr<const E4Sound> sound;
  std::span<const i16> Pcm() const { return sound ? std::span<const i16>(sound->pcm) : std::span<const i16>(); }
  bool Known() const { return !sound || sound->known.load(std::memory_order_acquire); }
  double Seconds() const { return sound && Known() ? sound->song.seconds : static_cast<double>(Pcm().size() / 2) / 44100; }
  u32 Bars() const { return static_cast<u32>(std::max(0., Seconds() - first_beat) * bpm / 60 / kBeatsPerBar); }
};
Track g_track;  // the one that plays, or is next
std::vector<rex::kernel::XMAPacketMark> g_marks;
std::atomic<bool> g_marked{false};       // the recording is known, so others can play in its place
bool g_ours = false;   // our track is the one that plays
bool g_force = false;  // the next cue is for our track
bool g_menu = false;   // the preset list handles its input
i32 g_menu_cue = -1;
bool g_list = false;   // the preset list is being drawn
bool g_restarted = false;

bool g_restart = false;  // the game starts finished music again

// The list shows three at a time: the game's two presets and ours, or the player's songs.
constexpr u32 kSong = 2;        // kPreset in a game with one that is not the game's own
constexpr size_t kRows = 3, kGamePresets = 2, kLongestName = 34;
bool g_user = false;            // the player's songs
std::vector<E4Song> g_songs;    // as listed. The game's own two are empty
size_t g_song = 0;
bool Ours() { return g_user || g_song >= kGamePresets; }
std::chrono::steady_clock::time_point g_chosen;  // when
bool g_loading = false;         // the chosen one has not started yet
bool g_learning = false;        // it plays, but its tempo is not known yet
int g_texts = 0;                // drawn so far in this pass of the list

void StoreF64(u8* base, u32 address, double value) {
  u64 bits;
  std::memcpy(&bits, &value, 8);
  REX_STORE_U64(address, bits);
}
void StoreF32(u8* base, u32 address, float value) {
  u32 bits;
  std::memcpy(&bits, &value, 4);
  REX_STORE_U32(address, bits);
}
void StoreText(u8* base, u32 address, std::u16string_view text) {
  for (size_t i = 0; i <= text.size(); ++i) REX_STORE_U16(address + static_cast<u32>(i) * 2, i < text.size() ? text[i] : 0);
}

/** The game shows its first preset's names while this track plays, so they change with it. */
void NameTrack(u8* base, bool ours) {
  struct Name {
    u32 at;
    std::u16string Track::*ours;
    std::u16string own;
  };
  static Name names[] = {{0x82115200, &Track::title, {}}, {0x82115300, &Track::artist, {}}, {0x82115400, &Track::kind, {}}, {0x82226B5C, &Track::number, {}}};
  for (Name& name : names) {
    if (name.own.empty()) {
      while (const char16_t c = REX_LOAD_U16(name.at + static_cast<u32>(name.own.size()) * 2)) name.own += c;
    }
    E4SetText(base, name.at, ours ? std::u16string_view(g_track.*name.ours) : std::u16string_view(name.own));
  }
}

/** Marks the packets of the recording that this track replaces. */
bool MarkRecording(rex::filesystem::IFile& file) {
  const auto number = [&](u64 at) -> u64 {
    u8 b[4] = {};
    const auto got = file.Read(b, at);
    return got && *got == 4 ? u64{b[0]} << 24 | u64{b[1]} << 16 | u64{b[2]} << 8 | b[3] : 0;
  };
  constexpr size_t kPacket = 2048, kHeader = 4, kBits = (kPacket - kHeader) * 8;
  const u64 entry = number(0x14) + kRecording * 24, start = number(0x2C) + number(entry + 8);
  std::vector<u8> data(static_cast<size_t>(number(entry + 12)));
  if (data.empty() || data.size() > (32u << 20) || data.size() % kPacket) return false;
  for (size_t have = 0; have < data.size();) {
    const auto got = file.Read(std::span<u8>(data).subspan(have, std::min<size_t>(data.size() - have, 1u << 20)), start + have);
    if (!got || *got == 0) return false;
    have += *got;
  }
  // Without the packets' headers the frames follow each other. Each begins with its length in 15 bits and ends with
  // a bit that tells whether another begins in the same packet.
  const size_t packets = data.size() / kPacket;
  const auto bit = [&](size_t at) { return data[at / kBits * kPacket + kHeader + at % kBits / 8] >> (7 - at % 8) & 1u; };
  u32 frame = 0;
  g_marks.clear();
  for (size_t p = 0; p < packets; ++p) {
    const u8* const packet = data.data() + p * kPacket;
    g_marks.push_back({rex::kernel::HashXMAPacket(packet), frame});
    size_t at = p * kBits + ((packet[0] & 3u) << 13 | u32{packet[1]} << 5 | packet[2] >> 3);
    while (at / kBits == p && at + 15 <= packets * kBits) {
      size_t length = 0;
      for (size_t i = 0; i < 15; ++i) length = length << 1 | bit(at + i);
      if (length <= 15 || length == 0x7FFF || at + length > packets * kBits) break;
      ++frame;
      at += length;
      if (!bit(at - 1)) break;
    }
  }
  std::ranges::sort(g_marks, {}, &rex::kernel::XMAPacketMark::hash);
  REXLOG_INFO("added presets: {} packets, {} frames", packets, frame);
  return frame > 0;
}

bool InPresetGame(u8* base) { return Ours() && REX_LOAD_U8(kS4 + 1) && REX_LOAD_U32(kS4 + 4) == kRunsPresets && REX_LOAD_U32(kPreset) == 2; }

void PlayCue(PPCContext& ctx, u8* base, u32 cue, bool ours) {
  g_force = ours;
  ctx.r3.u64 = cue;
  sub_8228BBC0(ctx, base);
  g_force = false;
}

}  // namespace

void E4PresetStart(rex::kernel::TitleRuntime& title) {
  if (g_marked) return;
  const auto song = [](const char* file, const char16_t* name, double seconds, double bpm, double first_beat, double gain) {
    E4Song out;
    out.file = std::string("presets/") + file;
    out.title = name;
    out.artist = u"zefie";
    out.seconds = seconds;
    out.bpm = bpm;
    out.first_beat = first_beat;
    out.gain = gain;
    return out;
  };
  E4SongsPresets({song("new-genesis-remaster.flac", u"New Genesis Remaster", 208, 120, 0, 1), song("lunar-steps.flac", u"Lunar Steps", 153.06, 120, 0, .72),
                  song("lunar-steps-remix.flac", u"Lunar Steps (Remix)", 82.52, 160, 0, .5), song("eternal-remix.mp3", u"Eternal (Remix)", 203.28, 152, .01, .37)});
  auto opened = title.GetFileSystem().Open("game:\\Media\\Sounds\\XenonE3MusicALL.xwb", {.disposition = rex::filesystem::Disposition::kOpen, .access = rex::filesystem::Access::kReadAccess});
  if (!opened || !opened->file) return;
  std::thread([file = std::move(opened->file)] {
    g_marked = MarkRecording(*file);
    // The tempo of new songs takes a while to find, so that begins long before the player gets to S4.
    E4SongsScan();
    E4SongsBusy(true);
  }).detach();
}

// Plays a cue.
REX_EXTERN(__imp__sub_8228BBC0);
REX_HOOK_RAW(sub_8228BBC0) {
  if (g_menu) {
    g_menu_cue = ctx.r3.s32;
    return;
  }
  const u32 cue = ctx.r3.u32;
  const bool before = g_ours;
  // A restart asks for the cue that this track took the place of.
  g_ours = g_marked && !g_track.Pcm().empty() && (g_force || (InPresetGame(base) && (cue == 5 || cue == kCue)) || (g_restart && g_ours && cue == kCue));
  if (g_ours) {
    rex::kernel::SetXMAOverride(g_marks, g_track.Pcm());
    ctx.r3.u64 = kCue;
    REXLOG_INFO("{}: playing", g_user ? "own music" : "added preset");
  } else {
    rex::kernel::SetXMAOverride({}, {});
  }
  if (g_ours || before) NameTrack(base, g_ours);
  __imp__sub_8228BBC0(ctx, base);
}

/**
 * Every cue that starts gets an event for its end, and the game starts the music again when that is set. The end of a
 * cue that was just replaced is told late, when the memory of its event may already be the next one's. The new music
 * then starts again at once, which replaces it, and so on in every frame. So an event only counts when its cue has
 * really stopped.
 */
void IgnoreLateEnds(PPCContext& ctx, u8* base) {
  constexpr u32 kRecords = 0x883BF700;  // a vector: first at +4, end at +8. Record: cue, number, count, event
  constexpr u32 kStopped = 0x20;
  const u32 first = REX_LOAD_U32(kRecords + 4), end = REX_LOAD_U32(kRecords + 8);
  const PPCContext before = ctx;
  const u32 stack = before.r1.u32 - 256;
  for (u32 at = first; first && at < end; at += 4) {
    const u32 cue = REX_LOAD_U32(REX_LOAD_U32(at)), event = REX_LOAD_U32(REX_LOAD_U32(at) + 12);
    if (!cue || !event) continue;
    REX_STORE_U32(stack, before.r1.u32);
    REX_STORE_U64(stack + 120, 0);  // do not wait
    ctx.r1.u64 = stack;
    ctx.r3.u64 = event;
    ctx.r4.u64 = 3;
    ctx.r5.u64 = 1;
    ctx.r6.u64 = 0;
    ctx.r7.u64 = stack + 120;
    __imp__KeWaitForSingleObject(ctx, base);  // resets it
    if (ctx.r3.u32 == 0) {
      REX_STORE_U32(stack + 112, kStopped);
      ctx.r3.u64 = cue;
      ctx.r4.u64 = stack + 112;
      REX_CALL_INDIRECT_FUNC(REX_LOAD_U32(REX_LOAD_U32(cue) + 8));  // IXACTCue::GetState
      if (REX_LOAD_U32(stack + 112) & kStopped) {
        ctx.r3.u64 = event;
        ctx.r4.u64 = 0;
        ctx.r5.u64 = 0;
        __imp__KeSetEvent(ctx, base);
      }
    }
    ctx = before;
  }
}

// Every frame: starts music that has ended again.
REX_EXTERN(__imp__sub_8228A5B8);
REX_HOOK_RAW(sub_8228A5B8) {
  IgnoreLateEnds(ctx, base);
  g_restart = true;
  __imp__sub_8228A5B8(ctx, base);
  g_restart = false;
}

/** Gives the beat clock the tempo of our track. Its time runs on. */
void SetClock(u8* base) {
  const double kBeat = 60 / g_track.bpm;
  StoreF64(base, kClock + 32, kBeat * kBeatsPerBar);
  StoreF64(base, kClock + 40, kBeat);
  StoreF64(base, kClock + 48, kBeat / 960);
  REX_STORE_U32(kClock + 60, g_track.Bars());
  REX_STORE_U32(kClock + 64, kBeatsPerBar);
  StoreF64(base, kClock + 72, g_track.bpm);
  StoreF64(base, kClock + 80, g_track.first_beat);
}

// Sets the beat clock for a cue.
REX_EXTERN(__imp__sub_8228E688);
REX_HOOK_RAW(sub_8228E688) {
  const u32 cue = ctx.r3.u32;
  __imp__sub_8228E688(ctx, base);
  if (!g_ours || cue != kCue + 1) return;
  SetClock(base);
}

// Starts the music of a game.
REX_EXTERN(__imp__sub_8228AF48);
REX_HOOK_RAW(sub_8228AF48) {
  const bool menu = g_menu, ours = ctx.r3.u32 == 2 && REX_LOAD_U8(kS4 + 1) && Ours();
  g_menu = false;
  if (ours) REX_STORE_U32(kPreset, 1);  // it knows two
  g_force = ours;
  __imp__sub_8228AF48(ctx, base);
  g_force = false;
  if (ours) REX_STORE_U32(kPreset, kSong);
  g_menu = menu;
}

std::u16string Shorter(const std::u16string& text) {
  return text.size() <= kLongestName ? text : text.substr(0, kLongestName - 3) + u"...";
}

void ChooseSong(size_t song) {
  g_song = song;
  g_loading = Ours();
  g_learning = false;
  g_chosen = std::chrono::steady_clock::now();
  if (g_loading) E4SongLoad(g_songs[song].file);
}

/** Starts the chosen song when its sound is there. */
void StartSong(PPCContext& ctx, u8* base) {
  if (g_learning && g_track.Known()) {
    g_learning = false;
    g_track.bpm = g_track.sound->song.bpm;
    g_track.first_beat = g_track.sound->song.first_beat;
    if (g_ours) SetClock(base);
    REXLOG_INFO("song {} is known after {:.2f} s", g_song + 1, std::chrono::duration<double>(std::chrono::steady_clock::now() - g_chosen).count());
  }
  if (g_songs.empty() || !g_loading) return;
  std::shared_ptr<E4Sound> sound = E4SongTake();
  if (!sound || sound->song.file != g_songs[g_song].file) return;
  g_loading = false;
  rex::kernel::SetXMAOverride({}, {});  // the old samples are not used from here on
  REXLOG_INFO("song {} is there after {:.2f} s", g_song + 1, std::chrono::duration<double>(std::chrono::steady_clock::now() - g_chosen).count());
  g_track.title = Shorter(sound->song.title);
  g_track.artist = Shorter(sound->song.artist);
  g_track.kind = g_track.number = u"Ur Muzik";
  if (!g_user) {
    const char16_t digit = static_cast<char16_t>(u'1' + g_song % 9);
    g_track.kind = std::u16string(u"E4 Preset Track ") + digit;
    g_track.number = std::u16string(u"Preset No.") + digit;
  }
  const bool known = sound->known.load(std::memory_order_acquire);
  g_learning = !known;
  g_track.bpm = known ? sound->song.bpm : 120;
  g_track.first_beat = known ? sound->song.first_beat : 0;
  g_track.sound = std::move(sound);
  PlayCue(ctx, base, kCue, true);
}

void LeaveSongs() {
  g_user = false;
  g_song = 0;
  g_loading = g_learning = false;
  E4SongsBusy(true);
}

// The input of S4's menu and preset list. The list goes from one to the other of two, with either direction.
REX_EXTERN(__imp__sub_82268610);
REX_HOOK_RAW(sub_82268610) {
  constexpr u32 kMenu = 1, kList = 3, kCursor = kS4 + 848, kEntries = kS4 + 860, kSynced = kS4 + 868;
  // Of both the stick and the pad: up, down, accept, back. The list also takes the button at +53.
  const auto pressed = [base](u32 at) { return REX_LOAD_U8(kPads + at) || REX_LOAD_U8(kPads + at + 64 + (at < 32 ? 48 : 0)); };
  const bool up = pressed(5), down = pressed(13), accept = pressed(37), back = REX_LOAD_U8(kPads + 45) || REX_LOAD_U8(kPads + 109);
  const auto no_accept = [base] {
    for (const u32 at : {37u, 53u, 101u}) REX_STORE_U8(kPads + at, 0);
  };
  const u32 before = REX_LOAD_U32(kPreset), state = REX_LOAD_U32(kS4 + 4);

  if (state == kMenu && g_marked) {
    static bool looked = false;
    static size_t last = 0;  // the player's song from the last time
    if (Ours() || !looked) {  // back from the list or a game, or here for the first time
      looked = true;
      E4SetText(base, 0x821253F0, u"Not needed here:");
      E4SetText(base, 0x821254F0, u"the tempo of your music is found by itself.");
      if (g_user) last = g_song;
      LeaveSongs();
      E4SongsScan();
      g_songs = E4Songs();
      E4SetText(base, 0x82124EF0, g_songs.empty() ? u"Put MP3, FLAC or WAV files into the music folder, next to eboot.bin." : u"Play the game with your favorite music.");
    }
    const u32 cursor = REX_LOAD_U32(kCursor);
    REX_STORE_U32(kSynced, 1);  // makes "Play Ur Muzik" available, without the game's own sync data
    bool open = false;
    if (cursor == 1 && accept && !up && !down && !back) {
      E4SongsScan();
      g_songs = E4Songs();
      open = !g_songs.empty();
      if (open) {
        g_user = true;
        REX_STORE_U32(kCursor, 0);  // opens the list
      } else {
        no_accept();
      }
    }
    g_menu = true;
    __imp__sub_82268610(ctx, base);
    g_menu = false;
    if (open) {
      REX_STORE_U32(kCursor, 1);
      if (REX_LOAD_U32(kS4 + 4) != kList) {
        g_user = false;
        return;
      }
      g_song = last < g_songs.size() ? last : 0;
      REX_STORE_U32(kPreset, static_cast<u32>(g_song % kRows));
      E4SongsBusy(true);
      ChooseSong(g_song);
      return;
    }
    if (REX_LOAD_U32(kS4 + 4) == kList) {
      const std::vector<E4Song> presets = E4Presets();
      g_songs.assign(kGamePresets, {});
      g_songs.insert(g_songs.end(), presets.begin(), presets.end());
      g_song = 0;
      REX_STORE_U32(kPreset, 0);
      PlayCue(ctx, base, kCue, false);
      return;
    }
    // Its own sync data needs the Xbox's music player.
    REX_STORE_U8(kEntries + 2, 0);
    REX_STORE_U8(kEntries + 3, 0);
    if (const u32 now = REX_LOAD_U32(kCursor); REX_LOAD_U32(kS4 + 4) == kMenu && (now == 2 || now == 3)) REX_STORE_U32(kCursor, up ? 1 : 4);
    if (g_menu_cue >= 0) {
      const u32 cue = static_cast<u32>(g_menu_cue);
      g_menu_cue = -1;
      PlayCue(ctx, base, cue, false);
    }
    return;
  }

  if (state == kList && g_marked && !g_songs.empty()) {
    if (g_loading || g_learning) no_accept();
    g_menu = true;
    __imp__sub_82268610(ctx, base);
    g_menu = false;
    if (REX_LOAD_U32(kS4 + 4) == kList) {
      if (REX_LOAD_U32(kPreset) != before) {
        const size_t count = g_songs.size();
        ChooseSong((g_song + (up ? count - 1 : 1)) % count);
        if (!Ours()) PlayCue(ctx, base, g_song == 0 ? kCue : 5, false);
      }
      REX_STORE_U32(kPreset, static_cast<u32>(g_song % kRows));
      StartSong(ctx, base);
    } else {
      E4SongsBusy(false);
    }
    g_menu_cue = -1;
    return;
  }
  __imp__sub_82268610(ctx, base);
}

// Draws the preset list, which has two rows. Its frame holds the texts and numbers of each. For the third, the second
// is drawn again with other contents, further down. Two registers lead it there: r23 is the row, r21 the next one.
// The whole screen, with the number of the track at the top.
REX_EXTERN(__imp__sub_823208E0);
REX_HOOK_RAW(sub_823208E0) {
  static bool named = false;
  if (g_user != named) E4SetText(base, 0x82229F54, g_user ? u"Select Ur Muzik" : u"Select Preset Muzik");
  named = g_user;
  const u32 preset = REX_LOAD_U32(kPreset);
  if (!g_songs.empty()) REX_STORE_U32(kPreset, static_cast<u32>(g_song));
  __imp__sub_823208E0(ctx, base);
  REX_STORE_U32(kPreset, preset);
}

REX_EXTERN(__imp__sub_822F4538);
REX_HOOK_RAW(sub_822F4538) {
  const u32 preset = REX_LOAD_U32(kPreset);
  g_list = g_marked && !g_songs.empty();
  if (g_list) REX_STORE_U32(kPreset, static_cast<u32>(g_song % kRows));
  g_texts = 0;
  if (g_user) g_songs = E4Songs();
  __imp__sub_822F4538(ctx, base);
  REX_STORE_U32(kPreset, preset);
  g_list = false;
}

/** Puts a track into the list's frame. */
void FillRow(u8* base, u32 frame, u32 row, std::u16string_view title, std::u16string_view artist, double seconds, double first_beat, double bpm) {
  const double bar = bpm > 0 ? kBeatsPerBar * 60 / bpm : 0;
  const u32 bars = bar > 0 ? static_cast<u32>(std::max(0., seconds - first_beat) / bar) : 0;
  const u32 at = row * 4;
  StoreText(base, frame + 688 + row * 256, title);
  StoreText(base, frame + 1456 + row * 256, artist);
  StoreF32(base, frame + 320 + at, static_cast<float>(seconds));
  StoreF32(base, frame + 336 + at, static_cast<float>(first_beat + bars * bar));
  StoreF32(base, frame + 352 + at, static_cast<float>(bpm));
  REX_STORE_U32(frame + 368 + at, 0);
  StoreF32(base, frame + 384 + at, static_cast<float>(first_beat));
  REX_STORE_U32(frame + 400 + at, bars);
}
/** @param shown its place on the screen. @param row whose place it takes in the frame. */
bool FillSong(u8* base, u32 frame, size_t shown, u32 row) {
  const size_t song = g_song / kRows * kRows + shown;
  if (song >= g_songs.size()) return false;
  const E4Song& s = g_songs[song];
  if (s.file.empty()) return true;  // the game's own, which the frame already has
  FillRow(base, frame, row, Shorter(s.title), Shorter(s.bad ? std::u16string(u"This file cannot be played") : s.artist), s.seconds, s.first_beat, s.bpm);
  return true;
}

/** Before every text the game draws. @return whether to leave it out. */
bool E4PresetText(PPCContext& ctx, u8* base) {
  if (!g_list) return false;
  constexpr float kRowHeight = 62;
  constexpr int kHeader = 7, kRowTexts = 15, kNumber = 1, kLast = 14;
  const u32 frame = ctx.r1.u32;
  const int number = g_texts++;
  if (number < kHeader || number >= kHeader + kRowTexts * static_cast<int>(kRows)) return false;
  const int shown = (number - kHeader) / kRowTexts, text = (number - kHeader) % kRowTexts;
  const u32 row = ctx.r23.u32;
  static bool there = true;
  if (text == 0) {
    there = true;
    if (shown == 0) StoreF32(base, frame + 192, kRowHeight);
    if (shown == 0) {
      for (u32 i = 0; i < 2; ++i) FillSong(base, frame, i, i);
    }
    there = g_song / kRows * kRows + static_cast<size_t>(shown) < g_songs.size();
  }
  if (text == kNumber) {
    const size_t song = g_song / kRows * kRows + static_cast<size_t>(shown) + 1;
    std::u16string digits = song < 10 ? u"0" : u"";
    for (const char c : std::to_string(song)) digits += static_cast<char16_t>(c);
    StoreText(base, frame + 432, digits + u".");
  }
  if (text == 2 && shown == 0) {  // the upper of the two times, away from the row above
    const u32 bits = REX_LOAD_U32(frame + 232);
    float y;
    std::memcpy(&y, &bits, 4);
    StoreF32(base, frame + 232, y + 8);
  }
  if (row == 1 && shown == 1) {
    if (text == 3) ctx.r21.u64 = 1;  // the second row once more
    if (text == kLast) {
      const bool left_out = !there;
      FillSong(base, frame, 2, 1);
      StoreF32(base, frame + 192, kRowHeight * 2);
      REX_STORE_U32(kPreset, REX_LOAD_U32(kPreset) == 2 ? 1 : 0);  // it is marked as the second
      return left_out;
    }
  }
  return !there;
}

/** Every frame: the recording that this one replaces is longer, so the end needs a new start. */
void E4PresetFrame(PPCContext& ctx, u8* base) {
  if (!g_ours) return;
  const u64 bits = REX_LOAD_U64(kClock + 8);
  double time;
  std::memcpy(&time, &bits, 8);
  if (time < 1) g_restarted = false;
  if (g_restarted || !REX_LOAD_U8(kClock) || time < g_track.Seconds()) return;
  g_restarted = true;
  const PPCContext before = ctx;
  PlayCue(ctx, base, kCue, true);
  ctx = before;
}

// Draws the waveform of the preset list from the last 2048 samples, where full scale is the panel's height. Music is
// far below that most of the time, so it is drawn larger: to most of the panel at the loudest of the last second.
REX_EXTERN(__imp__sub_822F5560);
REX_HOOK_RAW(sub_822F5560) {
  constexpr u32 kSides[2] = {0x881F8A28, 0x8284DC10}, kSize = 2048 * 4;
  constexpr float kHeight = .95f, kMostGain = 12, kFall = .98f;
  static u8 own[2][kSize];
  static float loudest = 0;
  const auto load = [base](u32 at) {
    const u32 bits = REX_LOAD_U32(at);
    float value;
    std::memcpy(&value, &bits, 4);
    return value;
  };
  float peak = 0;
  for (int side = 0; side < 2; ++side) {
    std::memcpy(own[side], base + kSides[side], kSize);
    for (u32 i = 0; i < kSize; i += 4) peak = std::max(peak, std::abs(load(kSides[side] + i)));
  }
  loudest = std::max(peak, loudest * kFall);
  const float gain = std::clamp(kHeight / std::max(loudest, .001f), 1.f, kMostGain);
  for (const u32 side : kSides) {
    for (u32 i = 0; i < kSize; i += 4) StoreF32(base, side + i, load(side + i) * gain);
  }
  __imp__sub_822F5560(ctx, base);
  for (int side = 0; side < 2; ++side) std::memcpy(base + kSides[side], own[side], kSize);
}
