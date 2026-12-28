// One node on a real network and disk.

#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <vector>

#include "../src/codec.h"
#include "../src/disk.h"
#include "net.h"

namespace parley {
namespace {

using Clock = std::chrono::steady_clock;

constexpr auto kTick = std::chrono::milliseconds(25);
constexpr size_t kMostQueued = 256 << 20;

struct Connection {
  int fd = -1;
  Frames in;
  std::string out;
  size_t sent = 0;
};

class Server {
 public:
  Server(NodeId id, std::vector<Address> nodes, const std::string& directory, Index snapshot_every)
      : id_(id), nodes_(std::move(nodes)), disk_(directory), peers_(nodes_.size()) {
    Node::Options options;
    options.replica.id = id;
    options.replica.nodes = static_cast<uint32_t>(nodes_.size());
    options.replica.seed = std::random_device{}();
    options.snapshot_every = snapshot_every;
    options.keep = snapshot_every / 10;
    std::string error;
    node_ = Node::Start(
        options, &disk_, [this](Message m) { Send(m); }, [this](Response r) { Answer(r); }, &error);
    if (!node_) {
      std::fprintf(stderr, "parley: %s. This node must not take part any more.\n", error.c_str());
      std::exit(3);
    }
    if (node_->replica().damaged()) {
      std::fprintf(stderr, "parley: some data is damaged and will be fetched from other nodes\n");
    }
    listener_ = Listen(nodes_[id]);
  }

  [[noreturn]] void Run() {
    auto next_tick = Clock::now() + kTick;
    for (;;) {
      std::vector<pollfd> polls{{listener_, POLLIN, 0}};
      auto add = [&](const Connection& c) {
        short events = c.sent < c.out.size() ? POLLIN | POLLOUT : POLLIN;
        polls.push_back({c.fd, events, 0});
      };
      for (const Connection& peer : peers_) add(peer);
      for (const auto& [fd, guest] : guests_) add(guest);

      auto wait = std::chrono::ceil<std::chrono::milliseconds>(next_tick - Clock::now());
      if (poll(polls.data(), polls.size(), static_cast<int>(std::max<int64_t>(0, wait.count()))) <
              0 &&
          errno != EINTR) {
        std::perror("parley: poll");
        std::exit(1);
      }
      for (const pollfd& p : polls) {
        if (p.fd >= 0 && p.fd != listener_ && (p.revents & (POLLIN | POLLHUP | POLLERR)))
          Read(p.fd);
      }
      if (polls[0].revents & POLLIN) Accept();

      if (Clock::now() >= next_tick) {
        // After a pause there is one tick and not many, or a busy node would lose its patience.
        next_tick = Clock::now() + kTick;
        node_->Tick();
        Reconnect();
      }
      node_->Run();
      for (Connection& peer : peers_) Flush(&peer);
      for (auto& [fd, guest] : guests_) Flush(&guest);
      std::erase_if(guests_, [](const auto& item) { return item.second.fd < 0; });
    }
  }

 private:
  // Each node sends on connections that it has opened itself and reads from those of others.
  void Reconnect() {
    for (NodeId to = 0; to < peers_.size(); ++to) {
      if (to == id_ || peers_[to].fd >= 0) continue;
      peers_[to] = {};
      peers_[to].fd = Connect(nodes_[to]);
    }
  }

  void Accept() {
    for (;;) {
      int fd = accept(listener_, nullptr, nullptr);
      if (fd < 0) return;
      Prepare(fd);
      guests_[fd].fd = fd;
    }
  }

  Connection* Find(int fd) {
    if (auto it = guests_.find(fd); it != guests_.end()) return &it->second;
    for (Connection& peer : peers_) {
      if (peer.fd == fd) return &peer;
    }
    return nullptr;
  }

  void Drop(Connection* c) {
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
    c->out.clear();
    c->sent = 0;
  }

  void Read(int fd) {
    Connection* c = Find(fd);
    if (!c) return;
    static char buffer[1 << 18];
    for (int rounds = 0; rounds < 16; ++rounds) {
      ssize_t n = recv(fd, buffer, sizeof buffer, 0);
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) return Drop(c);
      c->in.Add({buffer, static_cast<size_t>(n)});
    }
    bool broken = false;
    while (std::optional<std::string> payload = c->in.Next(&broken)) {
      if (!Handle(fd, *payload)) broken = true;
      if (broken) break;
    }
    if (broken) Drop(c);
  }

  bool Handle(int fd, std::string_view payload) {
    if (payload.empty()) return false;
    auto kind = static_cast<Kind>(payload[0]);
    payload.remove_prefix(1);
    if (kind == Kind::kMessage) {
      std::optional<Message> m = Decode(payload);
      if (!m || m->to != id_ || m->from >= nodes_.size() || m->from == id_) return false;
      node_->Receive(*m);
      return true;
    }
    if (kind == Kind::kRequest) {
      std::optional<Command> command = DecodeCommand(payload);
      if (!command) return false;
      asked_[command->client] = fd;
      node_->Request(std::move(*command));
      return true;
    }
    return false;
  }

  void Queue(Connection* c, Kind kind, const std::string& payload) {
    if (c->fd < 0) return;
    // The protocol copes with lost messages, but not with a queue that eats all memory.
    if (c->out.size() - c->sent > kMostQueued) return;
    c->out += Frames::Wrap(static_cast<char>(kind) + payload);
  }

  void Send(const Message& m) {
    Queue(&peers_[m.to], Kind::kMessage, Encode(m));
    // Entries leave before this node starts to write them itself.
    if (m.type == Message::Type::kAppend) Flush(&peers_[m.to]);
  }

  void Answer(const Response& response) {
    auto it = asked_.find(response.client);
    if (it == asked_.end()) return;
    if (auto guest = guests_.find(it->second); guest != guests_.end()) {
      Queue(&guest->second, Kind::kResponse, Encode(response));
    }
  }

  void Flush(Connection* c) {
    while (c->fd >= 0 && c->sent < c->out.size()) {
      ssize_t n = send(c->fd, c->out.data() + c->sent, c->out.size() - c->sent, 0);
      if (n < 0 && errno == EINTR) continue;
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOTCONN)) return;
      if (n < 0) return Drop(c);
      c->sent += static_cast<size_t>(n);
    }
    c->out.clear();
    c->sent = 0;
  }

  NodeId id_;
  std::vector<Address> nodes_;
  RealDisk disk_;
  std::unique_ptr<Node> node_;
  int listener_ = -1;
  std::vector<Connection> peers_;
  std::map<int, Connection> guests_;
  std::map<uint64_t, int> asked_;  // Where each client was last heard from.
};

}  // namespace
}  // namespace parley

int main(int argc, char** argv) {
  std::vector<parley::Address> nodes;
  for (int i = 3; i < argc; ++i) {
    std::optional<parley::Address> address = parley::ParseAddress(argv[i]);
    if (address) nodes.push_back(*address);
  }
  int id = argc > 1 ? std::atoi(argv[1]) : -1;
  if (argc < 4 || nodes.size() != static_cast<size_t>(argc - 3) || id < 0 ||
      static_cast<size_t>(id) >= nodes.size()) {
    std::fprintf(stderr,
                 "usage: parley-server NUMBER DIRECTORY HOST:PORT...\n"
                 "The addresses are those of all nodes, in the same order everywhere. NUMBER says\n"
                 "which one this is, counting from 0.\n");
    return 2;
  }
  signal(SIGPIPE, SIG_IGN);
  const char* every = std::getenv("PARLEY_SNAPSHOT_EVERY");
  parley::Server server(static_cast<parley::NodeId>(id), nodes, argv[2],
                        every ? std::strtoull(every, nullptr, 10) : 100'000);
  std::printf("node %d is ready\n", id);
  std::fflush(stdout);
  server.Run();
}
