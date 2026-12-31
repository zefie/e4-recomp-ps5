// Online leaderboards. The game reads and writes them as it did on Xbox LIVE; its requests go to the
// server in ../server instead.
//   scores:   sub_823473C8 queues them in <folder>/online/<profile>_scores.txt, and a thread sends them
//   rankings: the enumerators of sub_823BC8D8 and sub_823BC938 are filled from the server
//   player:   <folder>/online/<profile>.txt holds "id key name", then the profile name it was made from,
//             or the one the player picked: name= in args.txt, which the Network menu writes
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <random>
#include <sys/stat.h>
#include <vector>

#include <rex/logging/log_category.h>
#include <rex/platform.h>
#include <rex/ppc/hook.h>

#include "e4_online.h"
#include "e4_online_host.h"

#ifndef E4_SERVER_URL
#define E4_SERVER_URL ""  // from .env, see .env.example
#endif
#include "generated/default/e4_funcs.h"

namespace {

using namespace std::chrono_literals;

struct Board {
  u32 id;
  u32 count;
  u32 rating;       // the property that ranks the board
  u32 columns[22];  // the property of column 1, 2, ...
};
// From the leaderboard schema in the game's own package.
constexpr Board kBoards[] = {
    {1, 3, 0x20000001, {0x20000001, 0x30000005, 0x10000003}},
    {2, 3, 0x20000001, {0x20000001, 0x30000005, 0x10000003}},
    {3, 3, 0x20000001, {0x20000001, 0x10000004, 0x10000003}},
    {4, 3, 0x20000001, {0x10000003, 0x20000001, 0x10000004}},
    {5, 3, 0x20000001, {0x20000001, 0x10000004, 0x10000003}},
    {6, 3, 0x20000001, {0x20000001, 0x10000004, 0x10000003}},
    {7, 3, 0x20000001, {0x20000001, 0x10000004, 0x10000003}},
    {8, 3, 0x20000001, {0x20000001, 0x30000005, 0x10000003}},
    {9, 3, 0x20000001, {0x20000001, 0x30000005, 0x10000003}},
    {10, 3, 0x20000001, {0x20000001, 0x30000005, 0x10000003}},
    {11, 3, 0x20000001, {0x20000001, 0x30000005, 0x10000003}},
    {12, 3, 0x20000001, {0x20000001, 0x30000005, 0x10000003}},
    {13, 1, 0x20000007, {0x30000006}},
    {14, 2, 0x20000007, {0x20000007, 0x30000006}},
    {15, 2, 0x20000001, {0x20000001, 0x10000004}},
    {16, 3, 0x20000001, {0x20000001, 0x30000005, 0x10000003}},
    {17, 3, 0x20000001, {0x20000001, 0x30000005, 0x10000003}},
    {18, 3, 0x20000001, {0x20000001, 0x30000005, 0x10000003}},
    {19, 3, 0x20000001, {0x20000001, 0x30000005, 0x10000003}},
    {20, 2, 0x2000000A, {0x2000000A, 0x2000000B}},
    {21, 2, 0x2000000A, {0x2000000A, 0x2000000B}},
    {22, 3, 0x20000001, {0x20000001, 0x30000005, 0x10000003}},
    {23, 3, 0x20000001, {0x20000001, 0x30000005, 0x10000003}},
    {24, 3, 0x20000001, {0x20000001, 0x30000005, 0x10000003}},
    {25, 3, 0x20000001, {0x20000001, 0x30000005, 0x10000003}},
    {26, 3, 0x20000001, {0x20000001, 0x30000005, 0x10000003}},
    {27, 3, 0x20000001, {0x20000001, 0x30000005, 0x10000003}},
    {28, 2, 0x20000001, {0x20000001, 0x10000004}},
    {29, 2, 0x2000000A, {0x2000000B, 0x2000000A}},
    {30, 2, 0x20000007, {0x30000006, 0x20000007}},
    {31, 22, 0x20000001, {0x20000001, 0x3000000C, 0x2000000D, 0x2000000E, 0x2000000F, 0x20000010, 0x20000011, 0x20000012, 0x20000013, 0x20000014, 0x20000015, 0x20000016, 0x20000017, 0x20000018, 0x20000019, 0x2000001A, 0x2000001B, 0x2000001C, 0x2000001D, 0x2000001E, 0x2000001F, 0x20000020}},
    {32, 22, 0x20000001, {0x20000001, 0x3000000C, 0x2000000D, 0x2000000E, 0x2000000F, 0x20000010, 0x20000011, 0x20000012, 0x20000013, 0x20000014, 0x20000015, 0x20000016, 0x20000017, 0x20000018, 0x20000019, 0x2000001A, 0x2000001B, 0x2000001C, 0x2000001D, 0x2000001E, 0x2000001F, 0x20000020}},
};

constexpr u32 kPending = 997;
constexpr u32 kFailed = 1627;
constexpr u32 kErrorTimeout = 0x80072EE2;
constexpr u32 kErrorAborted = 0x800703E3;
constexpr u64 kOtherPlayers = 0x0009000000000000ull;

const Board* FindBoard(u32 id) {
  for (const Board& board : kBoards) {
    if (board.id == id) return &board;
  }
  return nullptr;
}

// Win counts need adding up on the server, and their mode needs multiplayer first.
bool IsVersus(u32 board) { return board == 20 || board == 21 || board == 29; }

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

struct Read {
  u32 handle = 0, buffer = 0, size = 0, overlapped = 0;
  u32 board = 0, rows = 0, start = 1;
  bool around = false;
  std::vector<u16> columns;
};

struct Score {
  u32 board;
  i64 rating;
  std::string columns;
};

class Online {
 public:
  bool SignedIn() const { return signed_in_.load(std::memory_order_acquire); }
  std::string Name() {
    std::lock_guard lock(mutex_);
    return name_;
  }

  bool Account(E4Account& account) {
    std::lock_guard lock(mutex_);
    if (!enabled_ || paused_) return false;
    // Without a key e4_versus.cpp sends nothing either.
    account = {static_cast<u32>(player_), server_, unanswered_ ? std::string() : key_, name_};
    return true;
  }

  /** Called every frame. Starts the threads once the game is up. */
  void Frame(u8* base) {
    if (started_) return;
    started_ = true;
    base_ = base;
    const char* folder = std::getenv("E4_ONLINE_FOLDER");
    if (!folder || !*folder) return;
    folder_ = std::string(folder) + "/online";
    mkdir(folder_.c_str(), 0777);
    profile_ = e4::ProfileName();
    console_name_ = profile_;
    if (const char* name = std::getenv("E4_PLAYER_NAME"); name && *name) {
      if (AllowedName(name)) {
        profile_ = name;
        chosen_ = true;
      } else {
        e4::Tell("The name in args.txt is not possible: 2 to 15 letters, digits, spaces, _ . - and a letter or digit first.");
      }
    }
    file_ = e4::ProfileId();
    if (const char* server = std::getenv("E4_SERVER"); server && *server && server_ != server) {
      // Another server gets a key of its own. It could play as this player on the first one if it saw that key.
      server_ = server;
      u32 hash = 2166136261u;
      for (const char c : server_) hash = (hash ^ static_cast<u8>(c)) * 16777619u;
      char text[10];
      std::snprintf(text, sizeof(text), "_%08x", hash);
      file_ += text;
    }
    if (server_.empty()) return;  // built without a server
    LoadPlayer();
    LoadScores();
    {
      // The game opens its leaderboards at once. Registering goes on behind them.
      std::lock_guard lock(mutex_);
      if (name_.empty()) name_ = profile_;
      const char* ask = std::getenv("E4_ONLINE_ASK");  // set when args.txt has no online= yet
      unanswered_ = ask && *ask;
      enabled_ = true;
    }
    signed_in_.store(true, std::memory_order_release);
    std::thread([this] { SendLoop(); }).detach();
    std::thread([this] { ReadLoop(); }).detach();
  }

  void AddScore(u32 board, i64 rating, std::string columns) {
    std::lock_guard lock(mutex_);
    if (!enabled_ || paused_) return;
    scores_.push_back({board, rating, std::move(columns)});
    if (scores_.size() > 200) scores_.pop_front();
    SaveScoresLocked();
    wake_.notify_all();
  }

  void AddEnumerator(Read read) {
    std::lock_guard lock(mutex_);
    enumerators_[read.handle] = std::move(read);
  }

  /** True when the handle is a ranking, which then completes later. */
  bool Enumerate(u32 handle, u32 buffer, u32 size, u32 overlapped) {
    std::lock_guard lock(mutex_);
    const auto found = enumerators_.find(handle);
    if (found == enumerators_.end() || !overlapped) return false;
    Read read = found->second;
    read.buffer = buffer;
    read.size = size;
    read.overlapped = overlapped;
    Store<u32>(base_ + overlapped, kPending);
    reads_.push_back(std::move(read));
    wake_.notify_all();
    return true;
  }

  bool Cancel(u32 overlapped) {
    std::lock_guard lock(mutex_);
    bool found = false;
    if (active_ && active_->overlapped == overlapped) {
      active_ = nullptr;
      found = true;
    }
    found |= std::erase_if(reads_, [&](const Read& read) { return read.overlapped == overlapped; }) > 0;
    if (found) FinishLocked(overlapped, kErrorAborted, 0);
    return found;
  }

  void Close(u32 handle) {
    std::lock_guard lock(mutex_);
    if (!enumerators_.erase(handle)) return;
    if (active_ && active_->handle == handle) active_ = nullptr;
    std::erase_if(reads_, [&](const Read& read) { return read.handle == handle; });
  }

  /** Stops or goes on with everything that is sent. A game that started without online needs a new start for it. */
  void Pause(bool pause) {
    std::lock_guard lock(mutex_);
    paused_ = pause;
    wake_.notify_all();
  }

  bool Unanswered() {
    std::lock_guard lock(mutex_);
    return enabled_ && unanswered_;
  }
  void Answer(bool wanted) {
    std::lock_guard lock(mutex_);
    unanswered_ = false;
    paused_ = !wanted;
    wake_.notify_all();
  }

  bool Running() {
    std::lock_guard lock(mutex_);
    return enabled_;
  }

  /** Asks the server for another name. The answer comes later in RenameState. */
  void Rename(std::string name) {
    {
      std::lock_guard lock(mutex_);
      if (rename_.busy) return;
      rename_ = {true, false, "Asking the server..."};
    }
    std::thread([this, name = std::move(name)] {
      std::string message;
      const bool done = RenameNow(name, message);
      std::lock_guard lock(mutex_);
      rename_ = {false, done, message};
    }).detach();
  }
  E4Rename RenameState() {
    std::lock_guard lock(mutex_);
    return rename_;
  }

 private:
  bool RenameNow(const std::string& name, std::string& message) {
    std::lock_guard names(names_);
    std::string key;
    u64 id;
    {
      std::lock_guard lock(mutex_);
      key = key_;
      id = player_;
      if (!enabled_ || SilentLocked() || key.empty()) {
        message = enabled_ && !SilentLocked() ? "Not registered with the server yet. Try again in a minute." : "Network features are off.";
        return false;
      }
    }
    // The server's names are unique whatever their case, and it checks and changes in one step.
    const e4::Response response = e4::Http(server_, key, "do=rename&name=" + e4::UrlEncode(name));
    const std::string answer = Split(response.text, '\n')[0];
    REXLOG_INFO("online: chosen name: {} {}", response.status, answer);
    if (response.status == 200 && answer == "ok") {
      registered_as_ = profile_ = name;
      chosen_ = name != console_name_;  // back to the console's name: follow that again
      const bool saved = SavePlayer(id, key, name) & E4SaveArgument("name=", chosen_ ? name : "");
      SignIn(id, key, name);
      message = saved ? "Your name is now " + name + "." : "Your name is now " + name + ", but it could not be saved here.";
      return true;
    }
    switch (response.status) {
      case 409: message = "Another player already has that name."; break;
      case 422: message = "The server does not take that name."; break;
      case 429: message = "Too many changes. Try again in an hour."; break;
      case 401: message = "The server does not know this player. Restart the game."; Forget(); break;
      case 403: message = "This player is banned."; break;
      default: message = "The server is not answering. Try again later."; break;
    }
    return false;
  }

  bool SavePlayer(u64 id, const std::string& key, const std::string& name) {
    return WriteFile(file_ + ".txt", std::to_string(id) + " " + key + " " + name + "\n" + registered_as_ + "\n");
  }

  void LoadPlayer() {
    std::ifstream file(folder_ + "/" + file_ + ".txt");
    std::string id, key, name;
    if (!(file >> id >> key >> std::ws)) return;
    std::getline(file, name);
    std::getline(file, registered_as_);
    if (key.size() == 64 && !name.empty()) SignIn(std::strtoull(id.c_str(), nullptr, 10), key, name);
  }

  void SignIn(u64 id, std::string key, std::string name) {
    std::lock_guard lock(mutex_);
    player_ = id;
    key_ = std::move(key);
    name_ = std::move(name);
    REXLOG_INFO("online: signed in, player {}", id);
  }

  bool WriteFile(const std::string& name, const std::string& text) {
    const std::string path = folder_ + "/" + name, temporary = path + ".tmp";
    std::FILE* file = std::fopen(temporary.c_str(), "wb");
    if (!file) return false;
    bool good = std::fwrite(text.data(), 1, text.size(), file) == text.size();
    good = std::fclose(file) == 0 && good;
    if (good && std::rename(temporary.c_str(), path.c_str()) == 0) return true;
    std::remove(temporary.c_str());
    REXLOG_ERROR("online: cannot write {}", name);
    return false;
  }

  void LoadScores() {
    std::ifstream file(folder_ + "/" + file_ + "_scores.txt");
    for (std::string line; std::getline(file, line);) {
      const auto parts = Split(line, ' ');
      if (parts.size() == 3) {
        scores_.push_back({static_cast<u32>(std::strtoul(parts[0].c_str(), nullptr, 10)),
                           std::strtoll(parts[1].c_str(), nullptr, 10), parts[2]});
      }
    }
  }

  void SaveScoresLocked() {
    std::string text;
    for (const Score& score : scores_) {
      text += std::to_string(score.board) + " " + std::to_string(score.rating) + " " + score.columns + "\n";
    }
    WriteFile(file_ + "_scores.txt", text);
  }

  /** As the server has it, so that a wrong one can be told without asking. */
  static bool AllowedName(std::string_view name) {
    const auto plain = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); };
    return name.size() >= 2 && name.size() <= 15 && plain(name[0]) &&
           std::all_of(name.begin(), name.end(), [&](char c) { return plain(c) || c == ' ' || c == '_' || c == '.' || c == '-'; });
  }

  /** The profile name, or with a number behind it when someone else has it. */
  std::string Candidate(int attempt) const {
    if (attempt == 0) return profile_;
    char number[8];
    std::snprintf(number, sizeof(number), "-%04u", static_cast<unsigned>(std::random_device{}() % 10000));
    return profile_.substr(0, 10) + number;
  }

  /** Registers under the profile name, or follows a change of it. Goes on until the server takes it. */
  void Register() {
    bool told = false;
    for (int attempt = 0;;) {
      WaitWhilePaused();
      std::unique_lock names(names_);  // not while the player changes the name
      std::string key, current;
      u64 id;
      {
        std::lock_guard lock(mutex_);
        key = key_;
        id = player_;
        current = name_;
      }
      // Someone else had the profile's name, so this player got a number. It may be free by now, so ask once.
      const bool settled = !key.empty() && registered_as_ == profile_;
      if (settled && current == profile_) return;
      const std::string name = Candidate(attempt);
      const e4::Response response = e4::Http(
          server_, key, (key.empty() ? "do=register&name=" : "do=rename&name=") + e4::UrlEncode(name));
      const auto lines = Split(response.text, '\n');
      if (response.status == 200 && lines[0] == "ok") {
        if (key.empty()) {
          const auto fields = Split(lines.size() > 1 ? lines[1] : "", '\t');
          if (fields.size() == 2 && fields[1].size() == 64) {
            id = std::strtoull(fields[0].c_str(), nullptr, 10);
            key = fields[1];
          }
        }
        if (!key.empty()) {
          registered_as_ = profile_;
          SavePlayer(id, key, name);
          SignIn(id, key, name);
          e4::Tell("Leaderboards are on. Your scores are public under the name " + name +
                   ". To change your display name or disable network features, please visit options.");
          return;
        }
      }
      if (chosen_ && (response.status == 409 || response.status == 422)) {
        // A name that the player picked gets no number. The old one stays, and without one the profile's is next.
        e4::Tell("The name " + profile_ + (response.status == 409 ? " is taken." : " is not allowed.") +
                  (key.empty() ? "" : " You are still " + current + "."));
        chosen_ = false;
        profile_ = console_name_;
        if (!key.empty()) return;
        attempt = 0;
        continue;
      }
      if (settled && response.status != 401) return;  // the one with the number stays
      REXLOG_WARN("online: name: {} {}", response.status, lines[0]);
      if (response.status == 409 && ++attempt < 10) continue;
      if (response.status == 401 && !key.empty()) {
        Forget();
        continue;
      }
      if (response.status == 403) return;
      if (!told) e4::Tell("The leaderboard server is not answering. Scores are kept and sent later.");
      told = true;
      attempt = 0;
      names.unlock();
      std::this_thread::sleep_for(60s);
    }
  }

  /** The server no longer knows this player, as after a new database. */
  void Forget() {
    std::lock_guard lock(mutex_);
    key_.clear();
    player_ = 0;
  }

  /** Nothing may be sent: switched off, or the player was not asked yet. */
  bool SilentLocked() const { return paused_ || unanswered_; }

  void WaitWhilePaused() {
    std::unique_lock lock(mutex_);
    wake_.wait(lock, [&] { return !SilentLocked(); });
  }

  void SendLoop() {
    Register();
    for (;;) {
      Score score;
      std::string key;
      {
        std::unique_lock lock(mutex_);
        wake_.wait(lock, [&] { return !scores_.empty() && !SilentLocked(); });
        score = scores_.front();
        key = key_;
      }
      const e4::Response response =
          e4::Http(server_, key, "do=submit&board=" + std::to_string(score.board) + "&rating=" +
                                     std::to_string(score.rating) + "&cols=" + e4::UrlEncode(score.columns));
      REXLOG_INFO("online: score for board {}: {} {}", score.board, response.status,
                  Split(response.text, '\n')[0]);
      if (response.status == 200 || response.status == 422 || response.status == 404) {
        std::lock_guard lock(mutex_);
        if (!scores_.empty()) scores_.pop_front();
        SaveScoresLocked();
      } else if (response.status == 401) {
        Forget();
        Register();
      } else {
        std::this_thread::sleep_for(60s);  // kept, and sent again
      }
    }
  }

  void ReadLoop() {
    for (;;) {
      Read read;
      std::string key;
      {
        std::unique_lock lock(mutex_);
        wake_.wait(lock, [&] { return !reads_.empty(); });
        read = std::move(reads_.front());
        reads_.pop_front();
        if (SilentLocked()) {
          FinishLocked(read.overlapped, kErrorTimeout, 0);
          continue;
        }
        active_ = &read;
        key = key_;
      }
      std::string body = read.around ? "do=around" : "do=top&from=" + std::to_string(read.start);
      body += "&board=" + std::to_string(read.board) + "&count=" + std::to_string(read.rows);
      const e4::Response response = e4::Http(server_, key, body);
      std::lock_guard lock(mutex_);
      if (!active_) continue;  // cancelled, and its memory may be gone
      active_ = nullptr;
      const auto lines = Split(response.text, '\n');
      if (response.status != 200 || lines[0] != "ok" || !FillLocked(read, lines)) {
        REXLOG_WARN("online: board {}: {} {}", read.board, response.status, lines[0]);
        FinishLocked(read.overlapped, kErrorTimeout, 0);
      }
    }
  }

  void FinishLocked(u32 overlapped, u32 error, u32 length) { E4Finish(base_, overlapped, error, length); }

  // XUSER_STATS_READ_RESULTS, one view of 16 bytes, rows of 48 and columns of 24
  bool FillLocked(const Read& read, const std::vector<std::string>& lines) {
    const u32 columns = static_cast<u32>(read.columns.size());
    const u32 rows_at = 24, columns_at = rows_at + read.rows * 48;
    if (read.size < columns_at + read.rows * columns * 24) return false;
    u8* out = base_ + read.buffer;
    std::memset(out, 0, read.size);
    u32 rows = 0;
    for (size_t i = 2; i < lines.size() && rows < read.rows; ++i) {
      const auto fields = Split(lines[i], '\t');  // rank, id, rating, name, columns
      if (fields.size() != 5) continue;
      u8* row = out + rows_at + rows * 48;
      const u32 row_columns = columns_at + rows * columns * 24;
      const u64 id = std::strtoull(fields[1].c_str(), nullptr, 10);
      Store<u64>(row, id == player_ ? own_xuid : kOtherPlayers | id);
      Store<u32>(row + 8, static_cast<u32>(std::strtoul(fields[0].c_str(), nullptr, 10)));
      Store<u64>(row + 16, static_cast<u64>(std::strtoll(fields[2].c_str(), nullptr, 10)));
      std::strncpy(reinterpret_cast<char*>(row + 24), fields[3].c_str(), 15);
      Store<u32>(row + 40, columns);
      Store<u32>(row + 44, read.buffer + row_columns);
      const auto values = Split(fields[4], ',');
      for (u32 c = 0; c < columns; ++c) {
        u8* column = out + row_columns + c * 24;
        Store<u16>(column, read.columns[c]);
        const Board* board = FindBoard(read.board);
        const u32 index = read.columns[c] - 1u;
        const u8 type = board && index < board->count ? static_cast<u8>(board->columns[index] >> 28) : 0;
        column[8] = type;
        for (const std::string& value : values) {
          const auto parts = Split(value, ':');
          if (parts.size() != 3 || std::strtoul(parts[0].c_str(), nullptr, 10) != read.columns[c]) continue;
          if (type == 1) Store<u32>(column + 16, static_cast<u32>(std::strtoll(parts[2].c_str(), nullptr, 10)));
          if (type == 2) Store<u64>(column + 16, static_cast<u64>(std::strtoll(parts[2].c_str(), nullptr, 10)));
          if (type == 3) Store<u64>(column + 16, std::strtoull(parts[2].c_str(), nullptr, 16));
        }
      }
      ++rows;
    }
    Store<u32>(out, 1);
    Store<u32>(out + 4, read.buffer + 8);
    Store<u32>(out + 8, read.board);
    Store<u32>(out + 12, static_cast<u32>(std::strtoul(lines.size() > 1 ? lines[1].c_str() : "0", nullptr, 10)));
    Store<u32>(out + 16, rows);
    Store<u32>(out + 20, read.buffer + rows_at);
    REXLOG_INFO("online: board {}: {} rows", read.board, rows);
    FinishLocked(read.overlapped, 0, 1);
    return true;
  }

 public:
  u64 own_xuid = 0;

 private:
  std::mutex mutex_;
  std::condition_variable wake_;
  std::atomic<bool> signed_in_{false};
  bool started_ = false, enabled_ = false, paused_ = false, unanswered_ = false;
  E4Rename rename_;
  std::mutex names_;  // held while a name is asked for, and taken before mutex_
  u8* base_ = nullptr;
  std::string folder_, server_ = E4_SERVER_URL, key_, name_;
  std::string profile_, registered_as_, file_;  // file_: the profile's id, which names its files
  std::string console_name_;  // the profile's name, also when the player picked another: chosen_
  bool chosen_ = false;
  u64 player_ = 0;
  std::deque<Score> scores_;
  std::map<u32, Read> enumerators_;
  std::deque<Read> reads_;
  Read* active_ = nullptr;
};

Online& TheOnline() {
  static Online* online = new Online;  // never destroyed: its threads run until the process ends
  return *online;
}

}  // namespace

void E4OnlineFrame(u8* base) { TheOnline().Frame(base); }
bool E4GetAccount(E4Account& account) { return TheOnline().Account(account); }
void E4PauseOnline(bool pause) { TheOnline().Pause(pause); }
bool E4OnlineUnanswered() { return TheOnline().Unanswered(); }
void E4AnswerOnline(bool wanted) { TheOnline().Answer(wanted); }
bool E4OnlineRunning() { return TheOnline().Running(); }
void E4StartRename(const std::string& name) { TheOnline().Rename(name); }
E4Rename E4RenameState() { return TheOnline().RenameState(); }

void E4Finish(u8* base, u32 overlapped, u32 error, u32 length) {
  u8* p = base + overlapped;
  Store<u32>(p + 4, length);
  Store<u32>(p + 24, error);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  Store<u32>(p, error ? kFailed : 0u);  // last: the game polls this
}

// XUserGetSigninState: 2 is signed in to LIVE, which the game wants before it touches leaderboards.
REX_EXTERN(__imp__sub_823BC7E8);
REX_HOOK_RAW(sub_823BC7E8) {
  const u32 user = ctx.r3.u32;
  __imp__sub_823BC7E8(ctx, base);
  if (user == 0 && ctx.r3.u32 != 0 && TheOnline().SignedIn()) ctx.r3.u64 = 2;
}

// XUserGetName. The engine files saves under its own profile name, so that one stays as it is.
REX_EXTERN(__imp__sub_823BC7E0);
REX_HOOK_RAW(sub_823BC7E0) {
  const u32 user = ctx.r3.u32, buffer = ctx.r4.u32, size = ctx.r5.u32;
  __imp__sub_823BC7E0(ctx, base);
  if (user != 0 || !buffer || size == 0 || !TheOnline().SignedIn()) return;
  const std::string name = TheOnline().Name();
  const size_t length = std::min<size_t>(name.size(), size - 1);
  std::memcpy(base + buffer, name.data(), length);
  base[buffer + length] = 0;
}

// Sends one result: r4 is the player, r5 the views (id, property count, properties), r6 their count.
REX_EXTERN(__imp__sub_823473C8);
REX_HOOK_RAW(sub_823473C8) {
  const u32 views = ctx.r5.u32, count = ctx.r6.u32;
  for (u32 v = 0; v < count && v < 8 && views; ++v) {
    const u8* view = base + views + v * 12;
    const Board* board = FindBoard(Load<u32>(view));
    const u32 properties = Load<u32>(view + 4), list = Load<u32>(view + 8);
    if (!board || IsVersus(board->id) || !list || properties > 64) continue;
    bool rated = false;
    i64 rating = 0;
    std::string columns;
    for (u32 p = 0; p < properties; ++p) {
      const u8* property = base + list + p * 24;
      const u32 id = Load<u32>(property);
      std::string value;
      switch (id >> 28) {
        case 1: value = "i:" + std::to_string(Load<i32>(property + 16)); break;
        case 2: value = "i:" + std::to_string(Load<i64>(property + 16)); break;
        case 3: {
          char hex[24];
          std::snprintf(hex, sizeof(hex), "d:%016llx", static_cast<unsigned long long>(Load<u64>(property + 16)));
          value = hex;
          break;
        }
        default: continue;
      }
      if (id == board->rating) {
        rating = Load<i64>(property + 16);
        rated = true;
      }
      for (u32 c = 0; c < board->count; ++c) {
        if (board->columns[c] == id) columns += (columns.empty() ? "" : ",") + std::to_string(c + 1) + ":" + value;
      }
    }
    if (rated && rating > 0) TheOnline().AddScore(board->id, rating, columns);
  }
  __imp__sub_823473C8(ctx, base);
}

// XUserCreateStatsEnumeratorByRank and ByXuid: title, rank or player, rows, spec count, specs, size, handle.
namespace {
void NoteEnumerator(PPCContext& ctx, u8* base, void (*original)(PPCContext&, u8*), bool around) {
  Read read;
  read.around = around;
  read.start = around ? 1 : std::max<u32>(1, ctx.r4.u32);
  read.rows = std::min<u32>(100, ctx.r5.u32);
  const u32 specs = ctx.r6.u32, spec = ctx.r7.u32, handle = ctx.r9.u32;
  if (around) TheOnline().own_xuid = ctx.r4.u64;
  if (specs == 1 && spec) {
    read.board = Load<u32>(base + spec);
    const u32 columns = std::min<u32>(64, Load<u32>(base + spec + 4));
    for (u32 c = 0; c < columns; ++c) read.columns.push_back(Load<u16>(base + spec + 8 + c * 2));
  }
  original(ctx, base);
  if (ctx.r3.u32 == 0 && specs == 1 && spec && handle && TheOnline().SignedIn()) {
    read.handle = Load<u32>(base + handle);
    TheOnline().AddEnumerator(std::move(read));
  }
}
}  // namespace
REX_EXTERN(__imp__sub_823BC8D8);
REX_HOOK_RAW(sub_823BC8D8) { NoteEnumerator(ctx, base, __imp__sub_823BC8D8, false); }
REX_EXTERN(__imp__sub_823BC938);
REX_HOOK_RAW(sub_823BC938) { NoteEnumerator(ctx, base, __imp__sub_823BC938, true); }

// XEnumerate: handle, buffer, size, item count, overlapped
REX_EXTERN(__imp__sub_823BCB88);
REX_HOOK_RAW(sub_823BCB88) {
  if (TheOnline().Enumerate(ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r7.u32)) {
    ctx.r3.u64 = kPending;
    return;
  }
  __imp__sub_823BCB88(ctx, base);
}

// XCancelOverlapped
REX_EXTERN(__imp__sub_823BCBA0);
REX_HOOK_RAW(sub_823BCBA0) {
  if (TheOnline().Cancel(ctx.r3.u32) || E4VersusCancel(ctx.r3.u32)) {
    ctx.r3.u64 = 0;
    return;
  }
  __imp__sub_823BCBA0(ctx, base);
}

// CloseHandle
REX_EXTERN(__imp__sub_823BC348);
REX_HOOK_RAW(sub_823BC348) {
  TheOnline().Close(ctx.r3.u32);
  __imp__sub_823BC348(ctx, base);
}

// The leaderboard screen asks for rows: r3 is the board, r4 the filter (0 own, 1 all, 2 friends). There are no
// friends here, so the button goes on to the next filter.
REX_EXTERN(__imp__sub_8229B0D8);
REX_HOOK_RAW(sub_8229B0D8) {
  if (ctx.r4.u32 > 1) {
    ctx.r4.u64 = 0;
    Store<u32>(base + 0x828CA880 + 8, 0);
  }
  __imp__sub_8229B0D8(ctx, base);
}

// The friends request itself, should anything still make it.
REX_HOOK_RAW(sub_823468E0) {
  u8* state = base + 0x88349860;
  Store<u32>(state + 1672, Load<u32>(state + 1668));
  Store<u32>(state + 1668, 10);
  Store<u32>(state + 1676, 0);
  ctx.r3.u64 = 0x80004005;
}

// XInputGetState: E4_KEYS="seconds:buttons,..." (buttons in hex) presses them for testing.
REX_EXTERN(__imp__sub_823C0738);
REX_HOOK_RAW(sub_823C0738) {
  const u32 user = ctx.r3.u32, state = ctx.r4.u32;
  __imp__sub_823C0738(ctx, base);
  if (!state) return;
#if !REX_PLATFORM_PS5
  static const std::vector<std::string> keys = Split(std::getenv("E4_KEYS") ? std::getenv("E4_KEYS") : "", ',');
  static const auto start = std::chrono::steady_clock::now();
  if (user == 0 && !keys[0].empty()) {
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    u32 buttons = 0;
    for (const std::string& key : keys) {
      const double at = std::atof(key.c_str());
      const size_t second = key.find(':', key.find(':') + 1);  // a third number is how long, 0.4 without it
      const double length = second == key.npos ? 0.4 : std::atof(key.c_str() + second + 1);
      if (now >= at && now < at + length) buttons |= std::strtoul(key.c_str() + key.find(':') + 1, nullptr, 16);
    }
    static u32 last = 0;
    if (buttons != last && buttons) std::fprintf(stderr, "[e4] key %X at %.1f\n", buttons, now);
    last = buttons;
    std::memset(base + state, 0, 16);
    Store<u32>(base + state, static_cast<u32>(now * 60));
    Store<u16>(base + state + 4, static_cast<u16>(buttons));
    ctx.r3.u64 = 0;
  }
#endif
  if (user == 0) {
    E4AchievementsInput(base, state);
    E4NetworkInput(base, state);
  }
}
