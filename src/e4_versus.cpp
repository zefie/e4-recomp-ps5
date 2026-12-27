// Multiplayer. The game hosts, searches and joins as it did on Xbox LIVE. Its session calls go to the server in
// ../server, and its one UDP socket goes through the relay there. A player's address is 10.x.y.z, from the
// player number, and the game only ever sees such addresses.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <rex/logging/log_category.h>
#include <rex/platform.h>
#include <rex/ppc/hook.h>

#include "e4_online.h"
#include "e4_online_host.h"
#include "e4_relay.h"
#include "generated/default/e4_funcs.h"

namespace {

using namespace std::chrono_literals;

constexpr u32 kPending = 997, kFailedToStart = 1627, kTooSmall = 122;
constexpr u32 kErrorTimeout = 0x80072EE2, kErrorNotFound = 0x80155205, kErrorFull = 0x80155201;
constexpr u32 kState = 0x88349860;  // the game's session state: its machine id comes first
constexpr u64 kXuid = 0x0009000000000000ull, kMachine = 0xFA00000000000000ull;
constexpr u32 kSocket = 0x5E400001;
constexpr u32 kGameType = 0x800A, kGameMode = 0x800B;
constexpr u32 kHost = 1, kSessionFlagsLocal = 1798;

template <typename T>
T Load(const u8* p) {
  T value = 0;
  for (size_t i = 0; i < sizeof(T); ++i) value = static_cast<T>((static_cast<u64>(value) << 8) | p[i]);
  return value;
}
template <typename T>
void Store(u8* p, T value) {
  for (size_t i = sizeof(T); i-- > 0; value = static_cast<T>(static_cast<u64>(value) >> 8)) p[i] = static_cast<u8>(value);
}

std::vector<std::string> Split(const std::string& text, char separator) {
  std::vector<std::string> parts(1);
  for (char c : text) {
    if (c == separator) parts.emplace_back();
    else parts.back() += c;
  }
  return parts;
}

std::string Hex(const u8* data, size_t size) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string text;
  for (size_t i = 0; i < size; ++i) {
    text += kDigits[data[i] >> 4];
    text += kDigits[data[i] & 15];
  }
  return text;
}

bool FromHex(const std::string& text, u8* out, size_t size) {
  if (text.size() != size * 2 || text.find_first_not_of("0123456789abcdef") != std::string::npos) return false;
  for (size_t i = 0; i < size; ++i) out[i] = static_cast<u8>(std::stoi(text.substr(i * 2, 2), nullptr, 16));
  return true;
}

u32 AddressOf(u32 player) { return 0x0A000000u | (player & 0xFFFFFF); }

// XNADDR, 36 bytes: address, online address, port, MAC, online part
void FillAddress(u8* p, u32 player) {
  std::memset(p, 0, 36);
  Store<u32>(p, AddressOf(player));
  Store<u32>(p + 4, AddressOf(player));
  Store<u16>(p + 8, 1000);
  p[10] = 0x02;
  p[11] = 0xE4;
  Store<u32>(p + 12, player);
  Store<u32>(p + 16, player);
}
u32 PlayerIn(const u8* address) {
  const u32 online = Load<u32>(address + 4);
  return (online >> 24) == 10 ? online & 0xFFFFFF : 0;
}

e4::Relay& TheRelay() {
  static e4::Relay* relay = new e4::Relay;  // never destroyed: its thread runs until the process ends
  return *relay;
}

u32 OwnPlayer() {
  E4Account account;
  return E4GetAccount(account) ? account.player : 0;
}

class Versus {
 public:
  struct Job {
    enum Kind { kOpenGame, kJoinGame, kFind, kLeave } kind;
    u32 overlapped = 0;
    std::string game, secret, settings;
    bool hidden = false;  // a private game: only for who knows its number
    u32 mode = ~0u, type = ~0u;
    u32 results = 0, results_size = 0, most = 0;
  };

  void Frame(PPCContext& ctx, u8* base) {
    base_ = base;
    CompleteReceive(ctx, base);
    // The state of the session, whenever it changes, and the traffic
    static u32 state = 0, traffic = 0, frames = 0;
    const u32 now = Load<u32>(base + kState + 1656), packets = TheRelay().sent + TheRelay().received;
    if (now != state || (++frames >= 600 && packets != traffic)) {
      REXLOG_INFO("versus: state {}, host {}, players {}, packets {} out {} in", now, Load<u32>(base + kState + 1632), base[kState + 1680],
                  TheRelay().sent.load(), TheRelay().received.load());
      state = now;
      traffic = packets;
      frames = 0;
    }
  }

  void Add(Job job) {
    std::lock_guard lock(mutex_);
    if (!started_) {
      started_ = true;
      std::thread([this] { Loop(); }).detach();
    }
    if (job.overlapped) {
      cancelled_.erase(job.overlapped);
      waiting_.insert(job.overlapped);
    }
    jobs_.push_back(std::move(job));
    wake_.notify_all();
  }

  bool Cancel(u32 overlapped) {
    std::lock_guard lock(mutex_);
    if (!waiting_.contains(overlapped)) return false;
    waiting_.erase(overlapped);
    cancelled_.insert(overlapped);
    E4Finish(base_, overlapped, 0x800703E3, 0);
    return true;
  }

  // What describes the player's next game
  void Set(u32 id, std::string value) {
    std::lock_guard lock(mutex_);
    settings_[id] = std::move(value);
  }
  std::string Settings() {
    std::lock_guard lock(mutex_);
    std::string text;
    for (const auto& [id, value] : settings_) text += (text.empty() ? "" : ",") + std::to_string(id) + ":" + value;
    return text;
  }

  void SetHandle(u32 handle) { handle_ = handle; }
  bool IsOnline(u32 handle) const { return handle != 0 && handle_ == handle; }

  void Peers(u8* base, u32 count, u32 xuids, bool here) {
    std::lock_guard lock(mutex_);
    for (u32 i = 0; i < count && i < 8 && xuids; ++i) {
      const u64 xuid = Load<u64>(base + xuids + i * 8);
      if ((xuid >> 48) != (kXuid >> 48)) continue;
      if (here) peers_.insert(static_cast<u32>(xuid));
      else peers_.erase(static_cast<u32>(xuid));
    }
  }
  std::set<u32> Members() {
    std::lock_guard lock(mutex_);
    std::set<u32> members = peers_;
    members.insert(OwnPlayer());
    return members;
  }
  void ForgetPeers() {
    std::lock_guard lock(mutex_);
    peers_.clear();
  }

  // ---- the socket
  /** Takes a waiting packet at once, or notes the request for later. True when it is done. */
  bool Receive(u8* base, u32 buffer, u32 size, u32 from, u32 from_size, u32 overlapped, u32& received) {
    std::lock_guard lock(socket_mutex_);
    e4::Packet packet;
    if (TheRelay().Receive(packet)) {
      Deliver(base, packet, buffer, size, from, from_size, overlapped, received);
      return true;
    }
    receive_ = {buffer, size, from, from_size, overlapped};
    Store<u32>(base + overlapped + 4, 0);
    Store<u32>(base + overlapped, 996);
    return false;
  }

  /** Ends the noted request without a packet. Returns the event to signal. */
  u32 StopReceive(u8* base) {
    std::lock_guard lock(socket_mutex_);
    if (!receive_.overlapped) return 0;
    const u32 event = Load<u32>(base + receive_.overlapped + 12);
    Store<u32>(base + receive_.overlapped, 10103);  // cancelled
    receive_ = {};
    return event;
  }

 private:
  struct Request {
    u32 buffer = 0, size = 0, from = 0, from_size = 0, overlapped = 0;
  };

  void Deliver(u8* base, const e4::Packet& packet, u32 buffer, u32 size, u32 from, u32 from_size, u32 overlapped, u32& received) {
    received = std::min<u32>(size, static_cast<u32>(packet.data.size()));
    std::memcpy(base + buffer, packet.data.data(), received);
    if (from) {
      std::memset(base + from, 0, 16);
      Store<u16>(base + from, 2);
      Store<u16>(base + from + 2, 1000);
      Store<u32>(base + from + 4, AddressOf(packet.from));
    }
    if (from_size) Store<u32>(base + from_size, 16);
    Store<u32>(base + overlapped + 4, received);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    Store<u32>(base + overlapped, 0);
  }

  void CompleteReceive(PPCContext& ctx, u8* base) {
    u32 event = 0;
    {
      std::lock_guard lock(socket_mutex_);
      if (!receive_.overlapped) return;
      e4::Packet packet;
      if (!TheRelay().Receive(packet)) return;
      const Request request = receive_;
      receive_ = {};
      event = Load<u32>(base + request.overlapped + 12);
      u32 received;
      Deliver(base, packet, request.buffer, request.size, request.from, request.from_size, request.overlapped, received);
    }
    Signal(ctx, base, event);
  }

 public:
  static void Signal(PPCContext& ctx, u8* base, u32 event);

 private:
  void Loop() {
    auto refreshed = std::chrono::steady_clock::now();
    for (;;) {
      Job job;
      bool have = false;
      {
        std::unique_lock lock(mutex_);
        wake_.wait_for(lock, 5s, [&] { return !jobs_.empty(); });
        if (!jobs_.empty()) {
          job = std::move(jobs_.front());
          jobs_.pop_front();
          have = !(job.overlapped && cancelled_.contains(job.overlapped));
        }
      }
      if (have) Run(job);
      const auto now = std::chrono::steady_clock::now();
      if (!hosting_.empty() && now - refreshed > 25s) {
        refreshed = now;
        const std::string text = Settings();
        const e4::Response response = Ask("do=update&game=" + hosting_ + "&open=1&settings=" + e4::UrlEncode(text));
        if (response.status != 200) REXLOG_WARN("versus: update: {} {}", response.status, Split(response.text, '\n')[0]);
        if (response.status == 404) hosting_.clear();
      }
    }
  }

  e4::Response Ask(const std::string& form) {
    E4Account account;
    if (!E4GetAccount(account) || account.key.empty()) return {0, "not registered"};
    return e4::Http(account.server, account.key, form);
  }

  void Finish(const Job& job, u32 error, u32 length = 0) {
    std::lock_guard lock(mutex_);
    if (job.overlapped && waiting_.erase(job.overlapped)) E4Finish(base_, job.overlapped, error, length);
  }

  bool OpenRelay() {
    const e4::Response response = Ask("do=relay");
    const auto lines = Split(response.text, '\n');
    const auto fields = Split(lines.size() > 1 ? lines[1] : "", '\t');
    std::string error;
    if (response.status != 200 || fields.size() != 4) {
      error = std::to_string(response.status) + " " + lines[0];
    } else {
      error = TheRelay().Open(static_cast<u32>(std::strtoul(fields[0].c_str(), nullptr, 10)), fields[1], fields[2],
                              static_cast<u16>(std::strtoul(fields[3].c_str(), nullptr, 10)));
      if (error.empty() && !TheRelay().Check(3s)) error = "no answer from " + fields[2] + " UDP " + fields[3];
    }
    if (error.empty()) {
      REXLOG_INFO("versus: relay answers in {} ms", TheRelay().DelayMs());
      return true;
    }
    REXLOG_WARN("versus: relay: {}", error);
    e4::Tell("The multiplayer relay is not answering. " + error);
    return false;
  }

  void Run(const Job& job) {
    switch (job.kind) {
      case Job::kOpenGame: {
        if (!OpenRelay()) return Finish(job, kErrorTimeout);
        const e4::Response response =
            Ask("do=host&game=" + job.game + "&secret=" + job.secret + "&slots=2&private=" + (job.hidden ? "1" : "0") +
                "&settings=" + e4::UrlEncode(job.settings));
        REXLOG_INFO("versus: hosting {}: {} {}", job.game, response.status, Split(response.text, '\n')[0]);
        if (response.status != 200) return Finish(job, kErrorTimeout);
        hosting_ = job.game;
        TheRelay().KeepAlive(true);
        return Finish(job, 0);
      }
      case Job::kJoinGame: {
        if (!OpenRelay()) return Finish(job, kErrorTimeout);
        hosting_.clear();
        const e4::Response response = Ask("do=join&game=" + job.game);
        REXLOG_INFO("versus: joining {}: {} {}", job.game, response.status, Split(response.text, '\n')[0]);
        if (response.status != 200) return Finish(job, response.status == 409 ? kErrorFull : kErrorNotFound);
        TheRelay().KeepAlive(true);
        return Finish(job, 0);
      }
      case Job::kLeave: {
        const e4::Response response = Ask("do=leave");
        REXLOG_INFO("versus: left: {} {}", response.status, Split(response.text, '\n')[0]);
        hosting_.clear();
        TheRelay().KeepAlive(false);
        return;
      }
      case Job::kFind:
        return Find(job);
    }
  }

  // XSESSION_SEARCHRESULT_HEADER, results of 92 bytes, then their contexts, properties and texts
  void Find(const Job& job) {
    const e4::Response response = Ask("do=find&count=50");
    const auto lines = Split(response.text, '\n');
    if (response.status != 200 || lines[0] != "ok") {
      REXLOG_WARN("versus: search: {} {}", response.status, lines[0]);
      return Finish(job, kErrorTimeout);
    }
    std::lock_guard lock(mutex_);
    if (!waiting_.erase(job.overlapped)) return;  // cancelled, and its memory may be gone
    u8* const out = base_ + job.results;
    std::memset(out, 0, job.results_size);
    u32 found = 0, at = 8 + job.most * 92;
    for (size_t i = 1; i < lines.size() && found < job.most; ++i) {
      const auto fields = Split(lines[i], '\t');  // game, host, name, secret, slots, taken, settings, about
      if (fields.size() != 8) continue;
      const u32 host = static_cast<u32>(std::strtoul(fields[1].c_str(), nullptr, 10));
      if (host == OwnPlayer()) continue;
      std::vector<std::pair<u32, u32>> contexts;
      std::vector<std::pair<u32, std::string>> properties;
      bool fits = true;
      for (const std::string& setting : Split(fields[6], ',')) {
        const auto parts = Split(setting, ':');
        if (parts.size() != 3) continue;
        const u32 id = static_cast<u32>(std::strtoul(parts[0].c_str(), nullptr, 10));
        if (id >> 28) {
          properties.emplace_back(id, parts[2]);
          continue;
        }
        const u32 value = static_cast<u32>(std::strtoll(parts[2].c_str(), nullptr, 10));
        contexts.emplace_back(id, value);
        fits &= !(id == kGameType && job.type != ~0u && value != job.type) && !(id == kGameMode && job.mode != ~0u && value != job.mode);
      }
      if (!fits) continue;
      const u32 needed = static_cast<u32>(contexts.size() * 8 + (properties.size() + 3) * 24 + 32);
      if (at + needed > job.results_size) break;
      u8* const row = out + 8 + found * 92;
      if (!FromHex(fields[0], row, 8) || !FromHex(fields[3], row + 44, 16)) continue;
      FillAddress(row + 8, host);
      const u32 slots = static_cast<u32>(std::strtoul(fields[4].c_str(), nullptr, 10));
      const u32 taken = static_cast<u32>(std::strtoul(fields[5].c_str(), nullptr, 10));
      Store<u32>(row + 60, slots > taken ? slots - taken : 0);
      Store<u32>(row + 68, taken);
      Store<u32>(row + 76, static_cast<u32>(properties.size() + 3));
      Store<u32>(row + 80, static_cast<u32>(contexts.size()));
      Store<u32>(row + 84, job.results + at);
      const auto property = [&](u32 id) {
        u8* p = out + at;
        at += 24;
        Store<u32>(p, id);
        p[8] = static_cast<u8>(id >> 28);
        return p + 16;
      };
      for (const auto& [id, text] : properties) {
        u8* const value = property(id);
        switch (id >> 28) {
          case 1: Store<u32>(value, static_cast<u32>(std::strtoll(text.c_str(), nullptr, 10))); break;
          case 2: Store<u64>(value, static_cast<u64>(std::strtoll(text.c_str(), nullptr, 10))); break;
          case 3: Store<u64>(value, std::strtoull(text.c_str(), nullptr, 16)); break;
          default: break;
        }
      }
      // What Xbox LIVE added by itself: the host's ids and name
      Store<u64>(property(0x20008107), kXuid | host);
      Store<u64>(property(0x20008108), kXuid | host);
      u8* const name = property(0x40008109);
      Store<u32>(name, 32);
      Store<u32>(name + 4, job.results + at);
      for (size_t c = 0; c < std::min<size_t>(15, fields[2].size()); ++c) out[at + c * 2 + 1] = static_cast<u8>(fields[2][c]);
      at += 32;
      Store<u32>(row + 88, job.results + at);
      for (const auto& [id, value] : contexts) {
        Store<u32>(out + at, id);
        Store<u32>(out + at + 4, value);
        at += 8;
      }
      ++found;
    }
    Store<u32>(out, found);
    Store<u32>(out + 4, job.results + 8);
    REXLOG_INFO("versus: search (mode {}, type {}): {} of {} games", static_cast<i32>(job.mode), static_cast<i32>(job.type), found,
                lines.size() - 2);
    E4Finish(base_, job.overlapped, 0, 0);
  }

  std::mutex mutex_, socket_mutex_;
  std::condition_variable wake_;
  bool started_ = false;
  u8* base_ = nullptr;
  std::deque<Job> jobs_;
  std::set<u32> waiting_, cancelled_;
  std::map<u32, std::string> settings_;
  std::set<u32> peers_;
  std::atomic<u32> handle_{0};
  std::string hosting_;  // used by Loop's thread only
  Request receive_;
};

Versus& TheVersus() {
  static Versus* versus = new Versus;  // never destroyed: its thread runs until the process ends
  return *versus;
}

std::atomic<u32> g_socket_error{0};

/** Arguments behind the eighth are on the caller's stack. */
u32 StackArgument(PPCContext& ctx, u8* base, u32 index) { return Load<u32>(base + ctx.r1.u32 + 84 + (index - 9) * 8); }

}  // namespace

REX_EXTERN(__imp__NtSetEvent);
void Versus::Signal(PPCContext& ctx, u8* base, u32 event) {
  if (!event) return;
  const PPCContext before = ctx;
  ctx.r3.u64 = event;
  ctx.r4.u64 = 0;
  __imp__NtSetEvent(ctx, base);
  ctx = before;
}

void E4VersusFrame(PPCContext& ctx, u8* base) { TheVersus().Frame(ctx, base); }
bool E4VersusCancel(u32 overlapped) { return TheVersus().Cancel(overlapped); }

// ---- who the player is
// The start of the session state. The account is needed from here on.
REX_EXTERN(__imp__sub_82344D68);
REX_HOOK_RAW(sub_82344D68) {
  E4OnlineFrame(base);
  __imp__sub_82344D68(ctx, base);
  REXLOG_INFO("versus: session state {:08X}, network engine {:08X}", ctx.r3.u32, Load<u32>(base + kState + 52));
}

// XUserGetXUID
REX_EXTERN(__imp__sub_823BC998);
REX_HOOK_RAW(sub_823BC998) {
  const u32 user = ctx.r3.u32, xuid = ctx.r4.u32;
  __imp__sub_823BC998(ctx, base);
  if (const u32 player = OwnPlayer(); user == 0 && xuid && ctx.r3.u32 == 0 && player) Store<u64>(base + xuid, kXuid | player);
}

// XNetGetTitleXnAddr: online, from DHCP
REX_EXTERN(__imp__sub_825A2288);
REX_HOOK_RAW(sub_825A2288) {
  E4Account account;
  if (!E4GetAccount(account)) return __imp__sub_825A2288(ctx, base);
  FillAddress(base + ctx.r3.u32, account.player);
  ctx.r3.u64 = 0xEA;
}

// XNetXnAddrToMachineId
REX_HOOK_RAW(sub_825A21C0) {
  const u32 player = PlayerIn(base + ctx.r3.u32);
  if (ctx.r4.u32) Store<u64>(base + ctx.r4.u32, player ? kMachine | player : 0);
  ctx.r3.u64 = player ? 0 : 1;
}

// XNetXnAddrToInAddr: address, game, in_addr
REX_HOOK_RAW(sub_825A2190) {
  const u32 player = PlayerIn(base + ctx.r3.u32);
  if (player) Store<u32>(base + ctx.r5.u32, AddressOf(player));
  ctx.r3.u64 = player ? 0 : 10022;
}

// XNetInAddrToXnAddr: in_addr by value, address, game
REX_HOOK_RAW(sub_825A21A8) {
  const u32 address = ctx.r3.u32;
  if ((address >> 24) != 10) {
    ctx.r3.u64 = 10022;
    return;
  }
  if (ctx.r4.u32) FillAddress(base + ctx.r4.u32, address & 0xFFFFFF);
  ctx.r3.u64 = 0;
}

REX_HOOK_RAW(sub_825A21D0) { ctx.r3.u64 = 0; }  // XNetConnect
REX_HOOK_RAW(sub_825A21E0) { ctx.r3.u64 = 2; }  // XNetGetConnectStatus: connected
REX_HOOK_RAW(sub_825A21F0) { ctx.r3.u64 = 0; }  // XNetQosListen

// XNetQosLookup. All games answer with the delay to the relay and back, once for each end.
REX_EXTERN(sub_825A26B8);  // malloc
REX_EXTERN(sub_825B4E48);  // free
REX_HOOK_RAW(sub_825A2210) {
  const u32 count = std::min<u32>(ctx.r3.u32, 64);
  const u32 event = StackArgument(ctx, base, 11), result = StackArgument(ctx, base, 12);
  const u32 size = 8 + std::max<u32>(1, count) * 24;
  ctx.r3.u64 = size;
  sub_825A26B8(ctx, base);
  const u32 qos = ctx.r3.u32;
  if (result) Store<u32>(base + result, qos);
  if (!qos) {
    ctx.r3.u64 = 10055;
    return;
  }
  std::memset(base + qos, 0, size);
  Store<u32>(base + qos, count);
  const u16 delay = static_cast<u16>(TheRelay().DelayMs() * 2);
  for (u32 i = 0; i < count; ++i) {
    u8* const info = base + qos + 8 + i * 24;
    info[0] = 3;  // complete, and the target answered
    Store<u16>(info + 2, 8);
    Store<u16>(info + 4, 8);
    Store<u16>(info + 12, delay);
    Store<u16>(info + 14, delay);
    Store<u32>(info + 16, 1'000'000);
    Store<u32>(info + 20, 1'000'000);
  }
  Versus::Signal(ctx, base, event);
  ctx.r3.u64 = 0;
}
REX_HOOK_RAW(sub_825A2278) {  // XNetQosRelease
  if (ctx.r3.u32) sub_825B4E48(ctx, base);
  ctx.r3.u64 = 0;
}

// The network engine's settings. It gives up on connecting after 10 tries, 100 ms apart. Signing in to the relay
// and the way through it can take longer, so it gets 60.
REX_EXTERN(__imp__sub_825CCFA0);
REX_HOOK_RAW(sub_825CCFA0) {
  const u32 engine = ctx.r3.u32;
  __imp__sub_825CCFA0(ctx, base);
  if (Load<u32>(base + engine + 244) == 10) Store<u32>(base + engine + 244, 60);
  else REXLOG_WARN("versus: network settings are not as expected");
}

// ---- the socket
REX_HOOK_RAW(sub_825CB450) { ctx.r3.u64 = kSocket; }
REX_HOOK_RAW(sub_825CB490) { ctx.r3.u64 = 0; }  // bind
REX_HOOK_RAW(sub_825CB478) { ctx.r3.u64 = 0; }  // ioctlsocket
REX_HOOK_RAW(sub_825CB568) { ctx.r3.u64 = g_socket_error.load(); }  // WSAGetLastError
REX_HOOK_RAW(sub_825CB468) {  // closesocket
  Versus::Signal(ctx, base, TheVersus().StopReceive(base));
  ctx.r3.u64 = 0;
}

// WSASendTo: socket, buffers, count, sent, flags, to, to size, overlapped
REX_HOOK_RAW(sub_825CB518) {
  const u32 buffers = ctx.r4.u32, count = ctx.r5.u32, sent = ctx.r6.u32, to = ctx.r8.u32, overlapped = ctx.r10.u32;
  std::vector<u8> data;
  for (u32 i = 0; i < count && i < 16; ++i) {
    const u32 size = Load<u32>(base + buffers + i * 8), at = Load<u32>(base + buffers + i * 8 + 4);
    if (size > 2048) continue;
    data.insert(data.end(), base + at, base + at + size);
  }
  const u32 address = to ? Load<u32>(base + to + 4) : 0;
  if ((address >> 24) == 10 && (address & 0xFFFFFF)) TheRelay().Send(address & 0xFFFFFF, data.data(), data.size());
  if (sent) Store<u32>(base + sent, static_cast<u32>(data.size()));
  if (overlapped) {
    Store<u32>(base + overlapped + 4, static_cast<u32>(data.size()));
    Store<u32>(base + overlapped, 0);
  }
  ctx.r3.u64 = 0;
}

// WSARecvFrom: socket, buffers, count, received, flags, from, from size, overlapped
REX_HOOK_RAW(sub_825CB4C8) {
  const u32 buffers = ctx.r4.u32, received = ctx.r6.u32, flags = ctx.r7.u32;
  u32 size = 0;
  if (TheVersus().Receive(base, Load<u32>(base + buffers + 4), Load<u32>(base + buffers), ctx.r8.u32, ctx.r9.u32, ctx.r10.u32, size)) {
    if (received) Store<u32>(base + received, size);
    if (flags) Store<u32>(base + flags, 0);
    ctx.r3.u64 = 0;
    return;
  }
  g_socket_error = kPending;
  ctx.r3.s64 = -1;
}

// WSAGetOverlappedResult: socket, overlapped, size, wait, flags
REX_HOOK_RAW(sub_825CB4A8) {
  const u32 overlapped = ctx.r4.u32, status = Load<u32>(base + overlapped);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  if (ctx.r5.u32) Store<u32>(base + ctx.r5.u32, Load<u32>(base + overlapped + 4));
  if (ctx.r7.u32) Store<u32>(base + ctx.r7.u32, 0);
  if (status) g_socket_error = status;
  ctx.r3.u64 = status ? 0 : 1;
}

// ---- sessions
// XUserSetContextEx: user, id, value
REX_EXTERN(__imp__sub_823BC6A8);
REX_HOOK_RAW(sub_823BC6A8) {
  if (ctx.r3.u32 == 0) TheVersus().Set(ctx.r4.u32, "i:" + std::to_string(ctx.r5.u32));
  __imp__sub_823BC6A8(ctx, base);
}
// XUserSetPropertyEx: user, id, size, value
REX_EXTERN(__imp__sub_823BC740);
REX_HOOK_RAW(sub_823BC740) {
  const u32 id = ctx.r4.u32, value = ctx.r6.u32;
  if (ctx.r3.u32 == 0 && value) {
    char hex[24];
    std::snprintf(hex, sizeof(hex), "d:%016llx", static_cast<unsigned long long>(Load<u64>(base + value)));
    if (id >> 28 == 1) TheVersus().Set(id, "i:" + std::to_string(Load<i32>(base + value)));
    if (id >> 28 == 2) TheVersus().Set(id, "i:" + std::to_string(Load<i64>(base + value)));
    if (id >> 28 == 3) TheVersus().Set(id, hex);
  }
  __imp__sub_823BC740(ctx, base);
}

// XSessionCreate: flags, user, public slots, private slots, nonce, session info, overlapped, handle
REX_EXTERN(__imp__sub_825CA000);
REX_EXTERN(sub_82345330);  // reads the signed in players
REX_HOOK_RAW(sub_825CA000) {
  const u32 flags = ctx.r3.u32, open_slots = ctx.r5.u32, nonce = ctx.r7.u32, info = ctx.r8.u32;
  const u32 overlapped = ctx.r9.u32, handle = ctx.r10.u32, player = OwnPlayer();
  if (flags == kSessionFlagsLocal || !nonce || !info || !handle) return __imp__sub_825CA000(ctx, base);
  if (!player) {
    ctx.r3.u64 = kFailedToStart;
    return;
  }
  ctx.r9.u64 = 0;  // the handle is made at once
  __imp__sub_825CA000(ctx, base);
  if (ctx.r3.u32 != 0) return;
  // The first start registers the player after the game has read who is signed in.
  ctx.r3.u64 = kState;
  sub_82345330(ctx, base);
  Store<u64>(base + kState, kMachine | player);
  Versus::Job job;
  job.overlapped = overlapped;
  if (flags & kHost) {
    std::random_device random;
    u8* const p = base + info;
    for (int i = 0; i < 8; i += 4) Store<u32>(p + i, random());
    p[0] = static_cast<u8>(0x80 | (p[0] & 0x0F));  // an online game's id
    FillAddress(p + 8, player);
    for (int i = 44; i < 60; i += 4) Store<u32>(p + i, random());
    job.kind = Versus::Job::kOpenGame;
    job.secret = Hex(p + 44, 16);
    job.settings = TheVersus().Settings();
    job.hidden = open_slots == 0;
  } else {
    job.kind = Versus::Job::kJoinGame;
  }
  job.game = Hex(base + info, 8);
  std::memcpy(base + nonce, base + info + 44, 8);  // both ends need the same
  TheVersus().ForgetPeers();
  TheVersus().SetHandle(Load<u32>(base + handle));
  // A guest does not wait: it starts to connect at once, and its packets repeat until the server has seated it.
  if (overlapped) Store<u32>(base + overlapped, kPending);
  TheVersus().Add(std::move(job));
  ctx.r3.u64 = overlapped ? kPending : 0;
}

// XSessionDelete: handle, overlapped
REX_EXTERN(__imp__sub_825CA258);
REX_HOOK_RAW(sub_825CA258) {
  if (TheVersus().IsOnline(ctx.r3.u32)) {
    TheVersus().SetHandle(0);
    TheVersus().ForgetPeers();
    TheVersus().Add({.kind = Versus::Job::kLeave});
  }
  __imp__sub_825CA258(ctx, base);
}

// XSessionJoinRemote and XSessionLeaveRemote: handle, count, xuids
REX_EXTERN(__imp__sub_825CA3B0);
REX_HOOK_RAW(sub_825CA3B0) {
  TheVersus().Peers(base, ctx.r4.u32, ctx.r5.u32, true);
  __imp__sub_825CA3B0(ctx, base);
}
static void Leave(PPCContext& ctx, u8* base) {
  if (ctx.r6.u32) E4Finish(base, ctx.r6.u32, 0, 0);
  ctx.r3.u64 = ctx.r6.u32 ? kPending : 0;
}
REX_HOOK_RAW(sub_825CA500) {
  TheVersus().Peers(base, ctx.r4.u32, ctx.r5.u32, false);
  Leave(ctx, base);
}
REX_HOOK_RAW(sub_825CA458) { Leave(ctx, base); }  // XSessionLeaveLocal, which the engine does not have

// XSessionSearchEx: procedure, user, results, users, properties, contexts, their arrays, then on the stack the
// buffer's size, the buffer and the overlapped
REX_EXTERN(__imp__sub_825CA7C8);
REX_HOOK_RAW(sub_825CA7C8) {
  const u32 size = StackArgument(ctx, base, 9), results = StackArgument(ctx, base, 10), overlapped = StackArgument(ctx, base, 11);
  const u32 most = ctx.r5.u32, contexts = ctx.r10.u32;
  if (!results || !overlapped || !size || Load<u32>(base + size) < 8 + most * 1326) return __imp__sub_825CA7C8(ctx, base);
  Versus::Job job;
  job.kind = Versus::Job::kFind;
  job.overlapped = overlapped;
  job.results = results;
  job.results_size = Load<u32>(base + size);
  job.most = most;
  for (u32 i = 0; contexts && i < std::min<u32>(ctx.r8.u32, 16); ++i) {
    const u32 id = Load<u32>(base + contexts + i * 8), value = Load<u32>(base + contexts + i * 8 + 4);
    if (id == kGameType) job.type = value;
    if (id == kGameMode) job.mode = value;
  }
  Store<u32>(base + results, 0);
  Store<u32>(base + results + 4, 0);
  Store<u32>(base + overlapped, kPending);
  TheVersus().Add(std::move(job));
  ctx.r3.u64 = kPending;
}

// XSessionArbitrationRegister: handle, flags, nonce, size, results, overlapped. Lists who is in the game.
REX_EXTERN(__imp__sub_825CA5A8);
REX_HOOK_RAW(sub_825CA5A8) {
  const u32 handle = ctx.r3.u32, results = ctx.r7.u32, overlapped = ctx.r8.u32;
  __imp__sub_825CA5A8(ctx, base);
  if (!results || !overlapped || !TheVersus().IsOnline(handle)) return;
  const std::set<u32> members = TheVersus().Members();
  u8* const out = base + results;
  std::memset(out, 0, 3592);
  Store<u32>(out, static_cast<u32>(members.size()));
  Store<u32>(out + 4, results + 8);
  u32 i = 0;
  for (const u32 member : members) {
    const u32 users = 8 + static_cast<u32>(members.size()) * 24 + i * 8;
    u8* const row = out + 8 + i * 24;
    Store<u64>(row, kMachine | member);
    Store<u32>(row + 8, 1);
    Store<u32>(row + 12, 1);
    Store<u32>(row + 16, results + users);
    Store<u64>(out + users, kXuid | member);
    ++i;
  }
}

// ---- Xbox screens that do not exist here. The game would wait for ever for them to close.
REX_HOOK_RAW(sub_823C0638) { ctx.r3.u64 = kFailedToStart; }  // gamer card
REX_HOOK_RAW(sub_823C0648) { ctx.r3.u64 = kFailedToStart; }  // player review
REX_HOOK_RAW(sub_823C0650) { ctx.r3.u64 = kFailedToStart; }  // marketplace

// XLaunchNewImage. The game only uses it to go back to the Xbox dashboard.
REX_HOOK_RAW(sub_823BC9E8) {
  REXLOG_INFO("leaving for the home screen");
  e4::ExitToHome();
}

// The versus menu. Its second screen asks for a player or a ranked match. Results of ranked ones could be made up
// between two friends, so only player matches are offered: the choice stays on the first.
REX_EXTERN(__imp__sub_822C7DD8);
REX_HOOK_RAW(sub_822C7DD8) {
  constexpr u32 kMenu = 0x8840C688, kCursor = kMenu + 20, kScreen = kMenu + 28, kRanked = kMenu + 64, kPads = 0x881792F0;
  if (REX_LOAD_U32(kScreen) == 2) {
    REX_STORE_U32(kCursor, 0);
    REX_STORE_U32(kRanked, 0);
    for (const u32 direction : {5u, 13u, 117u, 125u}) REX_STORE_U8(kPads + direction, 0);
  }
  __imp__sub_822C7DD8(ctx, base);
}
