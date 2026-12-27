#include "stage_loop.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>

#include <rex/filesystem/file.h>
#include <rex/filesystem/file_open.h>
#include <rex/filesystem/file_system.h>

extern "C" {
#include "libavcodec/avcodec.h"
}

namespace e4 {

namespace {

constexpr std::string_view kCue = "CallN02L01P00";
constexpr size_t kPacket = 2048, kPacketHeader = 4, kFrameSamples = 512, kDecoderDelay = 192;

struct Bytes : std::vector<uint8_t> {
  using std::vector<uint8_t>::vector;
  uint32_t U32(size_t i) const { return i + 4 > size() ? 0 : uint32_t{at(i)} << 24 | uint32_t{at(i + 1)} << 16 | uint32_t{at(i + 2)} << 8 | at(i + 3); }
  uint32_t U16(size_t i) const { return i + 2 > size() ? 0 : uint32_t{at(i)} << 8 | at(i + 1); }
};

Bytes Read(rex::filesystem::IFileSystem& files, std::string_view path, uint64_t offset, size_t size) {
  auto opened = files.Open(path, {.disposition = rex::filesystem::Disposition::kOpen, .access = rex::filesystem::Access::kReadAccess});
  Bytes bytes;
  if (!opened || !opened->file) return bytes;
  bytes.resize(size);
  size_t have = 0;
  while (have < size) {
    const auto got = opened->file->Read(std::span<uint8_t>(bytes.data() + have, size - have), offset + have);
    if (!got || *got == 0) break;
    have += *got;
  }
  bytes.resize(have);
  return bytes;
}

/** The number of the cue's wave in the wave bank, or -1. */
int FindWave(const Bytes& bank) {
  if (bank.size() < 0x54 || std::memcmp(bank.data(), "KBDS", 4) != 0) return -1;
  const uint32_t count = bank.U16(0x16), sounds = bank.U32(0x28), names = bank.U32(0x44);
  for (uint32_t i = 0; i < count; ++i) {
    const size_t name = bank.U32(names + i * 6);
    if (name + kCue.size() >= bank.size() || std::memcmp(bank.data() + name, kCue.data(), kCue.size()) != 0 || bank[name + kCue.size()] != 0) continue;
    return static_cast<int>(bank.U16(bank.U32(sounds + i * 15 + 1) + 9));
  }
  return -1;
}

/** Decodes every frame of a two channel XMA stream. */
std::vector<float> Decode(const Bytes& xma) {
  // Without the packet headers the frames follow each other.
  const size_t packets = xma.size() / kPacket, payload = (kPacket - kPacketHeader) * 8;
  std::vector<uint8_t> bits;
  std::vector<size_t> first;  // where the first frame that begins in a packet is
  for (size_t p = 0; p < packets; ++p) {
    const uint8_t* const at = xma.data() + p * kPacket;
    first.push_back(p * payload + ((at[0] & 3u) << 13 | uint32_t{at[1]} << 5 | at[2] >> 3));
    bits.insert(bits.end(), at + kPacketHeader, at + kPacket);
  }
  const size_t end = bits.size() * 8;
  const auto bit = [&](size_t i) { return bits[i / 8] >> (7 - i % 8) & 1u; };

  std::vector<float> samples;
  const AVCodec* const codec = avcodec_find_decoder(AV_CODEC_ID_XMAFRAMES);
  AVCodecContext* context = codec ? avcodec_alloc_context3(codec) : nullptr;
  AVPacket* packet = av_packet_alloc();
  AVFrame* frame = av_frame_alloc();
  if (context && packet && frame) {
    context->sample_rate = 44100;
    context->channels = 2;
    context->flags2 |= AV_CODEC_FLAG2_SKIP_MANUAL;
  }
  if (context && packet && frame && avcodec_open2(context, codec, nullptr) >= 0 && !first.empty()) {
    std::vector<uint8_t> data;
    for (size_t at = first[0]; at + 15 <= end;) {
      size_t length = 0;
      for (size_t i = 0; i < 15; ++i) length = length << 1 | bit(at + i);
      const size_t p = at / payload;
      bool more = false;
      if (length > 15 && length != 0x7FFF && at + length <= end) {
        const size_t size = (length + 7) / 8;
        data.assign(1 + size + AV_INPUT_BUFFER_PADDING_SIZE, 0);
        data[0] = static_cast<uint8_t>((size * 8 - length) << 2);
        for (size_t i = 0; i < length; ++i) data[1 + i / 8] |= static_cast<uint8_t>(bit(at + i) << (7 - i % 8));
        packet->data = data.data();
        packet->size = static_cast<int>(1 + size);
        const size_t old = samples.size();
        samples.resize(old + kFrameSamples * 2);
        if (avcodec_send_packet(context, packet) >= 0 && avcodec_receive_frame(context, frame) >= 0 && frame->nb_samples >= static_cast<int>(kFrameSamples)) {
          const auto* const left = reinterpret_cast<const float*>(frame->data[0]);
          const auto* const right = reinterpret_cast<const float*>(frame->data[1]);
          for (size_t i = 0; left && right && i < kFrameSamples; ++i) {
            samples[old + i * 2] = left[i];
            samples[old + i * 2 + 1] = right[i];
          }
        }
        more = bit(at + length - 1);  // another frame follows in this packet
        at += length;
      }
      if (!more) {
        if (p + 1 >= packets) break;
        at = first[p + 1];
      }
    }
  }
  if (packet) packet->data = nullptr;
  av_frame_free(&frame);
  av_packet_free(&packet);
  avcodec_free_context(&context);
  return samples;
}

}  // namespace

std::vector<int16_t> ReadStageLoop(rex::filesystem::IFileSystem& files) {
  const int wave = FindWave(Read(files, "game:\\Media\\Sounds\\XenonE3BGM.xsb", 0, 64 << 10));
  if (wave < 0) return {};
  const std::string_view music = "game:\\Media\\Sounds\\XenonE3MusicALL.xwb";
  const Bytes head = Read(files, music, 0, 0x5800);
  if (head.size() < 0x34 || std::memcmp(head.data(), "DNBW", 4) != 0) return {};
  // Of each wave: samples, format, offset, size, start and length of the loop
  const size_t entry = head.U32(0x14) + static_cast<size_t>(wave) * 24;
  const uint32_t format = head.U32(entry + 4), size = head.U32(entry + 12), start = head.U32(entry + 16);
  uint32_t length = head.U32(entry + 20);
  const uint32_t rate = format >> 5 & 0x3FFFF;
  if ((format & 3) != 1 || (format >> 2 & 7) != 2 || rate < 8000 || rate > 96000 || size > 4u << 20 || length < rate || length > rate * 60) return {};
  const std::vector<float> samples = Decode(Read(files, music, uint64_t{head.U32(0x2C)} + head.U32(entry + 8), size));
  size_t begin = start + kDecoderDelay;
  if (samples.size() / 2 < begin + length) return {};
  // The codec's blocks leave a few silent samples at the ends, which would be heard as a gap.
  const auto silent = [&](size_t i) { return std::abs(samples[i * 2]) < .004f && std::abs(samples[i * 2 + 1]) < .004f; };
  for (int i = 0; i < 256 && silent(begin); ++i) ++begin, --length;
  for (int i = 0; i < 256 && silent(begin + length - 1); ++i) --length;

  const size_t frames = static_cast<size_t>(std::llround(static_cast<double>(length) * 48000 / rate));
  std::vector<int16_t> out(frames * 2);
  for (size_t i = 0; i < frames; ++i) {
    const double at = static_cast<double>(i) * length / static_cast<double>(frames);
    const auto whole = static_cast<size_t>(at);
    const float t = static_cast<float>(at - static_cast<double>(whole));
    for (size_t channel = 0; channel < 2; ++channel) {
      const auto s = [&](size_t offset) { return samples[(begin + (whole + length + offset - 1) % length) * 2 + channel]; };
      const float a = s(0), b = s(1), c = s(2), d = s(3);
      const float value = b + .5f * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a)));
      out[i * 2 + channel] = static_cast<int16_t>(std::clamp(value, -1.f, 1.f) * 32767);
    }
  }
  return out;
}

}  // namespace e4
