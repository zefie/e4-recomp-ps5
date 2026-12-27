// What e4_online.cpp and e4_versus.cpp share.
#pragma once
#include <string>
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
