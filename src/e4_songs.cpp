// The player's own songs for S4: MP3, FLAC and WAV files in the music folder. A worker decodes them and finds their
// tempo, which is kept in userdata/music.txt. A tempo in the file's name, like "[128]" or "128 bpm", counts more.
#include "e4_songs.h"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <span>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <numbers>
#include <thread>

#include <rex/logging/log_category.h>

#include "e4_tempo.h"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_OGG
#include "dr_flac.h"
#define DR_MP3_IMPLEMENTATION
#include "dr_mp3.h"
#define DR_WAV_IMPLEMENTATION
#include "dr_wav.h"
#pragma clang diagnostic pop

namespace {

constexpr u32 kRate = 44100;
constexpr double kLongest = 314, kFade = 4;  // the recording these play in place of is not longer
constexpr const char* kCacheHead = "# size, seconds, tempo, first beat, volume, file";
constexpr const char* kThirdPreset = "new-genesis-remaster.flac";

struct Known {
  u64 size = 0;
  double seconds = 0, bpm = 0, first_beat = 0, gain = 1;
};

std::mutex g_mutex;
std::condition_variable g_wake;
std::vector<E4Song> g_songs, g_presets;
std::map<std::string, Known> g_known;
std::string g_wanted;
std::shared_ptr<E4Sound> g_done;
std::atomic<bool> g_newer{false};  // another song is wanted than the one being worked on
bool g_busy = false, g_running = false;

std::string Folder() {
  const char* const path = std::getenv("E4_MUSIC_FOLDER");
  return path ? path : "";
}
std::string CacheFile() {
  const char* const path = std::getenv("E4_MUSIC_CACHE");
  return path ? path : "";
}
std::string Ending(const std::string& file) {
  const size_t dot = file.rfind('.');
  std::string end = dot == std::string::npos ? "" : file.substr(dot + 1);
  for (char& c : end) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return end;
}

/** The game's fonts have Latin letters only. Others become question marks. */
std::u16string FromUtf8(std::string_view text) {
  std::u16string out;
  for (size_t i = 0; i < text.size();) {
    const auto c = static_cast<unsigned char>(text[i++]);
    u32 code = c;
    const int more = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
    if (more) code = c & (0x3Fu >> more);
    for (int k = 0; k < more && i < text.size(); ++k) code = code << 6 | (static_cast<unsigned char>(text[i++]) & 0x3Fu);
    if (code == 0x2019 || code == 0x2018) code = '\'';
    if (code == 0x2013 || code == 0x2014) code = '-';
    if (code >= 32) out += code < 0x100 ? static_cast<char16_t>(code) : u'?';
  }
  return out;
}
bool Readable(const std::u16string& text) {
  return !text.empty() && static_cast<size_t>(std::ranges::count(text, u'?')) * 3 <= text.size();
}

/** Text of an ID3 frame, whose first byte is the encoding. */
std::u16string FromId3(std::span<const u8> data) {
  if (data.empty()) return {};
  const u8 encoding = data[0];
  data = data.subspan(1);
  if (encoding == 3) return FromUtf8({reinterpret_cast<const char*>(data.data()), strnlen(reinterpret_cast<const char*>(data.data()), data.size())});
  std::u16string out;
  if (encoding == 0) {
    for (const u8 c : data) {
      if (!c) break;
      if (c >= 32) out += c;
    }
    return out;
  }
  bool big = encoding == 2;
  for (size_t i = 0; i + 1 < data.size(); i += 2) {
    const u32 c = big ? u32{data[i]} << 8 | data[i + 1] : u32{data[i + 1]} << 8 | data[i];
    if (i == 0 && (c == 0xFEFF || c == 0xFFFE)) {
      big ^= c == 0xFFFE;
      continue;
    }
    if (!c) break;
    if (c >= 32) out += c < 0x100 ? static_cast<char16_t>(c) : c == 0x2019 ? u'\'' : u'?';
  }
  return out;
}
void ReadId3(const std::string& path, E4Song& song) {
  std::FILE* const f = std::fopen(path.c_str(), "rb");
  if (!f) return;
  u8 h[10];
  if (std::fread(h, 1, 10, f) == 10 && !std::memcmp(h, "ID3", 3) && (h[3] == 3 || h[3] == 4)) {
    const auto seven = [](const u8* p) { return (p[0] & 127u) << 21 | (p[1] & 127u) << 14 | (p[2] & 127u) << 7 | (p[3] & 127u); };
    std::vector<u8> tag(std::min<size_t>(seven(h + 6), 1u << 20));
    tag.resize(std::fread(tag.data(), 1, tag.size(), f));
    for (size_t at = 0; at + 10 <= tag.size() && tag[at];) {
      const u8* const p = tag.data() + at;
      const size_t size = h[3] == 4 ? seven(p + 4) : size_t{p[4]} << 24 | size_t{p[5]} << 16 | size_t{p[6]} << 8 | p[7];
      if (size > tag.size() - at - 10) break;
      const std::span<const u8> data(p + 10, size);
      if (!std::memcmp(p, "TIT2", 4)) song.title = FromId3(data);
      if (!std::memcmp(p, "TPE1", 4)) song.artist = FromId3(data);
      at += 10 + size;
    }
  }
  std::fclose(f);
}
void OnFlacData(void* to, drflac_metadata* data) {
  if (data->type != DRFLAC_METADATA_BLOCK_TYPE_VORBIS_COMMENT) return;
  E4Song& song = *static_cast<E4Song*>(to);
  drflac_vorbis_comment_iterator it;
  drflac_init_vorbis_comment_iterator(&it, data->data.vorbis_comment.commentCount, data->data.vorbis_comment.pComments);
  drflac_uint32 length;
  while (const char* text = drflac_next_vorbis_comment(&it, &length)) {
    if (length > 6 && !strncasecmp(text, "TITLE=", 6)) song.title = FromUtf8({text + 6, length - 6});
    if (length > 7 && !strncasecmp(text, "ARTIST=", 7)) song.artist = FromUtf8({text + 7, length - 7});
  }
}

/** "[128]", "[128.5 bpm]", "128bpm". @param from, to where it is in the text. */
double TempoInName(const std::string& file, size_t* from = nullptr, size_t* to = nullptr) {
  for (size_t i = 0; i < file.size(); ++i) {
    if (!std::isdigit(static_cast<unsigned char>(file[i])) || (i && (std::isdigit(static_cast<unsigned char>(file[i - 1])) || file[i - 1] == '.'))) continue;
    char* end;
    const double value = std::strtod(file.c_str() + i, &end);
    const bool bracket = i && file[i - 1] == '[';
    while (*end == ' ') ++end;
    const bool unit = !strncasecmp(end, "bpm", 3);
    if (unit) end += 3;
    if (!unit && !(bracket && *end == ']')) continue;
    if (value < 40 || value > 260) continue;
    if (bracket && *end == ']') ++end, --i;
    if (from) *from = i;
    if (to) *to = static_cast<size_t>(end - file.c_str());
    return value;
  }
  return 0;
}

void Names(const std::string& folder, E4Song& song) {
  const std::string path = folder + "/" + song.file, end = Ending(song.file);
  if (end == "mp3") ReadId3(path, song);
  if (end == "flac") {
    if (drflac* const flac = drflac_open_file_with_metadata(path.c_str(), OnFlacData, &song, nullptr)) drflac_close(flac);
  }
  if (!Readable(song.title)) {  // "Artist - Title.mp3"
    std::string name = song.file.substr(0, song.file.rfind('.'));
    size_t from = 0, to = 0;
    if (TempoInName(name, &from, &to) > 0 && to - from < name.size()) name.erase(from, to - from);
    while (!name.empty() && name.back() == ' ') name.pop_back();
    const size_t dash = name.find(" - ");
    song.title = FromUtf8(dash == std::string::npos ? name : name.substr(dash + 3));
    if (!Readable(song.artist)) song.artist = dash == std::string::npos ? u"" : FromUtf8(name.substr(0, dash));
  }
  if (!Readable(song.artist)) song.artist = u"-";
}

void ReadCache() {
  g_known.clear();
  std::FILE* const f = std::fopen(CacheFile().c_str(), "r");
  if (!f) return;
  char line[1024];
  const bool current = std::fgets(line, sizeof(line), f) && !std::strncmp(line, kCacheHead, std::strlen(kCacheHead));
  while (current && std::fgets(line, sizeof(line), f)) {
    Known known;
    unsigned long long size;
    int at = 0;
    if (std::sscanf(line, "%llu %lf %lf %lf %lf %n", &size, &known.seconds, &known.bpm, &known.first_beat, &known.gain, &at) != 5 || !at) continue;
    known.size = size;
    std::string name = line + at;
    while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) name.pop_back();
    if (known.seconds > 0 && known.bpm >= 40 && known.bpm <= 260 && known.first_beat >= 0 && known.first_beat < 10 && known.gain > 0 && known.gain <= 1) g_known[name] = known;
  }
  std::fclose(f);
}
void WriteCache() {
  const std::string path = CacheFile();
  if (path.empty()) return;
  std::FILE* const f = std::fopen((path + ".new").c_str(), "w");
  if (!f) return;
  bool good = std::fprintf(f, "%s\n", kCacheHead) > 0;
  for (const auto& [name, k] : g_known) good &= std::fprintf(f, "%llu %.3f %.4f %.4f %.4f %s\n", static_cast<unsigned long long>(k.size), k.seconds, k.bpm, k.first_beat, k.gain, name.c_str()) > 0;
  good &= std::fclose(f) == 0;
  if (good) std::rename((path + ".new").c_str(), path.c_str());
}

/** Turns samples of any rate and number of channels into stereo at 44100 Hz, part by part. */
class Converter {
 public:
  Converter(u32 channels, u32 rate) : channels_(channels), rate_(rate) {
    // A windowed sinc, in steps of 1/256 sample.
    const double cut = std::min(1., static_cast<double>(kRate) / rate) * .95;
    for (int s = 0; rate != kRate && s <= kSteps; ++s) {
      double sum = 0;
      const size_t row = table_.size();
      for (int k = 0; k < kHalf * 2; ++k) {
        const double x = k - kHalf + 1 - static_cast<double>(s) / kSteps, a = std::numbers::pi * x * cut;
        const double window = .5 + .5 * std::cos(std::numbers::pi * std::clamp(x / kHalf, -1., 1.));
        table_.push_back(static_cast<float>((std::abs(a) < 1e-9 ? 1 : std::sin(a) / a) * window));
        sum += table_.back();
      }
      for (size_t i = row; i < table_.size(); ++i) table_[i] /= static_cast<float>(sum);
    }
  }
  /** @param last nothing follows. @return what can be told so far, valid until the next call. */
  std::span<const i16> Add(std::span<const i16> in, bool last) {
    out_.clear();
    const size_t frames = in.size() / channels_;
    for (size_t i = 0; i < frames; ++i) {
      for (u32 side = 0; side < 2; ++side) (rate_ == kRate ? out_ : in_).push_back(in[i * channels_ + (channels_ > 1 ? side : 0)]);
    }
    if (rate_ == kRate) return out_;
    const i64 end = first_ + static_cast<i64>(in_.size() / 2);
    for (;; ++next_) {
      const double at = static_cast<double>(next_) * rate_ / kRate;
      const auto whole = static_cast<i64>(at);
      if (whole >= end || (!last && whole + kHalf >= end)) break;
      const float* const row = table_.data() + static_cast<size_t>(std::lround((at - static_cast<double>(whole)) * kSteps)) * kHalf * 2;
      for (u32 side = 0; side < 2; ++side) {
        float sum = 0;
        for (int k = 0; k < kHalf * 2; ++k) {
          const i64 from = whole + k - kHalf + 1 - first_;
          if (from >= 0 && from < end - first_) sum += row[k] * static_cast<float>(in_[static_cast<size_t>(from) * 2 + side]);
        }
        out_.push_back(static_cast<i16>(std::clamp(std::lround(sum), -32768l, 32767l)));
      }
    }
    // Only a few samples from before are needed again.
    const i64 keep = static_cast<i64>(static_cast<double>(next_) * rate_ / kRate) - kHalf;
    if (keep > first_) {
      in_.erase(in_.begin(), in_.begin() + static_cast<std::ptrdiff_t>(std::min<i64>(keep - first_, end - first_) * 2));
      first_ = std::min(keep, end);
    }
    return out_;
  }

 private:
  static constexpr int kHalf = 12, kSteps = 256;
  u32 channels_, rate_;
  std::vector<float> table_;
  std::vector<i16> in_, out_;
  i64 first_ = 0, next_ = 0;  // the frame in_ begins with, and the next one of the result
};

/** Decodes a file and hands its sound over in parts, stereo at 44100 Hz, until the function returns false. */
void Decode(const std::string& path, const std::function<bool(std::span<const i16>)>& take) {
  const auto read = [&](u32 channels, u32 rate, auto next) {
    if (channels < 1 || channels > 8 || rate < 8000 || rate > 192000) return;
    constexpr size_t kPart = 1u << 15;
    Converter converter(channels, rate);
    std::vector<i16> part(kPart * channels);
    for (bool more = true; more;) {
      const size_t got = static_cast<size_t>(next(kPart, part.data()));
      more = got == kPart;
      if (!take(converter.Add(std::span<const i16>(part).first(got * channels), !more))) return;
    }
  };
  const std::string end = Ending(path);
  if (end == "mp3") {
    auto mp3 = std::make_unique<drmp3>();
    if (!drmp3_init_file(mp3.get(), path.c_str(), nullptr)) return;
    read(mp3->channels, mp3->sampleRate, [&](u64 n, i16* to) { return drmp3_read_pcm_frames_s16(mp3.get(), n, to); });
    drmp3_uninit(mp3.get());
  } else if (end == "flac") {
    drflac* const flac = drflac_open_file(path.c_str(), nullptr);
    if (!flac) return;
    read(flac->channels, flac->sampleRate, [&](u64 n, i16* to) { return drflac_read_pcm_frames_s16(flac, n, to); });
    drflac_close(flac);
  } else if (end == "wav") {
    drwav wav;
    if (!drwav_init_file(&wav, path.c_str(), nullptr)) return;
    read(wav.channels, wav.sampleRate, [&](u64 n, i16* to) { return drwav_read_pcm_frames_s16(&wav, n, to); });
    drwav_uninit(&wav);
  }
}

constexpr size_t kLongestSamples = static_cast<size_t>(kLongest * kRate) * 2, kFadeSamples = static_cast<size_t>(kFade * kRate) * 2;

/**
 * Plays a song whose length, tempo and volume are known: its beginning is handed over at once, and the rest is filled
 * in while it plays. Stops when another song is wanted.
 */
void Stream(const std::string& path, E4Song song, double gain) {
  const auto sound = std::make_shared<E4Sound>();
  sound->pcm.resize(static_cast<size_t>(std::lround(song.seconds * kRate)) * 2);
  sound->song = std::move(song);
  const size_t size = sound->pcm.size(), begin = std::min(size, size_t{kRate} * 2 * 2);  // two seconds
  const bool cut = size + 2 >= kLongestSamples;
  size_t have = 0;
  bool told = false;
  const auto tell = [&] {
    if (told) return;
    told = true;
    std::lock_guard lock(g_mutex);
    if (g_wanted.empty()) g_done = sound;
  };
  Decode(path, [&](std::span<const i16> part) {
    for (size_t i = 0; i < part.size() && have < size; ++i, ++have) {
      const double fade = cut && size - have < kFadeSamples ? static_cast<double>(size - have) / static_cast<double>(kFadeSamples) : 1;
      sound->pcm[have] = static_cast<i16>(part[i] * gain * fade);
    }
    if (have >= begin) tell();
    return have < size && !g_newer;
  });
  if (have > 0) tell();
}

/**
 * Decodes a whole song and finds its length, tempo and volume. False when another song is wanted first.
 * @param sound plays meanwhile, with a volume that suits most music. May be null.
 */
bool Learn(const std::string& path, const std::string& file, Known& known, const std::shared_ptr<E4Sound>& sound) {
  constexpr double kUsualGain = .7;
  std::vector<i16> pcm;
  size_t have = 0;
  bool told = !sound;
  Decode(path, [&](std::span<const i16> part) {
    pcm.insert(pcm.end(), part.begin(), part.end());
    for (size_t i = 0; sound && i < part.size() && have < kLongestSamples; ++i, ++have) sound->pcm[have] = static_cast<i16>(part[i] * kUsualGain);
    if (!told && have >= size_t{kRate} * 2 * 2) {
      told = true;
      std::lock_guard lock(g_mutex);
      if (g_wanted.empty()) g_done = sound;
    }
    return pcm.size() < kLongestSamples && !g_newer;
  });
  if (g_newer) return false;
  if (pcm.size() >= kLongestSamples) {
    pcm.resize(kLongestSamples);
    for (size_t i = 0; sound && i < kFadeSamples; ++i) {
      i16& value = sound->pcm[kLongestSamples - 1 - i];
      value = static_cast<i16>(static_cast<double>(value) * static_cast<double>(i) / static_cast<double>(kFadeSamples));
    }
  }
  known.seconds = static_cast<double>(pcm.size() / 2) / kRate;
  if (known.seconds < 10) return true;
  // New music is mastered far louder than the game's.
  constexpr double kLoudest = 5200;
  double sum = 0;
  for (const i16 value : pcm) sum += static_cast<double>(value) * value;
  known.gain = std::min(1., kLoudest / std::max(1., std::sqrt(sum / static_cast<double>(pcm.size()))));
  const double named = TempoInName(file);
  const E4Tempo tempo = E4FindTempo(pcm, named);
  known.bpm = tempo.bpm;
  known.first_beat = tempo.first_beat;
  REXLOG_INFO("own music: {:.2f} BPM{}, first beat at {:.3f}, {:.0f} s", known.bpm, named > 0 ? " from the name" : tempo.found ? "" : ", not sure", known.first_beat, known.seconds);
  return true;
}

void Work() {
  std::unique_lock lock(g_mutex);
  for (;;) {
    std::string file;
    bool wanted = false;
    g_wake.wait(lock, [&] {
      wanted = !g_wanted.empty();
      file = g_wanted;
      for (size_t i = 0; !wanted && g_busy && file.empty() && i < g_songs.size(); ++i) {
        if (g_songs[i].seconds == 0 && !g_songs[i].bad) file = g_songs[i].file;
      }
      return !file.empty();
    });
    g_wanted.clear();
    g_newer = false;
    const std::string path = Folder() + "/" + file;
    if (const auto preset = std::ranges::find(g_presets, file, &E4Song::file); preset != g_presets.end()) {
      const E4Song song = *preset;
      lock.unlock();
      Stream(path, song, song.gain);
      lock.lock();
      continue;
    }
    auto song = std::ranges::find(g_songs, file, &E4Song::file);
    if (song == g_songs.end()) continue;
    if (song->seconds == 0) {
      Known known;
      known.size = song->size;
      std::shared_ptr<E4Sound> sound;
      if (wanted) {
        sound = std::make_shared<E4Sound>();
        sound->song = *song;
        sound->known = false;
      }
      lock.unlock();
      if (sound) sound->pcm.resize(kLongestSamples);
      const bool done = Learn(path, file, known, sound);
      lock.lock();
      if (!done) continue;
      song = std::ranges::find(g_songs, file, &E4Song::file);
      if (song == g_songs.end()) continue;
      song->bad = known.seconds < 10;
      if (song->bad) continue;
      song->seconds = known.seconds;
      song->bpm = known.bpm;
      song->first_beat = known.first_beat;
      song->gain = known.gain;
      g_known[file] = known;
      WriteCache();
      if (sound) {
        sound->song = *song;
        sound->known.store(true, std::memory_order_release);
        continue;
      }
    }
    if (!wanted || !g_wanted.empty()) continue;
    const E4Song ready = *song;
    lock.unlock();
    Stream(path, ready, ready.gain);
    lock.lock();
  }
}

}  // namespace

namespace {
/** Starts the worker, when it has something to do. Call it locked. */
void Run() {
  if (g_running || (g_songs.empty() && g_presets.empty())) return;
  g_running = true;
  std::thread(Work).detach();
}
}  // namespace

void E4SongsPresets(std::vector<E4Song> songs) {
  const std::string folder = Folder();
  std::erase_if(songs, [&](const E4Song& song) { return folder.empty() || access((folder + "/" + song.file).c_str(), R_OK) != 0; });
  std::lock_guard lock(g_mutex);
  g_presets = std::move(songs);
  Run();
}
std::vector<E4Song> E4Presets() {
  std::lock_guard lock(g_mutex);
  return g_presets;
}

void E4SongsScan() {
  const std::string folder = Folder();
  std::vector<E4Song> songs;
  if (DIR* const dir = folder.empty() ? nullptr : opendir(folder.c_str())) {
    while (const dirent* const entry = readdir(dir)) {
      E4Song song;
      song.file = entry->d_name;
      const std::string end = Ending(song.file);
      struct stat info {};
      if (song.file[0] == '.' || song.file == kThirdPreset || (end != "mp3" && end != "flac" && end != "wav")) continue;
      if (stat((folder + "/" + song.file).c_str(), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size == 0) continue;
      song.size = static_cast<u64>(info.st_size);
      songs.push_back(std::move(song));
      if (songs.size() == 500) break;
    }
    closedir(dir);
  }
  std::ranges::sort(songs, [](const E4Song& a, const E4Song& b) { return strcasecmp(a.file.c_str(), b.file.c_str()) < 0; });
  std::lock_guard lock(g_mutex);
  static bool read = false;
  if (!read) ReadCache();
  read = true;
  for (E4Song& song : songs) {
    const auto old = std::ranges::find(g_songs, song.file, &E4Song::file);
    if (old != g_songs.end() && old->size == song.size) {
      song = *old;
      continue;
    }
    Names(folder, song);
    const auto known = g_known.find(song.file);
    const double named = TempoInName(song.file);
    if (known == g_known.end() || known->second.size != song.size || (named > 0 && std::abs(named - known->second.bpm) > .001)) continue;
    song.seconds = known->second.seconds;
    song.bpm = known->second.bpm;
    song.first_beat = known->second.first_beat;
    song.gain = known->second.gain;
  }
  g_songs = std::move(songs);
  Run();
}

void E4SongsBusy(bool on) {
  std::lock_guard lock(g_mutex);
  if (g_busy == on) return;
  g_busy = on;
  g_wake.notify_all();
}

std::vector<E4Song> E4Songs() {
  std::lock_guard lock(g_mutex);
  return g_songs;
}

void E4SongLoad(const std::string& file) {
  std::lock_guard lock(g_mutex);
  g_wanted = file;
  g_newer = true;
  g_done.reset();
  g_wake.notify_all();
}

std::shared_ptr<E4Sound> E4SongTake() {
  std::lock_guard lock(g_mutex);
  return std::move(g_done);
}
