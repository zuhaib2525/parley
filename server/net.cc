#include "net.h"

#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../src/codec.h"

namespace parley {

namespace {

constexpr uint32_t kLargest = 1 << 30;

int Socket(const Address& address, bool listen_on_it) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* list = nullptr;
  if (getaddrinfo(address.host.c_str(), address.port.c_str(), &hints, &list) != 0) return -1;
  int fd = -1;
  for (addrinfo* a = list; a && fd < 0; a = a->ai_next) {
    fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
    if (fd < 0) continue;
    Prepare(fd);
    bool ok;
    if (listen_on_it) {
      int one = 1;
      setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
      ok = bind(fd, a->ai_addr, a->ai_addrlen) == 0 && listen(fd, 512) == 0;
    } else {
      ok = connect(fd, a->ai_addr, a->ai_addrlen) == 0 || errno == EINPROGRESS;
    }
    if (!ok) {
      close(fd);
      fd = -1;
    }
  }
  freeaddrinfo(list);
  return fd;
}

}  // namespace

std::optional<Address> ParseAddress(const std::string& text) {
  size_t colon = text.rfind(':');
  if (colon == std::string::npos || colon == 0 || colon + 1 == text.size()) return std::nullopt;
  return Address{text.substr(0, colon), text.substr(colon + 1)};
}

void Prepare(int fd) {
  int one = 1;
  fcntl(fd, F_SETFD, FD_CLOEXEC);
  fcntl(fd, F_SETFL, O_NONBLOCK);
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
}

int Listen(const Address& address) {
  int fd = Socket(address, true);
  if (fd < 0) {
    std::fprintf(stderr, "parley: cannot listen on %s:%s: %s\n", address.host.c_str(),
                 address.port.c_str(), std::strerror(errno));
    std::exit(1);
  }
  return fd;
}

int Connect(const Address& address) { return Socket(address, false); }

std::string Frames::Wrap(std::string_view payload) {
  Writer w;
  w.Put(static_cast<uint32_t>(payload.size())).Put(Crc32c(payload));
  return w.Take().append(payload);
}

std::optional<std::string> Frames::Next(bool* broken) {
  *broken = false;
  std::string_view rest = std::string_view(buffer_).substr(start_);
  Reader r(rest);
  auto size = r.Get<uint32_t>();
  auto checksum = r.Get<uint32_t>();
  *broken = r.ok() && size > kLargest;
  if (!r.ok() || *broken || rest.size() < 8 + size) {
    buffer_.erase(0, start_);
    start_ = 0;
    return std::nullopt;
  }
  std::string payload(rest.substr(8, size));
  start_ += 8 + size;
  *broken = Crc32c(payload) != checksum;
  if (*broken) return std::nullopt;
  return payload;
}

std::string Encode(const Response& response) {
  Writer w;
  w.Put(response.client).Put(response.number).Put(static_cast<uint8_t>(response.status));
  w.Put(response.leader).Put(static_cast<uint8_t>(response.result.ok));
  return w.Put(response.result.value).Take();
}

std::optional<Response> DecodeResponse(std::string_view bytes) {
  Reader r(bytes);
  Response response;
  response.client = r.Get<uint64_t>();
  response.number = r.Get<uint64_t>();
  response.status = static_cast<Response::Status>(r.Get<uint8_t>());
  response.leader = r.Get<NodeId>();
  response.result.ok = r.Get<uint8_t>();
  response.result.value = r.GetString();
  if (!r.done() || response.status > Response::Status::kUnknown) return std::nullopt;
  return response;
}

}  // namespace parley
