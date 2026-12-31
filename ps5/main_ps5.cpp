// PS5 title entry. The player's own game package goes next to eboot.bin under any name. It is read in place.
//   PPSA58410/<package>             the LIVE, PIRS or CON package
//   PPSA58410/userdata/logs         warnings and errors of the last three starts, or everything with log=1
//   PPSA58410/userdata/user         saves and shader caches
//   PPSA58410/userdata/gamecode     the game's code, made from the package on the first start
//   PPSA58410/userdata/boot.cache   the explosion sprites the game draws on its first start
//   PPSA58410/music              the player's MP3, FLAC and WAV files for S4
//   PPSA58410/userdata/args.txt     optional, one extra setting per line, for testing.
//                                   scale=1, 2 or 3 draws at 720p, 1440p or 4K (the default)
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <ps5platform/klog.h>
#ifdef E4_ON_CONSOLE
#include <algorithm>
#include <ps5platform/exec.h>
#include "gamecode_build.h"
#include "progress_music.h"
#include "progress_screen.h"
// LLVM's unwinder. Its __register_frame takes a single entry, not a table as GCC's does.
extern "C" void __unw_add_dynamic_eh_frame_section(uintptr_t start);
struct dwarf_eh_bases {
  uintptr_t tbase, dbase, func;
};
extern "C" const void* _Unwind_Find_FDE(const void* pc, dwarf_eh_bases* bases);
#endif

#include <rex/app/title_app.h>

#include "e4_online.h"
#include "generated/default/e4_init.h"

extern "C" int sceSystemServiceLoadExec(const char* path, const char* const* argv);
extern "C" int sceKernelSendNotificationRequest(int, void*, size_t, int);
extern "C" int sceSystemServiceHideSplashScreen(void);

// spdlog looks for this in the C library, which gives a title only the locked one.
extern "C" size_t fwrite_unlocked(const void* data, size_t size, size_t count, FILE* file) {
  return fwrite(data, size, count, file);
}

namespace {

constexpr const char* kAppFolder = "/app0";

// /app0 takes no writes, so userdata is reached through the folder the title was installed from.
std::string MakeUserFolder() {
  for (const char* parent : {"/data/homebrew", "/mnt/usb0/homebrew", "/mnt/usb1/homebrew",
                             "/mnt/ext0/homebrew", "/mnt/ext1/homebrew"}) {
    const std::string folder = std::string(parent) + "/PPSA58410";
    if (access((folder + "/eboot.bin").c_str(), F_OK) != 0) {
      continue;
    }
    const std::string user = folder + "/userdata";
    mkdir(user.c_str(), 0777);
    const std::string probe = user + "/.write-test";
    if (FILE* file = std::fopen(probe.c_str(), "wb")) {
      std::fclose(file);
      unlink(probe.c_str());
      return user;
    }
    std::fprintf(stderr, "cannot write to %s\n", user.c_str());
  }
  return {};
}

[[noreturn]] void ExitTitle() {
  std::fflush(nullptr);
  usleep(300000);  // The klog thread writes its last lines.
  sceSystemServiceLoadExec("exit", nullptr);
  for (;;) {
    sleep(1);
  }
}

/** Leaves the newest logs of earlier starts, name_NNN.log, and deletes the ones before them. */
void TidyLogs(const std::string& folder, const std::string& name, size_t keep) {
  std::vector<std::pair<long, std::filesystem::path>> logs;
  std::error_code error;
  for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
    const std::string file = it->path().filename().string(), start = name + "_";
    if (!file.starts_with(start) || !file.ends_with(".log") || file.size() <= start.size() + 4) continue;
    const std::string number = file.substr(start.size(), file.size() - start.size() - 4);
    if (number.find_first_not_of("0123456789") == std::string::npos) logs.emplace_back(std::strtol(number.c_str(), nullptr, 10), it->path());
  }
  std::sort(logs.begin(), logs.end());
  for (size_t i = 0; i + keep < logs.size(); ++i) std::filesystem::remove(logs[i].second, error);
}

__attribute__((format(printf, 1, 2))) void Notify(const char* format, ...) {
  struct {
    char reserved[45];
    char message[3075];
  } request;
  std::memset(&request, 0, sizeof(request));
  va_list args;
  va_start(args, format);
  std::vsnprintf(request.message, sizeof(request.message), format, args);
  va_end(args);
  std::fprintf(stderr, "%s\n", request.message);
  sceKernelSendNotificationRequest(0, &request, sizeof(request), 0);
}

[[maybe_unused]] std::string FindPackage() {
  std::error_code error;
  for (std::filesystem::directory_iterator it(kAppFolder, error), end; !error && it != end;
       it.increment(error)) {
    if (!it->is_regular_file(error)) {
      continue;
    }
    std::ifstream file(it->path(), std::ios::binary);
    char magic[4] = {};
    file.read(magic, 4);
    if (!std::memcmp(magic, "LIVE", 4) || !std::memcmp(magic, "PIRS", 4) ||
        !std::memcmp(magic, "CON ", 4)) {
      return it->path().string();
    }
  }
  return {};
}

class E4App : public rex::app::TitleApp {
 public:
  E4App() : TitleApp("e4", GetRecompiledModule()) {}

 protected:
  rex::Result<void> OnTitleLaunch(rex::kernel::TitleRuntime& title) override {
    E4AchievementsStart(title);
    E4PresetStart(title);
    return TitleApp::OnTitleLaunch(title);
  }
  void OnTitleUnload(rex::kernel::TitleRuntime& title) override {
    E4AchievementsStop();
    TitleApp::OnTitleUnload(title);
  }
};

#ifdef E4_ON_CONSOLE
/** What the package's own licence table allows, for the engine's licence question. */
unsigned LicenceBits(const std::string& package) {
  std::ifstream file(package, std::ios::binary);
  unsigned char table[16 * 16] = {};
  file.seekg(0x22C);
  file.read(reinterpret_cast<char*>(table), sizeof(table));
  unsigned bits = 0;
  for (size_t i = 0; i < sizeof(table); i += 16) {
    if (std::any_of(table + i, table + i + 8, [](unsigned char c) { return c != 0; })) {
      bits |= unsigned{table[i + 8]} << 24 | unsigned{table[i + 9]} << 16 | unsigned{table[i + 10]} << 8 | table[i + 11];
    }
  }
  return bits;
}

/** userdata/first-start.txt: how making the code went. Written line by line, so that a crash leaves the last one. */
std::string g_code_log;
__attribute__((format(printf, 1, 2))) void CodeLog(const char* format, ...) {
  char text[1024];
  va_list args;
  va_start(args, format);
  std::vsnprintf(text, sizeof(text), format, args);
  va_end(args);
  std::fprintf(stderr, "game code: %s\n", text);
  if (FILE* file = std::fopen(g_code_log.c_str(), "ab")) {
    std::fprintf(file, "%s\n", text);
    std::fclose(file);
  }
}

struct Package {
  std::string path;
  uint64_t size = 0, whole = 0;  // whole: the size that its header gives, 0 for a file that is no package
  bool ours = false;
};
/** The best candidate next to eboot.bin: our game before others, then the larger. */
Package LookForPackage(const std::string& folder) {
  Package best;
  std::error_code error;
  for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
    std::error_code ignored;
    if (!it->is_regular_file(ignored)) continue;
    std::ifstream file(it->path(), std::ios::binary);
    unsigned char h[0x364] = {};
    file.read(reinterpret_cast<char*>(h), sizeof(h));
    if (file.gcount() < 4 || (std::memcmp(h, "LIVE", 4) && std::memcmp(h, "PIRS", 4) && std::memcmp(h, "CON ", 4))) continue;
    const auto number = [&h](size_t at, int bytes) {
      uint64_t value = 0;
      for (int i = 0; i < bytes; ++i) value = value << 8 | h[at + static_cast<size_t>(i)];
      return value;
    };
    Package found{it->path().string(), it->file_size(ignored), 0, false};
    if (file.gcount() == sizeof(h)) {
      found.whole = ((number(0x340, 4) + 0xFFF) & ~uint64_t{0xFFF}) + number(0x34C, 8);
      found.ours = number(0x360, 4) == 0x58410872;
    }
    if (best.path.empty() || (found.ours && !best.ours) || (found.ours == best.ours && found.size > best.size)) best = found;
  }
  return best;
}

/** Returns when a whole package of the game is there. Until then a screen says what to do, and shows the copying. */
std::string WaitForPackage(const std::string& user, bool& screen) {
  // The folder itself, since /app0 may not show a file that comes later
  const std::string folder = user.substr(0, user.rfind('/'));
  for (;; usleep(500'000)) {
    const Package package = LookForPackage(folder);
    if (package.ours && package.whole && package.size >= package.whole) return package.path;
    // A header that has not arrived in full says nothing yet.
    const bool wrong = package.whole && !package.ours;
    const bool copying = package.ours && package.whole;
    if (copying) e4::SetProgress(package.size, package.whole);
    e4::SetScreen(copying ? e4::Screen::kCopy : wrong ? e4::Screen::kWrong : e4::Screen::kWait);
    if (!screen && !(screen = e4::OpenProgress())) {
      Notify("Put your Every Extend Extra Extreme package next to eboot.bin, then start this again.");
      ExitTitle();
    }
  }
}

/** Makes the game's code from the package on the first start, and links it into the app. */
std::string PrepareGameCode(const std::string& package, const std::string& user, bool screen) {
  const std::filesystem::path folder = user + "/gamecode";
  const std::string id = e4::GameCodeId(package);
  std::vector<e4::GameObject> objects;
  timespec start = {}, now = {};
  clock_gettime(CLOCK_MONOTONIC, &start);
  g_code_log = user + "/first-start.txt";
  if (!e4::LoadGameCode(folder, id, objects)) {
    unlink(g_code_log.c_str());
    CodeLog("making %s from %s", id.c_str(), package.c_str());
    // With notifications in its place when the display cannot be used
    e4::SetProgress(0, 0);
    e4::SetScreen(e4::Screen::kMake);
    screen = screen || e4::OpenProgress();
    if (!screen) Notify("First start: making the game's code from your package. This takes a few minutes. Leave the game open.");
    size_t told = 0;
    const std::string why = e4::BuildGameCode(package, folder, id, 12, [&](size_t done, size_t total) {
      clock_gettime(CLOCK_MONOTONIC, &now);
      if (done % 8 == 0) CodeLog("%zu of %zu after %ld s", done, total, static_cast<long>(now.tv_sec - start.tv_sec));
      e4::SetProgress(done, total);
      if (total && !screen) e4::SetMusicLoop(done * 100 / total / 15);  // else the bar does it
      const size_t quarter = screen ? 0 : total ? done * 4 / total : 0;
      if (quarter > told && quarter < 4) {
        told = quarter;
        Notify("Making the game's code: %zu%%", quarter * 25);
      }
    }, [](e4::StageLoops loops) { e4::PlayMusic(std::move(loops)); });
    e4::StopMusic();  // fades out under the full bar
    e4::CloseProgress();
    if (!why.empty()) return why;
    if (!e4::LoadGameCode(folder, id, objects)) return "the finished code cannot be read back";
  } else {
    e4::CloseProgress();
  }
  static ps5_exec_region region;
  static e4::GameImage image;
  const std::string why = e4::LinkGame(objects, [](size_t size) -> uint8_t* {
    // Near the app: the code calls into it tens of thousands of times.
    const ps5_exec_request request = {size, 0, reinterpret_cast<uintptr_t>(&LicenceBits), PS5_EXEC_NEAR};
    const int result = ps5_exec_alloc(&request, &region);
    if (result != 0) std::fprintf(stderr, "game code memory: 0x%08X\n", static_cast<unsigned>(result));
    return result == 0 ? static_cast<uint8_t*>(region.write_view) : nullptr;
  }, image);
  if (!why.empty()) return why;
  // The engine ends a game thread with an exception, which goes through the game's code.
  __unw_add_dynamic_eh_frame_section(reinterpret_cast<uintptr_t>(image.unwind));
  size_t found = 0;
  constexpr size_t kProbes = 64;
  for (size_t i = 0; i < kProbes; ++i) {
    dwarf_eh_bases bases = {};
    found += _Unwind_Find_FDE(image.base + image.code_size / kProbes * i + 1, &bases) != nullptr;
  }
  std::fprintf(stderr, "unwind tables: %zu of %zu places found\n", found, kProbes);
  if (found < kProbes / 2) return "the game's code cannot be unwound";
  clock_gettime(CLOCK_MONOTONIC, &now);
  std::fprintf(stderr, "game code: %zu MB at %p, ready after %ld s\n", image.size >> 20, static_cast<void*>(image.base), static_cast<long>(now.tv_sec - start.tv_sec));
  return {};
}
#endif

int Entry(const rex::CLIArgList& args) {
  E4App app;
  if (app.Init(args) && app.LaunchTitle()) {
    app.Run();
  }
  return app.Shutdown();
}

}  // namespace

int main() {
  sceKernelDebugOutText(0, "e4: PPSA58410 startup\n");
  ps5_klog_capture_stderr("e4: ");
  sceSystemServiceHideSplashScreen();
  timespec step = {};
  clock_getres(CLOCK_MONOTONIC, &step);
  char step_text[24];
  std::snprintf(step_text, sizeof(step_text), "%ld", static_cast<long>(step.tv_nsec));
  setenv("E4_CLOCK_STEP", step_text, 1);  // logged with the frame rate
#ifndef E4_ON_CONSOLE
  const std::string package = FindPackage();
  if (package.empty()) {
    Notify("Put your Every Extend Extra Extreme package next to eboot.bin, then start this again.");
    ExitTitle();
  }
#endif
  const std::string user = MakeUserFolder();
  if (user.empty()) {
    Notify("Cannot write to the PPSA58410 folder. Install it in a homebrew folder and start this again.");
    ExitTitle();
  }
  std::fprintf(stderr, "user data: %s\n", user.c_str());
#ifdef E4_ON_CONSOLE
  bool screen = false;
  const std::string package = WaitForPackage(user, screen);
#endif
  std::fprintf(stderr, "game package: %s\n", package.c_str());
#ifdef E4_ON_CONSOLE
  std::string why;
  try {
    why = PrepareGameCode(package, user, screen);
  } catch (const std::exception& e) {
    why = e.what();
  }
  if (!why.empty()) {
    CodeLog("%s", why.c_str());
    Notify("The game's code could not be made: %.200s", why.c_str());
    ExitTitle();
  }
  const std::string licence = "--kernel.license_mask=" + std::to_string(LicenceBits(package));
#endif
  // The driver's own cache would go in /app0, which takes no writes.
  setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
  std::vector<std::string> arguments = {
      "e4",
      "--app.root=" + user,
      "--title.game_root=" + package,
#ifdef E4_ON_CONSOLE
      licence,
#elif defined(E4_PRIVATE_BUILD)
      "--kernel.license_mask=1",
#endif
  };
  // Shaders declare exports of up to 16 MB and write little of that. Copied back to the title's memory from an older frame,
  // the rest can wipe newer data.
  arguments.push_back("--gpu.xenos.readback_memexport=false");
  int scale = 3;
  bool online = true, answered = false;  // answered: args.txt says whether online features are wanted
  bool log = false;
  std::ifstream extra(user + "/args.txt");
  for (std::string line; std::getline(extra, line);) {
    if (line.starts_with("--")) {
      arguments.push_back(line.substr(0, line.find_last_not_of("\r ") + 1));
    } else if (line.starts_with("scale=") && line.size() > 6 && line[6] >= '1' && line[6] <= '3') {
      scale = line[6] - '0';
    } else if (line.starts_with("rumble=")) {
      setenv("E4_RUMBLE", line.c_str() + 7, 1);  // percent, 0 is off
    } else if (line.starts_with("name=")) {  // on the leaderboards, in place of the profile's
      const size_t end = line.find_last_not_of("\r ");
      if (end > 4 && end != std::string::npos) setenv("E4_PLAYER_NAME", line.substr(5, end - 4).c_str(), 1);
    } else if (line.starts_with("online=")) {
      answered = true;
      online = !line.starts_with("online=0");  // 0: no leaderboards, and the profile name stays on the console
    } else if (line.starts_with("server_name=")) {
      setenv("E4_SERVER_TITLE", line.substr(12, line.find_last_not_of("\r ") - 11).c_str(), 1);
    } else if (line.starts_with("log=1")) {
      log = true;
    } else if (line.starts_with("server=https://")) {  // another server than the one the app was built for
      setenv("E4_SERVER", line.substr(7, line.find_last_not_of("\r ") - 6).c_str(), 1);
    }
  }
  setenv("E4_ARGS_FILE", (user + "/args.txt").c_str(), 1);  // for the switch in Help & Options, Network
  if (online) {
    setenv("E4_ONLINE_FOLDER", user.c_str(), 1);
    if (!answered) setenv("E4_ONLINE_ASK", "1", 1);  // the title asks before anything is sent
  }
  // The player's songs for S4. The folder itself, since /app0 may not show a file that comes later.
  const std::string music = user.substr(0, user.rfind('/')) + "/music";
  mkdir(music.c_str(), 0777);
  setenv("E4_MUSIC_FOLDER", music.c_str(), 1);
  setenv("E4_MUSIC_CACHE", (user + "/music.txt").c_str(), 1);
  // Few lines and few files by default. log=1 is for finding a fault.
  if (log) {
    setenv("E4_FPS", "1", 0);
    arguments.insert(arguments.begin() + 1, "--log.level=info");
  } else {
    arguments.insert(arguments.begin() + 1, "--log.level=warn");
  }
  TidyLogs(user + "/logs", "e4", log ? 9 : 2);  // and the one of this start
  arguments.push_back("--gpu.resolution_scale_x=" + std::to_string(scale));
  arguments.push_back("--gpu.resolution_scale_y=" + std::to_string(scale));
  if (scale == 1) {
    // The cache holds 720p sprites. The larger scales draw their own at every start.
    setenv("E4_BOOT_CACHE", (user + "/boot.cache").c_str(), 0);
  }
  std::vector<char*> argv;
  for (std::string& argument : arguments) {
    argv.push_back(argument.data());
  }
  argv.push_back(nullptr);
  const int code = rex::app::detail::RunGuarded([&] {
    return rex::app::detail::RunEntry(
        &Entry, rex::CLIArgList::Parse(static_cast<int>(argv.size()) - 1, argv.data()));
  });
  if (code != 0) {
    Notify("Every Extend Extra Extreme stopped with code %d. See userdata/logs.", code);
  }
  ExitTitle();
}
