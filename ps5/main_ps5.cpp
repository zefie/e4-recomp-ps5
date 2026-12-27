// PS5 title entry. The player's own game package goes next to eboot.bin under any name. It is read in place.
//   PPSA58410/<package>             the LIVE, PIRS or CON package
//   PPSA58410/userdata/logs         one log per start
//   PPSA58410/userdata/user         saves and shader caches
//   PPSA58410/userdata/boot.cache   the explosion sprites the game draws on its first start
//   PPSA58410/userdata/args.txt     optional, one extra setting per line, for testing.
//                                   scale=1, 2 or 3 draws at 720p, 1440p or 4K (the default)
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <ps5platform/klog.h>

#include <rex/app/title_app.h>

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

std::string FindPackage() {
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
};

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
  const std::string package = FindPackage();
  if (package.empty()) {
    Notify("Put your Every Extend Extra Extreme package next to eboot.bin, then start this again.");
    ExitTitle();
  }
  std::fprintf(stderr, "game package: %s\n", package.c_str());
  const std::string user = MakeUserFolder();
  if (user.empty()) {
    Notify("Cannot write to the PPSA58410 folder. Install it in a homebrew folder and start this again.");
    ExitTitle();
  }
  std::fprintf(stderr, "user data: %s\n", user.c_str());
  setenv("E4_FPS", "1", 0);
  // The driver's own cache would go in /app0, which takes no writes.
  setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
  std::vector<std::string> arguments = {
      "e4",
      "--app.root=" + user,
      "--title.game_root=" + package,
#ifdef E4_PRIVATE_BUILD
      "--kernel.license_mask=1",
#endif
  };
  int scale = 3;
  bool online = true;
  std::ifstream extra(user + "/args.txt");
  for (std::string line; std::getline(extra, line);) {
    if (line.starts_with("--")) {
      arguments.push_back(line.substr(0, line.find_last_not_of("\r ") + 1));
    } else if (line.starts_with("scale=") && line.size() > 6 && line[6] >= '1' && line[6] <= '3') {
      scale = line[6] - '0';
    } else if (line.starts_with("rumble=")) {
      setenv("E4_RUMBLE", line.c_str() + 7, 1);  // percent, 0 is off
    } else if (line.starts_with("online=0")) {
      online = false;  // no leaderboards, and the profile name stays on the console
    }
  }
  if (online) {
    setenv("E4_ONLINE_FOLDER", user.c_str(), 1);
  }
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
