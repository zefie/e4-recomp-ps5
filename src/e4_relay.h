// The player's end of ../server/relay.php: signed packets over one UDP socket.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace e4 {

struct Packet {
  uint32_t from;
  std::vector<uint8_t> data;
};

class Relay {
 public:
  /** Uses this player number and secret from now on. Returns why not, or nothing. */
  std::string Open(uint32_t player, const std::string& secret_hex, const std::string& host, uint16_t port);
  /** Asks the relay for an answer. True when it came, and then packets from others can come too. */
  bool Check(std::chrono::milliseconds wait);
  void Send(uint32_t to, const uint8_t* data, size_t size);
  bool Receive(Packet& packet);
  /** Keeps the way through the router open while a game is on. */
  void KeepAlive(bool on) { keep_alive_ = on; }
  int DelayMs() const { return delay_ms_; }
  /** Game packets sent and received since the start. */
  std::atomic<uint32_t> sent{0}, received{0};

 private:
  void Loop();
  void SendLocked(uint32_t to, const uint8_t* data, size_t size);
  void Handle(const uint8_t* packet, size_t size);

  std::mutex mutex_;
  int socket_ = -1;
  bool running_ = false;
  uint32_t player_ = 0;
  uint8_t secret_[32] = {};
  uint64_t counter_ = 0, top_ = 0, seen_ = 0;
  std::deque<Packet> inbox_;
  std::atomic<bool> keep_alive_{false};
  std::atomic<int> answers_{0}, delay_ms_{60};
};

bool ResolveHost(const std::string& host, uint32_t& address);  // network byte order
void Sha256Hmac(const uint8_t* key, size_t key_size, const uint8_t* data, size_t size, uint8_t out[32]);

}  // namespace e4
