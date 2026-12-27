// The game's achievements: a message when one is earned, and the list behind the main menu's entry. Names and texts
// come from the game's own package, and ReXGlue keeps what is earned in <user>/achievements.
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <rex/kernel/title_runtime.h>
#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>
#include <rex/xam/achievement_manager.h>

#include "e4_online.h"
#include "e4_online_host.h"
#include "generated/default/e4_funcs.h"

REX_EXTERN(sub_823B56E0);  // Font::Begin
REX_EXTERN(sub_8233AA18);
REX_EXTERN(sub_823B5A20);  // Font::DrawText
REX_EXTERN(sub_8233A9B0);
REX_EXTERN(sub_823B6270);  // Font::End
REX_EXTERN(sub_82354868);  // D3DDevice_Clear

namespace {

constexpr u32 kDevice = 0x8820DF84, kTitleFont = 0x82773C18, kTextFont = 0x827739F0;
constexpr u32 kUp = 1, kDown = 2, kCircle = 0x2000;
constexpr size_t kRows = 8;

rex::xam::IAchievementManager* g_manager = nullptr;
std::vector<rex::Achievement> g_list;
bool g_open = false;
bool g_release = false;  // the game sees no buttons until all are up again
u32 g_buttons = 0;
size_t g_first = 0;

float LoadF(const u8* p) {
  const u32 bits = u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | p[3];
  float value;
  std::memcpy(&value, &bits, 4);
  return value;
}
void StoreF(u8* base, u32 address, float value) {
  u32 bits;
  std::memcpy(&bits, &value, 4);
  REX_STORE_U32(address, bits);
}

std::vector<rex::Achievement> List() {
  std::vector<rex::Achievement> list = g_manager ? g_manager->ListAchievements() : std::vector<rex::Achievement>{};
  for (rex::Achievement& a : list) a.unlocked = g_manager->IsUnlocked(a.id);
  return list;
}

std::u16string Wide(const std::string& text) {
  std::u16string out;
  for (size_t i = 0; i < text.size();) {
    const auto c = static_cast<unsigned char>(text[i]);
    const int more = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
    u32 code = more == 0 ? c : c & (0x3Fu >> more);
    for (int k = 1; k <= more && i + static_cast<size_t>(k) < text.size(); ++k) code = code << 6 | (static_cast<unsigned char>(text[i + static_cast<size_t>(k)]) & 0x3Fu);
    i += static_cast<size_t>(more) + 1;
    if (code >= 0x20 && code < 0x10000) out += static_cast<char16_t>(code);
  }
  return out;
}

enum Align { kLeft = 0, kRight = 1, kCenter = 2 };
/** x and y in the game's 1280x720, y at the middle of the line. */
void Draw(PPCContext& ctx, u8* base, const std::string& text, u32 font, float scale, float x, float y, u32 color, Align align) {
  const std::u16string wide = Wide(text).substr(0, 200);
  if (wide.empty()) return;
  const float across = LoadF(base + 0x881E9F70), down = LoadF(base + 0x82797DB8);
  const u32 device = REX_LOAD_U32(kDevice), stack = ctx.r1.u32;
  ctx.r1.u64 = stack - 640;
  REX_STORE_U32(stack - 640, stack);
  const u32 at = stack - 440;
  for (size_t i = 0; i <= wide.size(); ++i) {
    const char16_t c = i < wide.size() ? wide[i] : u'\0';
    base[at + i * 2] = static_cast<u8>(c >> 8);
    base[at + i * 2 + 1] = static_cast<u8>(c);
  }
  ctx.r3.u64 = font;
  sub_823B56E0(ctx, base);
  ctx.r3.u64 = device;
  sub_8233AA18(ctx, base);
  StoreF(base, font + 40, scale * across);
  StoreF(base, font + 44, scale * down);
  ctx.r3.u64 = font;
  ctx.r6.u64 = color;
  ctx.r7.u64 = at;
  ctx.r8.u64 = static_cast<u32>(align) | 4;
  ctx.f1.f64 = across * x;
  ctx.f2.f64 = down * y;
  ctx.f3.f64 = 0;
  sub_823B5A20(ctx, base);
  ctx.r3.u64 = device;
  sub_8233A9B0(ctx, base);
  ctx.r3.u64 = font;
  sub_823B6270(ctx, base);
  ctx.r1.u64 = stack;
}

}  // namespace

void E4AchievementsStart(rex::kernel::TitleRuntime& title) {
  g_manager = &title.GetAchievementManager();
  const auto list = List();
  REXLOG_INFO("achievements: {} of {} earned", std::count_if(list.begin(), list.end(), [](const auto& a) { return a.unlocked; }), list.size());
}
void E4AchievementsStop() { g_manager = nullptr; }

/** Before the finished picture goes to the display. */
void E4AchievementsDraw(PPCContext& ctx, u8* base) {
  // E4_LIST=<n> opens the list by itself for testing, with every nth one shown as earned.
  static int test = std::getenv("E4_LIST") ? std::max(1, std::atoi(std::getenv("E4_LIST"))) : 0;
  if (test) {
    g_list = List();
    for (size_t i = 0; i < g_list.size(); ++i) g_list[i].unlocked = i % static_cast<size_t>(test) == 0;
    g_open = !g_list.empty();
    if (g_open) test = 0;
  }
  if (!g_open) return;
  const PPCContext before = ctx;
  ctx.r3.u64 = REX_LOAD_U32(kDevice);
  ctx.r4.u64 = ctx.r5.u64 = 0;
  ctx.r6.u64 = 63;
  ctx.r7.u64 = 0xFF000000;
  ctx.f1.f64 = 1;
  ctx.r9.u64 = ctx.r10.u64 = 0;
  sub_82354868(ctx, base);
  size_t earned = 0;
  u32 score = 0, whole = 0;
  for (const rex::Achievement& a : g_list) {
    earned += a.unlocked;
    score += a.unlocked ? a.gamerscore : 0;
    whole += a.gamerscore;
  }
  Draw(ctx, base, "Achievements", kTitleFont, .8f, 640, 62, 0xFFFFFF00, kCenter);
  Draw(ctx, base, std::to_string(earned) + " of " + std::to_string(g_list.size()) + " earned, " + std::to_string(score) + " of " +
                      std::to_string(whole) + " points", kTextFont, .5f, 640, 104, 0xFF00FFFF, kCenter);
  for (size_t i = g_first; i < std::min(g_list.size(), g_first + kRows); ++i) {
    const rex::Achievement& a = g_list[i];
    const float y = 152 + static_cast<float>(i - g_first) * 62;
    Draw(ctx, base, a.label, kTitleFont, .55f, 190, y, a.unlocked ? 0xFF00FF60 : 0xFF909090, kLeft);
    Draw(ctx, base, a.unlocked ? "Earned  " + std::to_string(a.gamerscore) : std::to_string(a.gamerscore), kTextFont, .5f, 1090, y,
         a.unlocked ? 0xFF00FF60 : 0xFF909090, kRight);
    Draw(ctx, base, a.GetDescription().empty() ? a.description : a.GetDescription(), kTextFont, .45f, 190, y + 25, a.unlocked ? 0xFFFFFFFF : 0xFF707070, kLeft);
  }
  Draw(ctx, base, g_list.size() > kRows ? "Up and down: more     Circle: back" : "Circle: back", kTextFont, .5f, 640, 672, 0xFFFF8000, kCenter);
  ctx = before;
}

/** The pad as the game is about to read it: buttons at state + 4. */
void E4AchievementsInput(u8* base, u32 state) {
  const u32 buttons = u32(base[state + 4]) << 8 | base[state + 5], pressed = buttons & ~g_buttons;
  g_buttons = buttons;
  if (g_open) {
    if ((pressed & kDown) && g_first + kRows < g_list.size()) ++g_first;
    if ((pressed & kUp) && g_first > 0) --g_first;
    if (pressed & kCircle) {
      g_open = false;
      REXLOG_INFO("achievements: list closed at {}", g_first);
      g_release = true;
    }
  } else if (g_release && buttons == 0) {
    g_release = false;
  }
  if (g_open || g_release) std::memset(base + state + 4, 0, 12);
}

// XamShowAchievementsUI. Answers that no Xbox screen opened, since the game would wait for that one to close.
REX_HOOK_RAW(sub_823C0640) {
  g_list = List();
  g_first = 0;
  g_open = !g_list.empty();
  REXLOG_INFO("achievements: list opened with {}", g_list.size());
  ctx.r3.u64 = 1627;
}

// XUserWriteAchievements: count, {player, achievement}, overlapped
REX_HOOK_RAW(sub_823BC628) {
  const u32 count = ctx.r3.u32, list = ctx.r4.u32, overlapped = ctx.r5.u32;
  for (u32 i = 0; g_manager && list && i < std::min<u32>(count, 64); ++i) {
    const u32 id = REX_LOAD_U32(list + i * 8 + 4);
    if (g_manager->UnlockAchievement(id) != rex::xam::AchievementUnlockResult::kUnlocked) continue;
    for (const rex::Achievement& a : g_manager->ListAchievements()) {
      if (a.id == id) e4::Tell("Achievement earned: " + a.label + "\n" + a.description);
    }
  }
  if (overlapped) E4Finish(base, overlapped, 0, 0);
  ctx.r3.u64 = overlapped ? 997 : 0;
}
