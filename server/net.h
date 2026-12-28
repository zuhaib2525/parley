#pragma once

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>

#include "../src/node.h"

namespace parley {

struct Address {
  std::string host;
  std::string port;
};

std::optional<Address> ParseAddress(const std::string& text);  // host:port

int Listen(const Address& address);   // Returns a non-blocking socket. Ends the process on failure.
int Connect(const Address& address);  // Starts to connect. Returns -1 on failure.
void Prepare(int fd);                 // Makes a socket non-blocking and quick.

// Length and checksum around each message on a connection.
class Frames {
 public:
  static std::string Wrap(std::string_view payload);

  void Add(std::string_view bytes) { buffer_.append(bytes); }
  // The next complete payload. Sets *broken if the stream makes no sense.
  std::optional<std::string> Next(bool* broken);

 private:
  std::string buffer_;
  size_t start_ = 0;
};

// The first byte of a payload.
enum class Kind : uint8_t { kMessage, kRequest, kResponse };

std::string Encode(const Response& response);
std::optional<Response> DecodeResponse(std::string_view bytes);

}  // namespace parley
