#include "e4_relay.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <thread>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace e4 {

namespace {

constexpr size_t kHead = 20, kMac = 16, kMost = 1300;

struct Sha256 {
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  uint8_t block[64];
  size_t used = 0;
  uint64_t total = 0;

  static uint32_t Turn(uint32_t v, int n) { return v >> n | v << (32 - n); }
  void Block() {
    static constexpr uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
        0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
        0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
        0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
        0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
        0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
      w[i] = uint32_t(block[i * 4]) << 24 | uint32_t(block[i * 4 + 1]) << 16 | uint32_t(block[i * 4 + 2]) << 8 | block[i * 4 + 3];
    }
    for (int i = 16; i < 64; ++i) {
      const uint32_t a = w[i - 15], b = w[i - 2];
      w[i] = w[i - 16] + (Turn(a, 7) ^ Turn(a, 18) ^ a >> 3) + w[i - 7] + (Turn(b, 17) ^ Turn(b, 19) ^ b >> 10);
    }
    uint32_t s[8];
    std::memcpy(s, h, sizeof(s));
    for (int i = 0; i < 64; ++i) {
      const uint32_t one = s[7] + (Turn(s[4], 6) ^ Turn(s[4], 11) ^ Turn(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + k[i] + w[i];
      const uint32_t two = (Turn(s[0], 2) ^ Turn(s[0], 13) ^ Turn(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
      std::memmove(s + 1, s, 28);
      s[4] += one;
      s[0] = one + two;
    }
    for (int i = 0; i < 8; ++i) h[i] += s[i];
    used = 0;
  }
  void Add(const uint8_t* data, size_t size) {
    total += size;
    while (size > 0) {
      const size_t n = std::min(size, sizeof(block) - used);
      std::memcpy(block + used, data, n);
      used += n;
      data += n;
      size -= n;
      if (used == sizeof(block)) Block();
    }
  }
  void End(uint8_t out[32]) {
    const uint64_t bits = total * 8;
    const uint8_t one = 0x80, zero = 0;
    Add(&one, 1);
    while (used != 56) Add(&zero, 1);
    uint8_t length[8];
    for (int i = 0; i < 8; ++i) length[i] = static_cast<uint8_t>(bits >> (56 - i * 8));
    Add(length, 8);
    for (int i = 0; i < 32; ++i) out[i] = static_cast<uint8_t>(h[i / 4] >> (24 - i % 4 * 8));
  }
};

template <typename T>
void Put(uint8_t* p, T value) {
  for (size_t i = 0; i < sizeof(T); ++i) p[i] = static_cast<uint8_t>(value >> ((sizeof(T) - 1 - i) * 8));
}
template <typename T>
T Get(const uint8_t* p) {
  T value = 0;
  for (size_t i = 0; i < sizeof(T); ++i) value = static_cast<T>(value << 8 | p[i]);
  return value;
}

int64_t NowUs() {
  using namespace std::chrono;
  return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace

void Sha256Hmac(const uint8_t* key, size_t key_size, const uint8_t* data, size_t size, uint8_t out[32]) {
  uint8_t inner[64] = {}, outer[64];
  std::memcpy(inner, key, std::min<size_t>(key_size, 64));  // keys here have 32 bytes
  std::memcpy(outer, inner, 64);
  for (int i = 0; i < 64; ++i) {
    inner[i] ^= 0x36;
    outer[i] ^= 0x5c;
  }
  Sha256 first, second;
  first.Add(inner, 64);
  first.Add(data, size);
  first.End(out);
  second.Add(outer, 64);
  second.Add(out, 32);
  second.End(out);
}

std::string Relay::Open(uint32_t player, const std::string& secret_hex, const std::string& host, uint16_t port) {
  if (secret_hex.size() != 64 || secret_hex.find_first_not_of("0123456789abcdef") != std::string::npos) return "bad secret";
  sockaddr_in to = {};
#ifndef __linux__
  to.sin_len = sizeof(to);
#endif
  to.sin_family = AF_INET;
  to.sin_port = htons(port);
  uint32_t address = 0;
  if (!ResolveHost(host, address)) return "no address for " + host;
  to.sin_addr.s_addr = address;
  std::lock_guard lock(mutex_);
  if (socket_ < 0) {
    socket_ = socket(AF_INET, SOCK_DGRAM, 0);
    if (socket_ < 0) return "socket: errno " + std::to_string(errno);
    // It waits in a thread of its own, so it need not be switched to not waiting, which a PS5 title may not do.
    const timeval limit = {1, 0};
    setsockopt(socket_, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
  }
  if (connect(socket_, reinterpret_cast<sockaddr*>(&to), sizeof(to)) < 0) return "connect: errno " + std::to_string(errno);
  for (int i = 0; i < 32; ++i) secret_[i] = static_cast<uint8_t>(std::stoi(secret_hex.substr(static_cast<size_t>(i) * 2, 2), nullptr, 16));
  player_ = player;
  top_ = seen_ = 0;
  inbox_.clear();
  // Above any counter used before with this player number
  counter_ = std::max<uint64_t>(counter_, static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                                                    std::chrono::system_clock::now().time_since_epoch()).count()));
  if (!running_) {
    running_ = true;
    std::thread([this] { Loop(); }).detach();
  }
  return {};
}

bool Relay::Check(std::chrono::milliseconds wait) {
  const int before = answers_;
  const auto end = std::chrono::steady_clock::now() + wait;
  while (std::chrono::steady_clock::now() < end) {
    uint8_t now[8];
    Put<uint64_t>(now, static_cast<uint64_t>(NowUs()));
    Send(0, now, sizeof(now));
    for (int i = 0; i < 25; ++i) {
      if (answers_ != before) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
  }
  return false;
}

void Relay::Send(uint32_t to, const uint8_t* data, size_t size) {
  std::lock_guard lock(mutex_);
  SendLocked(to, data, size);
}

void Relay::SendLocked(uint32_t to, const uint8_t* data, size_t size) {
  if (socket_ < 0 || size > kMost) return;
  uint8_t packet[kHead + kMost + 32];
  std::memcpy(packet, "E4R1", 4);
  Put<uint32_t>(packet + 4, player_);
  Put<uint32_t>(packet + 8, to);
  Put<uint64_t>(packet + 12, ++counter_);
  std::memcpy(packet + kHead, data, size);
  Sha256Hmac(secret_, 32, packet, kHead + size, packet + kHead + size);  // only the first 16 bytes go out
  if (to) ++sent;
  (void)!send(socket_, packet, kHead + size + kMac, 0);
}

bool Relay::Receive(Packet& packet) {
  std::lock_guard lock(mutex_);
  if (inbox_.empty()) return false;
  packet = std::move(inbox_.front());
  inbox_.pop_front();
  return true;
}

void Relay::Loop() {
  int64_t pinged = 0;
  uint8_t buffer[2048];
  for (;;) {
    const ssize_t n = recv(socket_, buffer, sizeof(buffer), 0);
    if (n > 0) Handle(buffer, static_cast<size_t>(n));
    else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (keep_alive_ && NowUs() - pinged > 10'000'000) {
      pinged = NowUs();
      uint8_t now[8];
      Put<uint64_t>(now, static_cast<uint64_t>(pinged));
      Send(0, now, sizeof(now));
    }
  }
}

void Relay::Handle(const uint8_t* packet, size_t size) {
  if (size < kHead + kMac || std::memcmp(packet, "E4R1", 4) != 0) return;
  std::lock_guard lock(mutex_);
  uint8_t mac[32];
  Sha256Hmac(secret_, 32, packet, size - kMac, mac);
  uint8_t difference = 0;
  for (size_t i = 0; i < kMac; ++i) difference |= mac[i] ^ packet[size - kMac + i];
  if (difference || Get<uint32_t>(packet + 8) != player_) return;
  // Each counter value once, up to 63 packets late
  const uint64_t counter = Get<uint64_t>(packet + 12);
  if (counter > top_) {
    const uint64_t ahead = counter - top_;
    seen_ = ahead > 63 ? 1 : seen_ << ahead | 1;
    top_ = counter;
  } else {
    const uint64_t behind = top_ - counter;
    if (behind > 63 || (seen_ >> behind & 1)) return;
    seen_ |= uint64_t{1} << behind;
  }
  const uint32_t from = Get<uint32_t>(packet + 4);
  const uint8_t* data = packet + kHead;
  const size_t length = size - kHead - kMac;
  if (from == 0) {
    if (length == 8) delay_ms_ = static_cast<int>(std::clamp<int64_t>((NowUs() - static_cast<int64_t>(Get<uint64_t>(data))) / 1000, 1, 2000));
    ++answers_;
    return;
  }
  ++received;
  if (inbox_.size() >= 256) inbox_.pop_front();
  inbox_.push_back({from, {data, data + length}});
}

}  // namespace e4
