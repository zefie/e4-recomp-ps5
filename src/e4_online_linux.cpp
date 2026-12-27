// Linux, for development: the curl program, and the name from E4_NAME.
#include "e4_online_host.h"
#include "e4_relay.h"

#include <netdb.h>
#include <netinet/in.h>

#include <cstdio>
#include <cstdlib>

namespace e4 {

std::string UrlEncode(std::string_view text) {
  std::string out;
  for (unsigned char c : text) {
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
      out += static_cast<char>(c);
    } else {
      char hex[4];
      std::snprintf(hex, sizeof(hex), "%%%02X", c);
      out += hex;
    }
  }
  return out;
}

Response Http(const std::string& url, const std::string& key, const std::string& form) {
  // The form only has the characters of UrlEncode, digits, letters, = and &, so it is safe to quote.
  const std::string command = "curl -s --max-time 8 -w '\\n%{http_code}' -H 'X-E4-Key: " + key + "' -d '" + form +
                              "' '" + url + "'";
  Response response;
  std::FILE* pipe = popen(command.c_str(), "r");
  if (!pipe) return response;
  char buffer[4096];
  for (size_t n; (n = std::fread(buffer, 1, sizeof(buffer), pipe)) > 0;) response.text.append(buffer, n);
  pclose(pipe);
  const size_t end = response.text.rfind('\n');
  if (end != std::string::npos) {
    response.status = std::atoi(response.text.c_str() + end + 1);
    response.text.resize(end);
  }
  return response;
}

bool ResolveHost(const std::string& host, uint32_t& address) {
  addrinfo hints = {}, *found = nullptr;
  hints.ai_family = AF_INET;
  if (getaddrinfo(host.c_str(), nullptr, &hints, &found) != 0 || !found) return false;
  address = reinterpret_cast<sockaddr_in*>(found->ai_addr)->sin_addr.s_addr;
  freeaddrinfo(found);
  return true;
}

std::string ProfileName() { return std::getenv("E4_NAME") ? std::getenv("E4_NAME") : "Player"; }
std::string ProfileId() { return "linux"; }
[[noreturn]] void ExitToHome() {
  std::fflush(nullptr);
  std::_Exit(0);
}
void Tell(const std::string& message) { std::fprintf(stderr, "[e4] %s\n", message.c_str()); }

}  // namespace e4
