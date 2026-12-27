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

// e4_preset.cpp
void E4PresetStart(rex::kernel::TitleRuntime& title);
void E4PresetText(PPCContext& ctx, u8* base);
void E4PresetFrame(PPCContext& ctx, u8* base);

// e4_ps5_look.cpp
/** Changes a text in the game's read only data. The room for it is the caller's concern. */
void E4SetText(u8* base, u32 address, std::u16string_view text);
