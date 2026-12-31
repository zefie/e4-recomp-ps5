// Network in the title's Help & Options: online on or off (online=0 in args.txt), and the name on the leaderboards.
// Before the first connection the title asks whether online features are wanted at all.
// The entry is a seventh row in the game's own list. The screens behind it are ours, drawn like the achievements.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>

#include <unistd.h>

#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>

#include "e4_online.h"
#include "e4_online_host.h"
#include "generated/default/e4_funcs.h"

REX_EXTERN(sub_8228C570);  // plays a menu sound

namespace {

constexpr u32 kUp = 1, kDown = 2, kLeft = 4, kRight = 8, kOptions = 0x10;
constexpr u32 kCross = 0x1000, kCircle = 0x2000, kSquare = 0x4000, kTriangle = 0x8000;
constexpr u32 kSession = 0x88349860;  // +57: signed in, +58: the own name, 16 wide characters

// The rows of each main menu entry, and their texts: 7 languages of 7 entries of 16 texts of 0x60 bytes.
constexpr u32 kRowCount = 0x820EEBA4 + 4 * 4, kRows = 0x820F0838 + 4 * 0x600, kLanguage = 0x2A00, kOldRows = 6;

constexpr const char* kKeys[] = {"ABCDEFGHIJ", "KLMNOPQRST", "UVWXYZ_.-", "abcdefghij", "klmnopqrst", "uvwxyz", "0123456789"};
constexpr int kKeyRows = static_cast<int>(std::size(kKeys));
constexpr size_t kLongest = 15;

enum class Page { kClosed, kAsk, kMenu, kName };
Page g_page = Page::kClosed;
bool g_added = false;    // the row is in the list
bool g_release = false;  // the game sees no buttons until all are up again
bool g_online = true;    // as saved
bool g_known = false;    // g_online is set
bool g_asked = false;    // a new name was sent, its answer is awaited
u32 g_buttons = 0;
int g_cursor = 0, g_row = 0, g_column = 0;
std::string g_name, g_message;
std::chrono::steady_clock::time_point g_repeat;

int KeysIn(int row) { return static_cast<int>(std::strlen(kKeys[row])); }

void Open() {
  if (!g_known) g_online = E4OnlineRunning();
  g_known = true;
  g_page = Page::kMenu;
  g_cursor = 0;
  g_message.clear();
}

void SwitchOnline() {
  if (!E4SaveArgument("online=", g_online ? "0" : "1")) {  // 1, not nothing, or the next start asks again
    g_message = "The setting could not be saved.";
    REXLOG_ERROR("network: cannot write args.txt");
    return;
  }
  g_online = !g_online;
  E4PauseOnline(!g_online);
  REXLOG_INFO("network: {}", g_online ? "on" : "off");
  g_message.clear();
}

/** The question before the first connection. No answer is chosen at first, so that a button pressed to skip the title is none. */
void AskInput(u32 pressed) {
  if (pressed & kUp) g_cursor = 0;
  if (pressed & kDown) g_cursor = 1;
  if (!(pressed & kCross) || g_cursor < 0) return;
  g_online = g_cursor == 0;
  g_known = true;
  // The answer holds for this start even when it cannot be saved. The next one asks again then.
  if (!E4SaveArgument("online=", g_online ? "1" : "0")) {
    REXLOG_ERROR("network: cannot write args.txt");
    e4::Tell("Your choice about online features could not be saved. You will be asked again next time.");
  }
  E4AnswerOnline(g_online);
  REXLOG_INFO("network: the player chose {}", g_online ? "on" : "off");
  g_page = Page::kClosed;
  g_release = true;
}

/** As the server makes it: no double spaces, and none at the ends. */
std::string Tidy(const std::string& name) {
  std::string out;
  for (const char c : name) {
    if (c != ' ' || (!out.empty() && out.back() != ' ')) out += c;
  }
  if (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

void SendName() {
  g_name = Tidy(g_name);
  E4Account account;
  if (g_name.size() < 2) {
    g_message = "A name has 2 to 15 characters.";
  } else if (std::strchr("_.-", g_name[0])) {
    g_message = "A name starts with a letter or a digit.";
  } else if (E4GetAccount(account) && account.name == g_name) {
    g_message = "That is your name already.";
  } else {
    g_asked = true;
    E4StartRename(g_name);
  }
}

void MenuInput(u32 pressed) {
  if (pressed & (kUp | kDown)) {
    g_cursor ^= 1;
    g_message.clear();
  }
  if (pressed & kCircle) {
    g_page = Page::kClosed;
    g_release = true;
  } else if (g_cursor == 0 && (pressed & (kCross | kLeft | kRight))) {
    SwitchOnline();
  } else if (g_cursor == 1 && (pressed & kCross)) {
    E4Account account;
    if (!E4GetAccount(account)) {
      g_message = !g_online ? "Network features are off." : E4OnlineRunning() ? "Not connected." : "Restart the game first.";
      return;
    }
    g_name = account.name;
    g_message.clear();
    g_row = g_column = 0;
    g_page = Page::kName;
  }
}

void NameInput(u32 pressed) {
  if (g_asked) return;
  if (pressed & kUp) g_row = (g_row + kKeyRows - 1) % kKeyRows;
  if (pressed & kDown) g_row = (g_row + 1) % kKeyRows;
  g_column = std::min(g_column, KeysIn(g_row) - 1);
  if (pressed & kLeft) g_column = (g_column + KeysIn(g_row) - 1) % KeysIn(g_row);
  if (pressed & kRight) g_column = (g_column + 1) % KeysIn(g_row);
  if (pressed & (kCross | kSquare | kTriangle)) g_message.clear();
  if ((pressed & kCross) && g_name.size() < kLongest) g_name += kKeys[g_row][g_column];
  if ((pressed & kTriangle) && g_name.size() < kLongest && !g_name.empty() && g_name.back() != ' ') g_name += ' ';
  if ((pressed & kSquare) && !g_name.empty()) g_name.pop_back();
  if (pressed & kCircle) {
    g_message.clear();
    g_page = Page::kMenu;
  } else if (pressed & kOptions) {
    SendName();
  }
}

/** The game's own copy of the name, which it only makes when a player signs in. */
void SetOwnName(u8* base, const std::string& name) {
  if (!base[kSession + 57]) return;
  for (size_t i = 0; i < 16; ++i) {
    base[kSession + 58 + i * 2] = 0;
    base[kSession + 59 + i * 2] = i < name.size() && i < 15 ? static_cast<u8>(name[i]) : 0;
  }
}

}  // namespace

bool E4SaveArgument(std::string_view key, const std::string& value) {
  static std::mutex mutex;
  std::lock_guard lock(mutex);
  const char* path = std::getenv("E4_ARGS_FILE");
  if (!path || !*path) return false;
  std::string text;
  {
    std::ifstream file(path);
    if (!file && access(path, F_OK) == 0) return false;  // there but unreadable: do not lose it
    for (std::string line; std::getline(file, line);) {
      if (!line.starts_with(key)) text += line + "\n";
    }
    if (file.bad()) return false;
  }
  if (!value.empty()) text += std::string(key) + value + "\n";
  const std::string temporary = std::string(path) + ".tmp";
  std::FILE* file = std::fopen(temporary.c_str(), "wb");
  if (!file) return false;
  bool good = std::fwrite(text.data(), 1, text.size(), file) == text.size();
  good = std::fclose(file) == 0 && good;
  if (good && std::rename(temporary.c_str(), path) == 0) return true;
  std::remove(temporary.c_str());
  return false;
}

void E4NetworkMenu(u8* base) {
  bool good = REX_LOAD_U32(kRowCount) == kOldRows;
  for (u32 l = 0; l < 7; ++l) {
    const u8* const row = base + kRows + l * kLanguage + kOldRows * 0x60;
    good &= (row[0] | row[1]) != 0 && (row[0x60] | row[0x61]) == 0;  // the last one is there, and none behind it
  }
  if (!good) {
    REXLOG_WARN("network: the menu is not as expected, left alone");
    return;
  }
  constexpr std::u16string_view kNames[] = {u"Network", u"Network", u"Réseau", u"Rete", u"Netzwerk", u"Red", u"Rede"};
  for (u32 l = 0; l < 7; ++l) E4SetText(base, kRows + l * kLanguage + (kOldRows + 1) * 0x60, kNames[l]);
  E4SetWord(base, kRowCount, kOldRows + 1);
  g_added = true;
}

// The title's menus: state, screen (104 is Help & Options), and the cursor of each level from +8 on.
REX_EXTERN(__imp__sub_8225DC38);
REX_HOOK_RAW(sub_8225DC38) {
  constexpr u32 kMenu = 0x82850608, kPads = 0x881792F0;
  if (g_page == Page::kClosed && REX_LOAD_U32(kMenu) != 0 && E4OnlineUnanswered()) {
    g_cursor = -1;
    g_page = Page::kAsk;
  }
  if (g_page != Page::kClosed) return;  // or the game would start its demo behind our screen
  if (g_added && REX_LOAD_U32(kMenu) == 3 && REX_LOAD_U32(kMenu + 4) == 104 && REX_LOAD_U32(kMenu + 12) == kOldRows) {
    bool confirmed = false;
    for (const u32 button : {37u, 53u, 101u}) {
      confirmed |= base[kPads + button] != 0;
      base[kPads + button] = 0;
    }
    if (confirmed) {
      const PPCContext before = ctx;
      ctx.r3.u64 = 102;
      ctx.f1.f64 = ctx.f2.f64 = 1;
      sub_8228C570(ctx, base);
      ctx = before;
      Open();
      return;
    }
  }
  __imp__sub_8225DC38(ctx, base);
}

/** The pad as the game is about to read it: buttons at state + 4, the left stick at + 8. */
void E4NetworkInput(u8* base, u32 state) {
  u32 buttons = u32(base[state + 4]) << 8 | base[state + 5];
  const auto stick = [&](u32 at) { return static_cast<i16>(base[state + at] << 8 | base[state + at + 1]); };
  if (stick(8) < -20000) buttons |= kLeft;
  if (stick(8) > 20000) buttons |= kRight;
  if (stick(10) < -20000) buttons |= kDown;
  if (stick(10) > 20000) buttons |= kUp;
  u32 pressed = buttons & ~g_buttons;
  g_buttons = buttons;
  if (g_page != Page::kClosed) {
    using namespace std::chrono_literals;
    const auto now = std::chrono::steady_clock::now();
    if (pressed) {
      g_repeat = now + 400ms;
    } else if (g_page == Page::kName && now >= g_repeat) {
      pressed = buttons & (kUp | kDown | kLeft | kRight | kSquare);
      g_repeat = now + 90ms;
    }
    if (g_page == Page::kAsk) AskInput(pressed);
    else if (g_page == Page::kMenu) MenuInput(pressed);
    else NameInput(pressed);
  } else if (g_release && buttons == 0) {
    g_release = false;
  }
  if (g_page != Page::kClosed || g_release) std::memset(base + state + 4, 0, 12);
}

/** Before the finished picture goes to the display. */
void E4NetworkDraw(PPCContext& ctx, u8* base) {
#if !REX_PLATFORM_PS5
  static int test = std::getenv("E4_NETWORK") ? 300 : 0;  // opens by itself for testing, after so many frames
  if (test && --test == 0) Open();
#endif
  if (g_page == Page::kClosed) return;
  if (g_asked) {
    const E4Rename rename = E4RenameState();
    g_message = rename.message;
    if (!rename.busy) {
      g_asked = false;
      if (rename.done) {
        SetOwnName(base, g_name);
        g_page = Page::kMenu;
      }
    }
  }
  constexpr u32 kYellow = 0xFFFFFF00, kWhite = 0xFFFFFFFF, kGray = 0xFF909090, kOrange = 0xFFFF8000, kCyan = 0xFF00FFFF;
  const PPCContext before = ctx;
  E4ClearScreen(ctx, base);
  if (g_page == Page::kAsk) {
    const auto line = [&](float y, const char* text) { E4DrawText(ctx, base, text, kE4TextFont, .55f, 640, y, kWhite, kE4Center); };
    E4DrawText(ctx, base, "Online Features", kE4TitleFont, .8f, 640, 62, kYellow, kE4Center);
    line(170, "Do you want to use leaderboards and online versus?");
    line(225, "Your profile name, your scores and the versus games you host or join");
    line(260, "are sent to the game's server. The name is public on the leaderboards.");
    line(315, "If you choose No, the game does not connect to it.");
    E4DrawText(ctx, base, "Yes", kE4TitleFont, .7f, 640, 410, g_cursor == 0 ? kYellow : kGray, kE4Center);
    E4DrawText(ctx, base, "No", kE4TitleFont, .7f, 640, 480, g_cursor == 1 ? kYellow : kGray, kE4Center);
    E4DrawText(ctx, base, "You can change this later in Help & Options, Network.", kE4TextFont, .5f, 640, 570, kCyan, kE4Center);
    E4DrawText(ctx, base, "Up / Down: choose     Cross: confirm", kE4TextFont, .5f, 640, 672, kOrange, kE4Center);
    ctx = before;
    return;
  }
  if (g_page == Page::kMenu) {
    E4Account account;
    const bool named = E4GetAccount(account);
    const auto row = [&](int index, float y, const char* label, const std::string& value) {
      const u32 color = g_cursor == index ? kYellow : kGray;
      E4DrawText(ctx, base, label, kE4TitleFont, .6f, 190, y, color, kE4Left);
      E4DrawText(ctx, base, value, kE4TextFont, .6f, 1090, y, color, kE4Right);
    };
    E4DrawText(ctx, base, "Network", kE4TitleFont, .8f, 640, 62, kYellow, kE4Center);
    row(0, 230, "Disable Network Features", g_online ? "Off" : "On");
    row(1, 310, "Change Leaderboard Display Name", named ? account.name : "-");
    E4DrawText(ctx, base, g_cursor == 0 ? "Leaderboards and versus. When disabled, nothing is sent." : "The name that other players see.",
               kE4TextFont, .5f, 640, 420, kWhite, kE4Center);
    if (g_online && !E4OnlineRunning()) {
      E4DrawText(ctx, base, "Restart the game to turn network features on.", kE4TextFont, .5f, 640, 470, kCyan, kE4Center);
    } else if (!g_online && E4OnlineRunning()) {
      E4DrawText(ctx, base, "Nothing is sent from now on. Menus change after a restart.", kE4TextFont, .5f, 640, 470, kCyan, kE4Center);
    }
    E4DrawText(ctx, base, "Cross: change     Circle: back", kE4TextFont, .5f, 640, 672, kOrange, kE4Center);
  } else {
    E4DrawText(ctx, base, "Leaderboard Display Name", kE4TitleFont, .8f, 640, 62, kYellow, kE4Center);
    E4DrawText(ctx, base, g_name.size() < kLongest && !g_asked ? g_name + "_" : g_name, kE4TextFont, .9f, 640, 135, kWhite, kE4Center);
    for (int r = 0; r < kKeyRows; ++r) {
      for (int c = 0; c < KeysIn(r); ++c) {
        const bool here = r == g_row && c == g_column;
        E4DrawText(ctx, base, std::string(1, kKeys[r][c]), kE4TextFont, here ? .9f : .65f, 392 + 55.f * static_cast<float>(c),
                   210 + 54.f * static_cast<float>(r), here ? kYellow : kGray, kE4Center);
      }
    }
    E4DrawText(ctx, base, "Cross: type     Square: delete     Triangle: space     Options: save     Circle: back", kE4TextFont, .5f, 640, 672,
               kOrange, kE4Center);
  }
  E4DrawText(ctx, base, g_message, kE4TextFont, .55f, 640, 610, kCyan, kE4Center);
  ctx = before;
}
