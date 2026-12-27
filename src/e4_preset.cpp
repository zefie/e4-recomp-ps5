// A third track for S4's preset music: "New Genesis Remaster" by zefie, in music/new-genesis-remaster.flac next to the app.
// The game's own list has an empty third row for it. The game plays its first preset's recording, in whose place the
// engine puts this one, and its beat clock gets this track's tempo. Without the file nothing changes.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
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
#include "generated/default/e4_funcs.h"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_OGG
#include "dr_flac.h"
#pragma clang diagnostic pop

namespace {

constexpr std::u16string_view kTitle = u"New Genesis Remaster", kArtist = u"zefie", kKind = u"E4 Preset Track 3";
constexpr double kTempo = 120, kFirstBeat = 0;
constexpr u32 kBeatsPerBar = 4;

constexpr u32 kS4 = 0x828B9808;         // +1 on, +4 what it does, +856 the preset
constexpr u32 kPreset = kS4 + 856;
constexpr u32 kClock = 0x8284BB58;      // the beat clock
constexpr u32 kPads = 0x881792F0;       // +5 and +117 are up
constexpr u32 kRecording = 479, kCue = 15;  // the first preset's
constexpr u32 kRunsPresets = 5;

std::vector<i16> g_pcm;
std::vector<rex::kernel::XMAPacketMark> g_marks;
std::atomic<bool> g_ready{false};
bool g_ours = false;   // our track is the one that plays
bool g_force = false;  // the next cue is for our track
bool g_menu = false;   // the preset list handles its input
i32 g_menu_cue = -1;
// The preset list's third row
int g_list = 0;        // the pass through its second row: 1, or 2 when that draws the third. 0 when not drawn
bool g_last = false;   // the row's last text is next
bool g_restarted = false;

bool g_restart = false;  // the game starts finished music again

double Seconds() { return static_cast<double>(g_pcm.size() / 2) / 44100; }
u32 Bars() { return static_cast<u32>(Seconds() * kTempo / 60 / kBeatsPerBar); }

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
    std::u16string_view ours;
    std::u16string own;
  };
  static Name names[] = {{0x82115200, kTitle, {}}, {0x82115300, kArtist, {}}, {0x82115400, kKind, {}}, {0x82226B5C, u"Preset No.3", {}}};
  for (Name& name : names) {
    if (name.own.empty()) {
      while (const char16_t c = REX_LOAD_U16(name.at + static_cast<u32>(name.own.size()) * 2)) name.own += c;
    }
    E4SetText(base, name.at, ours ? name.ours : std::u16string_view(name.own));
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
  REXLOG_INFO("third preset: {} packets, {} frames", packets, frame);
  return frame > 0;
}

bool InPresetGame(u8* base) { return g_ready && REX_LOAD_U8(kS4 + 1) && REX_LOAD_U32(kS4 + 4) == kRunsPresets && REX_LOAD_U32(kPreset) == 2; }

void PlayCue(PPCContext& ctx, u8* base, u32 cue, bool ours) {
  g_force = ours;
  ctx.r3.u64 = cue;
  sub_8228BBC0(ctx, base);
  g_force = false;
}

}  // namespace

void E4PresetStart(rex::kernel::TitleRuntime& title) {
  const char* const path = std::getenv("E4_PRESET_MUSIC");
  if (!path || g_ready) return;
  auto opened = title.GetFileSystem().Open("game:\\Media\\Sounds\\XenonE3MusicALL.xwb", {.disposition = rex::filesystem::Disposition::kOpen, .access = rex::filesystem::Access::kReadAccess});
  if (!opened || !opened->file) return;
  std::thread([path = std::string(path), file = std::move(opened->file)] {
    drflac* const flac = drflac_open_file(path.c_str(), nullptr);
    if (!flac) return;
    bool good = flac->channels == 2 && flac->sampleRate == 44100 && flac->totalPCMFrameCount < 44100u * 600;
    if (good) {
      g_pcm.resize(static_cast<size_t>(flac->totalPCMFrameCount) * 2);
      good = drflac_read_pcm_frames_s16(flac, flac->totalPCMFrameCount, g_pcm.data()) == flac->totalPCMFrameCount;
    }
    drflac_close(flac);
    good = good && MarkRecording(*file);
    REXLOG_INFO("third preset: {}, {} s", good ? "ready" : "not usable", g_pcm.size() / 88200);
    g_ready = good;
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
  g_ours = g_ready && (g_force || (InPresetGame(base) && (cue == 5 || cue == kCue)) || (g_restart && g_ours && cue == kCue));
  if (g_ours) {
    rex::kernel::SetXMAOverride(g_marks, g_pcm);
    ctx.r3.u64 = kCue;
    REXLOG_INFO("third preset: playing");
  } else {
    rex::kernel::SetXMAOverride({}, {});
  }
  if (g_ours != before) NameTrack(base, g_ours);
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

// Sets the beat clock for a cue.
REX_EXTERN(__imp__sub_8228E688);
REX_HOOK_RAW(sub_8228E688) {
  const u32 cue = ctx.r3.u32;
  __imp__sub_8228E688(ctx, base);
  if (!g_ours || cue != kCue + 1) return;
  constexpr double kBeat = 60 / kTempo;
  StoreF64(base, kClock + 32, kBeat * kBeatsPerBar);
  StoreF64(base, kClock + 40, kBeat);
  StoreF64(base, kClock + 48, kBeat / 960);
  REX_STORE_U32(kClock + 60, Bars());
  REX_STORE_U32(kClock + 64, kBeatsPerBar);
  StoreF64(base, kClock + 72, kTempo);
  StoreF64(base, kClock + 80, kFirstBeat);
}

// Starts the music of a game.
REX_EXTERN(__imp__sub_8228AF48);
REX_HOOK_RAW(sub_8228AF48) {
  const bool menu = g_menu, ours = g_ready && ctx.r3.u32 == 2 && REX_LOAD_U8(kS4 + 1) && REX_LOAD_U32(kPreset) == 2;
  g_menu = false;
  if (ours) REX_STORE_U32(kPreset, 1);  // it knows two
  g_force = ours;
  __imp__sub_8228AF48(ctx, base);
  g_force = false;
  if (ours) REX_STORE_U32(kPreset, 2);
  g_menu = menu;
}

// The preset list's input. It goes from one to the other of two, with either direction.
REX_EXTERN(__imp__sub_82268610);
REX_HOOK_RAW(sub_82268610) {
  if (!g_ready) {
    __imp__sub_82268610(ctx, base);
    return;
  }
  const u32 before = REX_LOAD_U32(kPreset), state = REX_LOAD_U32(kS4 + 4);
  const bool up = REX_LOAD_U8(kPads + 5) || REX_LOAD_U8(kPads + 117);
  g_menu = true;
  g_menu_cue = -1;
  __imp__sub_82268610(ctx, base);
  g_menu = false;
  if (g_menu_cue < 0) return;
  u32 now = REX_LOAD_U32(kPreset);
  if (state == 3 && REX_LOAD_U32(kS4 + 4) == 3) {
    now = (before + (up ? 2 : 1)) % 3;
    REX_STORE_U32(kPreset, now);
  }
  PlayCue(ctx, base, now == 0 ? 15 : now == 1 ? 5 : kCue, now == 2);
}

// Draws the preset list, which has two rows. Its frame holds the texts and numbers of each. For the third, the second
// is drawn again with other contents, further down. Two registers lead it there: r23 is the row, r21 the next one.
REX_EXTERN(__imp__sub_822F4538);
REX_HOOK_RAW(sub_822F4538) {
  const u32 preset = REX_LOAD_U32(kPreset);
  g_list = g_ready ? 1 : 0;
  g_last = false;
  __imp__sub_822F4538(ctx, base);
  if (g_list) REX_STORE_U32(kPreset, preset);
  g_list = 0;
}
/** Before every text the game draws. */
void E4PresetText(PPCContext& ctx, u8* base) {
  if (!g_list) return;
  constexpr float kRowHeight = 62;
  const u32 frame = ctx.r1.u32, text = ctx.r7.u32;
  if (g_list == 1) StoreF32(base, frame + 192, kRowHeight);
  if (ctx.r23.u32 == 0 && text == frame + 688) {  // the upper of the two times, away from the row above
    const u32 bits = REX_LOAD_U32(frame + 232);
    float y;
    std::memcpy(&y, &bits, 4);
    StoreF32(base, frame + 232, y + 8);
  }
  if (ctx.r23.u32 != 1) return;
  if (g_list == 2) {
    // The number, "02."
    for (u32 at = frame + 432; text == frame + 432 && at < frame + 440; at += 2) {
      if (REX_LOAD_U16(at) == u'2' && ctx.r21.u32 == 2 && !g_last) REX_STORE_U16(at, u'3');
    }
    if (text == frame + 432) g_last = true;  // only the first is the number
    return;
  }
  if (text == frame + 688 + 256) ctx.r21.u64 = 1;  // the second row once more
  if (text == REX_LOAD_U32(frame + 104)) {
    g_last = true;
  } else if (g_last && text == frame + 432) {
    g_list = 2;
    g_last = false;
    StoreText(base, frame + 688 + 256, kTitle);
    StoreText(base, frame + 1456 + 256, kArtist);
    StoreF32(base, frame + 192, kRowHeight * 2);
    StoreF32(base, frame + 320 + 4, static_cast<float>(Seconds()));
    StoreF32(base, frame + 336 + 4, static_cast<float>(Bars() * kBeatsPerBar * 60 / kTempo));
    StoreF32(base, frame + 352 + 4, static_cast<float>(kTempo));
    REX_STORE_U32(frame + 400 + 4, Bars());
    REX_STORE_U32(kPreset, REX_LOAD_U32(kPreset) == 2 ? 1 : 0);  // it is marked as the second
  }
}

/** Every frame: the recording that this one replaces is longer, so the end needs a new start. */
void E4PresetFrame(PPCContext& ctx, u8* base) {
  if (!g_ours) return;
  const u64 bits = REX_LOAD_U64(kClock + 8);
  double time;
  std::memcpy(&time, &bits, 8);
  if (time < 1) g_restarted = false;
  if (g_restarted || !REX_LOAD_U8(kClock) || time < Seconds()) return;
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
