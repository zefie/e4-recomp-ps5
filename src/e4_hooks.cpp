// e4 - project hooks: skip the Xbox LIVE Arcade logo, rename on-screen "Xenon" text, time the boot.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include <sys/mman.h>

#include <rex/chrono.h>
#include <rex/logging/log_category.h>
#include <rex/memory/mapped_ptr.h>
#include <rex/platform.h>
#include <rex/ppc/hook.h>
#include <rex/settings_registry.h>

#include "generated/default/e4_funcs.h"

namespace {

// Replaces a big endian UTF-16 string in the loaded image. The new text must fit in the room of the
// old one, and nothing is written unless the old text is really there.
void PatchText(u8* base, u32 address, std::u16string_view from, std::u16string_view to, size_t room) {
  u8* p = base + address;
  for (size_t i = 0; i <= from.size(); ++i) {
    const char16_t c = i < from.size() ? from[i] : u'\0';
    if (p[i * 2] != (c >> 8) || p[i * 2 + 1] != (c & 0xFF)) {
      std::fprintf(stderr, "[e4] text at %08X is not as expected, left alone\n", address);
      return;
    }
  }
  if (to.size() > room) {
    std::fprintf(stderr, "[e4] text for %08X is too long, left alone\n", address);
    return;
  }
  // The loaded image maps its text read only.
  constexpr uintptr_t kPage = 0x4000;  // PS5 page size, a multiple of the 4 KB one on Linux
  const uintptr_t first = reinterpret_cast<uintptr_t>(p) & ~(kPage - 1);
  const uintptr_t last = (reinterpret_cast<uintptr_t>(p + (room + 1) * 2) + kPage - 1) & ~(kPage - 1);
  void* pages = reinterpret_cast<void*>(first);
  if (mprotect(pages, last - first, PROT_READ | PROT_WRITE) != 0) {
    std::fprintf(stderr, "[e4] cannot write text at %08X\n", address);
    return;
  }
  for (size_t i = 0; i <= room; ++i) {
    const char16_t c = i < to.size() ? to[i] : u'\0';
    p[i * 2] = static_cast<u8>(c >> 8);
    p[i * 2 + 1] = static_cast<u8>(c & 0xFF);
  }
  mprotect(pages, last - first, PROT_READ);
}

}  // namespace
#include "e4_online.h"
void E4LookStart(u8* base);    // e4_ps5_look.cpp
namespace {

double Now() {
  using namespace std::chrono;
  return duration<double>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace

#define E4_TIMED(name)                                                  \
  REX_EXTERN(__imp__##name);                                            \
  REX_HOOK_RAW(name) {                                                  \
    const double start = Now();                                         \
    __imp__##name(ctx, base);                                           \
    std::fprintf(stderr, "[e4] " #name " %.2f s\n", Now() - start);     \
  }

// Startup sequence.
REX_EXTERN(__imp__sub_8233D068);
REX_HOOK_RAW(sub_8233D068) {
  PatchText(base, 0x8221BC28, u"Booting system project [XenonE4]...", u"Booting system project [ProsperoE4]", 35);
  PatchText(base, 0x82229BFC, u"Xenon Wav/Mp3/Xma Player", u"Prospero Wav/Mp3 Player", 24);
  PatchText(base, 0x8222AD3C, u"/XenonE3/SG01/3Future-EX", u"/Prospero/SG1/3Future-EX", 24);
  PatchText(base, 0x8222AD70, u"/XenonE3/SG02/Hearts-Chains", u"/Prospero/SG2/Hearts-Chains", 27);
  PatchText(base, 0x8222ADA8, u"/XenonE3/SG03/Cannon-Fortress", u"/Prospero/SG3/Cannon-Fortress", 29);
  E4LookStart(base);
  const double start = Now();
  __imp__sub_8233D068(ctx, base);
  std::fprintf(stderr, "[e4] startup total %.2f s\n", Now() - start);
}

// Xbox LIVE Arcade logo: a 500 frame blocking loop, not shown. The original also creates the system
// notification listener that later code polls (sub_8234FC30), so that part is kept.
REX_EXTERN(sub_823BC308);
REX_HOOK_RAW(sub_82253018) {
  constexpr u32 kListener = 0x8840C550;
  ctx.r3.u64 = 1;
  sub_823BC308(ctx, base);
  const u32 handle = ctx.r3.u32;
  REX_STORE_U32(kListener, handle);
  if (handle != 0 && handle != 0xFFFFFFFFu) {
    std::memset(base + kListener + 12, 0, 36);
  }
}

// Start screens: "zefie" for 2 seconds, then the Q Entertainment logo for 3. Both use the game's own loop that
// shows a logo while the notification listener reports an open system screen (sub_82253218), with that report
// held up for as long as the screen should stay.
REX_EXTERN(__imp__sub_8234FC30);
REX_EXTERN(__imp__sub_82334ED8);
REX_EXTERN(__imp__sub_82343E38);
REX_EXTERN(__imp__sub_82253218);
REX_EXTERN(__imp__sub_82253398);
u32 E4StartScreen(PPCContext& ctx, u8* base, u32 resource);  // e4_ps5_look.cpp
void E4StartScreenDone(PPCContext& ctx, u8* base, u32 texture);
namespace {
constexpr u32 kSystemScreen = 0x8840C558;
constexpr double kZefieSeconds = 2, kLogoSeconds = 3, kFade = .3;
double g_hold_until = 0;                   // a screen is held until then
double g_hold_for = 0;                     // or, when set, until it has been on screen for this long
double g_hold_shown = 0, g_hold_last = 0;  // how long it has been, not counting stalls, and its last frame
int g_hold_frames = 0;
bool g_zefie = false;                      // the held screen is ours: fades, and is drawn at a third of its size
double g_logo_start = 0;                   // while the Q logo runs
double g_logo_fade = 0;                    // how long its fade in took; the fade out takes the same
int g_logo_loads = 0;
u32 g_logo_texture = 0;                    // until its fade out has begun

void Hold(PPCContext& ctx, u8* base, u32 device, u32 texture, double until, double seconds = 0) {
  g_hold_until = until;
  g_hold_shown = 0;
  g_hold_for = seconds;
  g_hold_frames = 0;
  const u32 before = REX_LOAD_U32(kSystemScreen);
  ctx.r3.u64 = device;
  ctx.r4.u64 = texture;
  __imp__sub_82253218(ctx, base);
  g_hold_until = 0;
  REX_STORE_U32(kSystemScreen, before);
}
}  // namespace

#if REX_PLATFORM_PS5
extern "C" std::atomic<bool> rex_ps5_on_screen;  // vulkan_presenter.cpp

/** The display output starts after the game does, and the TV needs a moment to show it. */
static bool Visible(double now) {
  static double first = 0, on = 0;
  if (first == 0) first = now;
  if (on == 0 && rex_ps5_on_screen) {
    on = now;
    REXLOG_INFO("on screen after {:.2f} s", now - first);
  }
  return (on > 0 && now - on > 1.5) || now - first > 8;
}
#else
static bool Visible(double) { return true; }
#endif

REX_HOOK_RAW(sub_8234FC30) {
  __imp__sub_8234FC30(ctx, base);
  if (g_hold_until <= 0) return;
  // Called once before the loop, then in each frame before it is shown. The first frames wait for the GPU.
  const double now = Now();
  if (++g_hold_frames > 3 && (g_hold_for <= 0 || Visible(now))) g_hold_shown += std::min(now - g_hold_last, .1);
  g_hold_last = now;
  const bool stay = g_hold_for > 0 ? g_hold_shown < g_hold_for : now < g_hold_until;
  REX_STORE_U32(kSystemScreen, stay ? 1 : 0);
}

REX_HOOK_RAW(sub_82334ED8) {
  if (g_zefie) {
    ctx.f3.f64 = std::clamp(std::min(g_hold_shown, g_hold_for - g_hold_shown) / kFade, 0., 1.);
  }
  __imp__sub_82334ED8(ctx, base);
}

REX_HOOK_RAW(sub_82343E38) {
  if (!g_zefie) return __imp__sub_82343E38(ctx, base);
  const u32 stack = ctx.r1.u32, third = 0x3EAAAAAB;
  ctx.r1.u64 = stack - 128;
  REX_STORE_U32(stack - 128, stack);
  // The arguments passed on the stack
  for (u32 i = 80; i < 112; i += 4) REX_STORE_U32(stack - 128 + i, REX_LOAD_U32(stack + i));
  REX_STORE_U32(stack - 16, third);
  REX_STORE_U32(stack - 12, third);
  ctx.r9.u64 = stack - 16;
  __imp__sub_82343E38(ctx, base);
  ctx.r1.u64 = stack;
}

// The Q logo calls this after each picture it loads.
REX_HOOK_RAW(sub_82253218) {
  if (g_logo_start > 0) {
    if (g_logo_loads++ == 0) g_logo_fade = Now() - g_logo_start;
    g_logo_texture = 0;
    const u32 texture = ctx.r4.u32;
    __imp__sub_82253218(ctx, base);
    g_logo_texture = texture;
    return;
  }
  __imp__sub_82253218(ctx, base);
}

// D3DDevice_Clear. The first one after the loading begins the Q logo's fade out, so the logo is held here.
REX_EXTERN(__imp__sub_82354868);
REX_HOOK_RAW(sub_82354868) {
  if (g_logo_start > 0 && g_logo_texture) {
    const u32 texture = g_logo_texture;
    g_logo_texture = 0;
    const double until = g_logo_start + kLogoSeconds - g_logo_fade;
    if (Now() < until) {
      const PPCContext before = ctx;
      Hold(ctx, base, before.r3.u32, texture, until);
      ctx = before;
    }
  }
  __imp__sub_82354868(ctx, base);
}

REX_HOOK_RAW(sub_82253398) {
  const u32 device = ctx.r3.u32, resource = ctx.r4.u32, logo_resource = ctx.r5.u32;
  const double start = Now();
  if (const u32 texture = E4StartScreen(ctx, base, resource)) {
    const double shown = Now();
    g_zefie = true;
    Hold(ctx, base, device, texture, shown, kZefieSeconds);
    g_zefie = false;
    REXLOG_INFO("start screen {:.2f} s in {} frames, {:.2f} s to prepare", Now() - shown, g_hold_frames - 1, shown - start);
    E4StartScreenDone(ctx, base, texture);
  }
  ctx.r3.u64 = device;
  ctx.r4.u64 = resource;
  ctx.r5.u64 = logo_resource;
  g_logo_loads = 0;
  g_logo_texture = 0;
  g_logo_start = Now();
  __imp__sub_82253398(ctx, base);
  REXLOG_INFO("Q logo {:.2f} s, {} pictures loaded", Now() - g_logo_start, g_logo_loads);
  g_logo_start = 0;
}

// The game's network engine. Two calls use it without a check, which crashed the online session code when it
// had not started, as with online=0 on the PS5.
#define E4_NETWORK(name)                                                   \
  REX_EXTERN(__imp__##name);                                             \
  REX_HOOK_RAW(name) {                                                   \
    if (ctx.r3.u32 == 0) {                                               \
      static bool told = false;                                          \
      if (!told) REXLOG_WARN("network: " #name " without an engine, skipped"); \
      told = true;                                                       \
      ctx.r3.u64 = 0x80004005;                                           \
      return;                                                            \
    }                                                                    \
    __imp__##name(ctx, base);                                            \
  }
E4_NETWORK(sub_825CC788)
E4_NETWORK(sub_825CC790)

// Boot cache. Startup draws 1,995 explosion sprites (about 120 MB) into textures, which only a real
// GPU does quickly. With E4_BOOT_CACHE=<file>, the first boot saves them, and later boots run the
// same game code without its drawing and fill each texture from the file instead.
namespace {

struct Sprite {
  u32 address;
  u32 size;
};

constexpr char kCacheMagic[8] = {'E', '4', 'B', 'O', 'O', 'T', '0', '1'};
constexpr size_t kSpriteCount = 60 + 135 + 1800;

enum class CacheMode { kOff, kSave, kLoad };
CacheMode g_cache = CacheMode::kOff;
bool g_in_sprites = false;       // inside one of the three sprite functions during startup
bool g_startup = false;
int g_save_in_frames = -1;
std::vector<Sprite> g_sprites;   // what this boot resolved, in order
std::vector<u8> g_cache_data;    // file contents after the header
size_t g_cache_offset = 0;
bool g_cache_bad = false;

const char* CachePath() {
  const char* path = std::getenv("E4_BOOT_CACHE");
  return path && *path ? path : nullptr;
}

// Size and address of a tiled 2D texture from the fetch constant in its D3D header.
Sprite SpriteOf(u8* base, u32 texture) {
  const u32 word0 = REX_LOAD_U32(texture + 28), word1 = REX_LOAD_U32(texture + 32);
  const u32 word2 = REX_LOAD_U32(texture + 36);
  const u32 pitch = ((word0 >> 22) & 0x1FF) * 32;
  const u32 rows = ((((word2 >> 13) & 0x1FFF) + 1) + 31) & ~31u;
  const u32 format = word1 & 63;
  const u32 bytes = format == 2 ? 1 : format == 15 ? 2 : format == 6 ? 4 : 0;
  return {word1 & 0xFFFFF000u, pitch * rows * bytes};
}

void OpenCache() {
  g_cache = CacheMode::kOff;
  const char* path = CachePath();
  if (!path) return;
  g_cache = CacheMode::kSave;
  std::FILE* file = std::fopen(path, "rb");
  if (!file) return;
  char magic[8];
  u32 header[2];
  if (std::fread(magic, 1, 8, file) == 8 && std::memcmp(magic, kCacheMagic, 8) == 0 &&
      std::fread(header, 4, 2, file) == 2 && header[0] == kSpriteCount && header[1] < 0x10000000) {
    g_cache_data.resize(header[1]);
    if (std::fread(g_cache_data.data(), 1, header[1], file) == header[1]) g_cache = CacheMode::kLoad;
  }
  std::fclose(file);
}

void SaveCache(u8* base) {
  const std::string path = CachePath(), temporary = path + ".tmp";
  u32 total = 0;
  for (const Sprite& sprite : g_sprites) total += sprite.size;
  std::FILE* file = std::fopen(temporary.c_str(), "wb");
  if (!file) return;
  const u32 header[2] = {static_cast<u32>(g_sprites.size()), total};
  bool good = std::fwrite(kCacheMagic, 1, 8, file) == 8 && std::fwrite(header, 4, 2, file) == 2;
  std::vector<u8> copy;
  size_t blank = 0;
  for (const Sprite& sprite : g_sprites) {
    // Copied first: a system call must not touch guest pages that the GPU code watches.
    const u8* const pixels = base + sprite.address + rex::memory::detail::PhysicalHostOffset(sprite.address);
    copy.assign(pixels, pixels + sprite.size);
    blank += std::all_of(copy.begin(), copy.end(), [](u8 v) { return v == 0; });
    good = good && std::fwrite(copy.data(), 1, copy.size(), file) == copy.size();
  }
  good = std::fclose(file) == 0 && good;
  std::fprintf(stderr, "[e4] boot cache: %zu sprites, %u MB, %zu blank\n", g_sprites.size(), total >> 20, blank);
  // Mostly blank data means that the GPU results never reached guest memory.
  if (good && g_sprites.size() == kSpriteCount && blank < kSpriteCount / 4) {
    std::rename(temporary.c_str(), path.c_str());
  } else {
    std::fprintf(stderr, "[e4] boot cache not kept\n");
    std::remove(temporary.c_str());
  }
}

void SetReadback(const char* mode) {
  if (!REX_SETTINGS().SetText("gpu.xenos.readback_resolve", mode)) {
    std::fprintf(stderr, "[e4] cannot set readback to %s\n", mode);
  }
}

bool SkipDrawing() { return g_in_sprites && g_cache == CacheMode::kLoad; }

}  // namespace

REX_EXTERN(__imp__sub_822574F0);
REX_HOOK_RAW(sub_822574F0) {
  const double start = Now();
  OpenCache();
  if (g_cache == CacheMode::kSave) SetReadback("full");
  g_startup = true;
  __imp__sub_822574F0(ctx, base);
  g_startup = false;
  if (g_cache == CacheMode::kSave) g_save_in_frames = 10;  // by then the GPU has finished them
  if (g_cache == CacheMode::kLoad && (g_cache_bad || g_cache_offset != g_cache_data.size())) {
    std::fprintf(stderr, "[e4] boot cache does not match, delete it\n");
  }
  g_cache_data = {};
  std::fprintf(stderr, "[e4] explosion sprites %.2f s (%s)\n", Now() - start,
               g_cache == CacheMode::kLoad ? "from cache" : "drawn");
  REXLOG_INFO("explosion sprites {:.2f} s ({})", Now() - start,
              g_cache == CacheMode::kLoad ? "from cache" : "drawn");
}

#define E4_SPRITES(name)                 \
  REX_EXTERN(__imp__##name);             \
  REX_HOOK_RAW(name) {                   \
    g_in_sprites = g_startup;            \
    __imp__##name(ctx, base);            \
    g_in_sprites = false;                \
  }
E4_SPRITES(sub_822E5D60)
E4_SPRITES(sub_822E5F60)
E4_SPRITES(sub_822E6198)

// Drawing helpers. They only touch the D3D device.
#define E4_DRAWING(name)                 \
  REX_EXTERN(__imp__##name);             \
  REX_HOOK_RAW(name) {                   \
    if (SkipDrawing()) return;           \
    __imp__##name(ctx, base);            \
  }
E4_DRAWING(sub_823372E8)
E4_DRAWING(sub_82335DA0)
E4_DRAWING(sub_82341780)
E4_DRAWING(sub_823416A8)
E4_DRAWING(sub_8233AA18)
E4_DRAWING(sub_8233A9B0)
E4_DRAWING(sub_82344260)
E4_DRAWING(sub_82344348)
E4_DRAWING(sub_823443C0)

// D3DDevice_Resolve: r6 is the destination texture.
REX_EXTERN(__imp__sub_823550A8);
REX_HOOK_RAW(sub_823550A8) {
  if (g_in_sprites && g_cache != CacheMode::kOff) {
    const Sprite sprite = SpriteOf(base, ctx.r6.u32);
    if (g_cache == CacheMode::kLoad) {
      if (g_cache_offset + sprite.size <= g_cache_data.size()) {
        std::memcpy(base + sprite.address + rex::memory::detail::PhysicalHostOffset(sprite.address), g_cache_data.data() + g_cache_offset, sprite.size);
      } else {
        g_cache_bad = true;
      }
      g_cache_offset += sprite.size;
      return;
    }
    g_sprites.push_back(sprite);
  }
  __imp__sub_823550A8(ctx, base);
}

// Development aid: frames per second, printed every 2 s when E4_FPS is set.
REX_EXTERN(__imp__sub_8234E2F0);
REX_HOOK_RAW(sub_8234E2F0) {
  static const bool enabled = std::getenv("E4_FPS") != nullptr;
  static double since = Now();
  static int frames = 0;
  E4PresetFrame(ctx, base);
  E4AchievementsDraw(ctx, base);
  E4NetworkDraw(ctx, base);
  __imp__sub_8234E2F0(ctx, base);
  if (!g_startup) {
    E4OnlineFrame(base);
    E4VersusFrame(ctx, base);
  }
#if !REX_PLATFORM_PS5
  // E4_SCREEN=<number> opens one of the game's screens after the title: 30 credits, 29 and 27 help
  static const char* const screen = std::getenv("E4_SCREEN");
  static int waited = 0;
  if (screen && !g_startup && REX_LOAD_U32(0x881792DC) >= 300 && ++waited >= 5) {
    REX_STORE_U32(0x881FAA88, 11);
    REX_STORE_U32(0x82797CFC, std::atoi(screen));
    if (const char* scroll = std::getenv("E4_SCROLL"); scroll && waited == 5) {  // where the credits start
      const float at = static_cast<float>(std::atof(scroll));
      u32 bits;
      std::memcpy(&bits, &at, 4);
      REX_STORE_U32(0x8284BB48, bits);
    }
  }
#endif
  if (g_save_in_frames > 0 && --g_save_in_frames == 0) {
    SetReadback("none");
    SaveCache(base);
  }
  // How many frames show a new background shape and new sound in it. Both are data the lines are drawn from.
  static std::vector<u8> shape, wave;
  static int shapes = 0, waves = 0;
  if (enabled) {
    const auto changed = [&](std::vector<u8>& old, u32 address, u32 size) {
      const u8* now = base + address;
      const bool different = old.size() != size || std::memcmp(old.data(), now, size) != 0;
      if (different) old.assign(now, now + size);
      return different;
    };
    shapes += changed(shape, 0x883F3C50, 20 * 808);
    waves += changed(wave, 0x8284BC10, 8192);
  }
  if (enabled && ++frames && Now() - since >= 2.0) {
    const double seconds = Now() - since;
    static u64 last_ticks = 0;
    const u64 ticks = rex::Clock::QueryGuestTickCount();
    const double guest = last_ticks ? double(ticks - last_ticks) / rex::Clock::GetGuestTickFrequency() : seconds;
    last_ticks = ticks;
    const char* step = std::getenv("E4_CLOCK_STEP");
    char line[260];
    std::snprintf(line, sizeof(line), "%.1f fps, background shape %.1f, sound in it %.1f, guest clock x%.3f, loading counter %u, clock step %s ns, screen %d/%d, network %08X",
                  frames / seconds, shapes / seconds, waves / seconds, guest / seconds, REX_LOAD_U32(0x881792DC), step ? step : "?",
                  int(REX_LOAD_U32(0x881FAA88)), int(REX_LOAD_U32(0x82797CFC)), REX_LOAD_U32(0x88349860 + 52));
    std::fprintf(stderr, "[e4] %s\n", line);
    REXLOG_INFO("{}", static_cast<const char*>(line));
    frames = shapes = waves = 0;
    since = Now();
  }
}
