// What e4_online.cpp and e4_versus.cpp share.
#pragma once
#include <string>
#include <string_view>
#include <rex/ppc/hook.h>

struct E4Account {
  u32 player = 0;  // 0: not registered yet
  std::string server, key, name;
};
/** The player on the leaderboard server. False while online is off. */
bool E4GetAccount(E4Account& account);
void E4OnlineFrame(u8* base);
/** Whether the game started with online on. */
bool E4OnlineRunning();
/** Stops all sending until it is called with false. */
void E4PauseOnline(bool pause);
/** Whether the player still has to say if online features are wanted. Nothing is sent before that. */
bool E4OnlineUnanswered();
/** The player's answer. False stops all sending, as E4PauseOnline does. */
void E4AnswerOnline(bool wanted);
struct E4Rename {
  bool busy = false, done = false;
  std::string message;
};
/** Asks the server for another name, in the background. */
void E4StartRename(const std::string& name);
E4Rename E4RenameState();
/** Puts a setting like "name=" into args.txt, or takes it out when the value is empty. Other lines stay. From any thread. */
bool E4SaveArgument(std::string_view key, const std::string& value);
/** Completes an XOVERLAPPED, from any thread. */
void E4Finish(u8* base, u32 overlapped, u32 error, u32 length);
void E4VersusFrame(PPCContext& ctx, u8* base);
bool E4VersusCancel(u32 overlapped);

// e4_achievements.cpp
namespace rex::kernel {
class TitleRuntime;
}
void E4AchievementsStart(rex::kernel::TitleRuntime& title);
void E4AchievementsStop();
void E4AchievementsDraw(PPCContext& ctx, u8* base);
void E4AchievementsInput(u8* base, u32 state);
// Its screens' drawing, for others like it
enum E4Align { kE4Left = 0, kE4Right = 1, kE4Center = 2 };
constexpr u32 kE4TitleFont = 0x82773C18, kE4TextFont = 0x827739F0;
void E4ClearScreen(PPCContext& ctx, u8* base);
/** x and y in the game's 1280x720, y at the middle of the line. */
void E4DrawText(PPCContext& ctx, u8* base, const std::string& text, u32 font, float scale, float x, float y, u32 color, E4Align align);

// e4_network.cpp
/** Adds Network to Help & Options, before the game starts. */
void E4NetworkMenu(u8* base);
void E4NetworkDraw(PPCContext& ctx, u8* base);
void E4NetworkInput(u8* base, u32 state);

// e4_preset.cpp
void E4PresetStart(rex::kernel::TitleRuntime& title);
bool E4PresetText(PPCContext& ctx, u8* base);
void E4PresetFrame(PPCContext& ctx, u8* base);

// e4_ps5_look.cpp
/** Changes a text in the game's read only data. The room for it is the caller's concern. */
void E4SetText(u8* base, u32 address, std::u16string_view text);
void E4SetWord(u8* base, u32 address, u32 value);
