#include "progress_music.h"

#include <pthread.h>

#include <algorithm>
#include <atomic>
#include <cstdio>

extern "C" {
int sceAudioOutInit(void);
int sceAudioOutOpen(int user, int type, int index, unsigned frames, unsigned rate, unsigned format);
int sceAudioOutOutput(int port, const void* pcm);
int sceAudioOutClose(int port);
}

namespace e4 {

namespace {

constexpr size_t kGrain = 1024;  // long enough to stay fed while every core compiles
constexpr int kFull = 48000;     // one second of fading

std::vector<int16_t> g_loop;
std::atomic<bool> g_stop;
int g_port = -1;
pthread_t g_thread;

void* Play(void*) {
  alignas(64) int16_t pcm[kGrain * 2];
  size_t at = 0;
  for (int level = 0;;) {
    for (size_t i = 0; i < kGrain; ++i) {
      level = std::clamp(level + (g_stop ? -2 : 1), 0, kFull);
      for (size_t c = 0; c < 2; ++c) pcm[i * 2 + c] = static_cast<int16_t>(int64_t{g_loop[at + c]} * level / kFull * 7 / 10);
      at = (at + 2) % g_loop.size();
    }
    if (sceAudioOutOutput(g_port, pcm) < 0 || (g_stop && level == 0)) return nullptr;
  }
}

}  // namespace

void PlayMusic(std::vector<int16_t> loop) {
  if (g_port >= 0 || loop.size() < kGrain * 2) return;
  g_loop = std::move(loop);
  sceAudioOutInit();  // fails when it is already done
  g_port = sceAudioOutOpen(0xFF, 0, 0, kGrain, 48000, 1);
  g_stop = false;
  if (g_port >= 0 && pthread_create(&g_thread, nullptr, Play, nullptr) == 0) return;
  std::fprintf(stderr, "first start music: 0x%08X\n", static_cast<unsigned>(g_port));
  if (g_port >= 0) sceAudioOutClose(g_port);
  g_port = -1;
}

void StopMusic() {
  if (g_port < 0) return;
  g_stop = true;
  pthread_join(g_thread, nullptr);
  sceAudioOutOutput(g_port, nullptr);  // waits for the last of it
  sceAudioOutClose(g_port);
  g_port = -1;
  g_loop = {};
}

}  // namespace e4
