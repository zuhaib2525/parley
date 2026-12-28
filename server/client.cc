// Talks to a cluster: single commands, a load test, and a test that checks every answer.

#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <vector>

#include "../sim/linear.h"
#include "../src/codec.h"
#include "net.h"

namespace parley {
namespace {

using Clock = std::chrono::steady_clock;

constexpr const char* kUsage =
    "usage: parley-client HOST:PORT[,HOST:PORT...] COMMAND\n"
    "  get KEY | put KEY VALUE | append KEY VALUE | delete KEY | swap KEY EXPECTED VALUE\n"
    "  load CLIENTS SECONDS BYTES READ-PERCENT   measure throughput and latency\n"
    "  check CLIENTS SECONDS                     random commands, then look for contradictions\n";

uint64_t Now() {
  auto since = Clock::now().time_since_epoch();
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(since).count());
}

// Any number of clients over one connection per node. Each has one command under way.
class Cluster {
 public:
  explicit Cluster(std::vector<Address> nodes) : nodes_(std::move(nodes)), links_(nodes_.size()) {}

  struct Client {
    Command command;
    uint64_t called = 0;
    uint64_t sent = 0;
    uint64_t again = 0;  // When to send it again if nothing is heard.
    bool busy = false;
  };

  Client& Add() {
    static std::random_device device;
    uint64_t name = (static_cast<uint64_t>(device()) << 32) | device();
    Client& client = clients_[name];
    client.command.client = name;
    return client;
  }

  void Start(Client* client) {
    ++client->command.number;
    client->busy = true;
    client->called = Now();
    Send(client);
  }

  // Waits for answers and calls done(client, result) for each command that is finished.
  template <typename Done>
  void Step(int milliseconds, Done done) {
    std::vector<pollfd> polls;
    for (size_t i = 0; i < links_.size(); ++i) {
      Flush(i);
      short events = links_[i].out.empty() ? POLLIN : POLLIN | POLLOUT;
      polls.push_back({links_[i].fd, events, 0});
    }
    poll(polls.data(), polls.size(), milliseconds);
    for (size_t i = 0; i < links_.size(); ++i) {
      if (polls[i].fd >= 0 && (polls[i].revents & (POLLIN | POLLERR | POLLHUP))) Read(i, done);
    }
    uint64_t now = Now();
    if (now < next_look_) return;
    next_look_ = now + 5'000;
    for (auto& [name, client] : clients_) {
      if (!client.busy || now < client.again) continue;
      // One guess for everybody, so that not all of them have to find the leader.
      if (client.sent >= changed_) {
        leader_ = (leader_ + 1) % nodes_.size();
        changed_ = now;
      }
      Send(&client);
    }
  }

  std::map<uint64_t, Client>& clients() { return clients_; }

 private:
  struct Link {
    int fd = -1;
    uint64_t opened = 0;
    Frames in;
    std::string out;
  };

  void Send(Client* client) {
    client->sent = Now();
    client->again = client->sent + 1'000'000;
    Link& link = links_[leader_];
    if (link.fd < 0) {
      if (client->sent < link.opened + 50'000) {
        client->again = client->sent + 50'000;
        return;
      }
      link = {};
      link.opened = client->sent;
      link.fd = Connect(nodes_[leader_]);
    }
    link.out += Frames::Wrap(static_cast<char>(Kind::kRequest) + Encode(client->command));
  }

  void Close(size_t i) {
    if (links_[i].fd >= 0) close(links_[i].fd);
    links_[i].fd = -1;
    links_[i].out.clear();
    for (auto& [name, client] : clients_) client.again = std::min(client.again, Now() + 20'000);
  }

  void Flush(size_t i) {
    Link& link = links_[i];
    if (link.fd < 0 || link.out.empty()) return;
    ssize_t n = send(link.fd, link.out.data(), link.out.size(), 0);
    if (n > 0) {
      link.out.erase(0, static_cast<size_t>(n));
    } else if (n < 0 && errno != EAGAIN && errno != ENOTCONN && errno != EINTR) {
      Close(i);
    }
  }

  template <typename Done>
  void Read(size_t i, Done done) {
    char buffer[1 << 16];
    ssize_t n = recv(links_[i].fd, buffer, sizeof buffer, 0);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n <= 0) return Close(i);
    links_[i].in.Add({buffer, static_cast<size_t>(n)});
    bool broken;
    while (std::optional<std::string> payload = links_[i].in.Next(&broken)) {
      std::optional<Response> r = DecodeResponse(std::string_view(*payload).substr(1));
      if (!r) return Close(i);
      auto it = clients_.find(r->client);
      if (it == clients_.end()) continue;
      Client& client = it->second;
      if (!client.busy || client.command.number != r->number) continue;
      if (r->status == Response::Status::kDone) {
        client.busy = false;
        done(client, r->result);
        continue;
      }
      if (r->leader < nodes_.size() && r->leader != leader_) {
        leader_ = r->leader;
        changed_ = Now();
        Send(&client);
      } else {
        client.again = Now() + 30'000;
      }
    }
    if (broken) Close(i);
  }

  std::vector<Address> nodes_;
  std::vector<Link> links_;
  std::map<uint64_t, Client> clients_;
  size_t leader_ = 0;
  uint64_t changed_ = 0;
  uint64_t next_look_ = 0;
};

int Single(Cluster cluster, const Command& command) {
  Cluster::Client& client = cluster.Add();
  uint64_t name = client.command.client;
  client.command = command;
  client.command.client = name;
  cluster.Start(&client);
  Result result;
  uint64_t end = Now() + 10'000'000;
  while (client.busy && Now() < end) {
    cluster.Step(5, [&](const Cluster::Client&, const Result& r) { result = r; });
  }
  if (client.busy) return std::fputs("no answer\n", stderr), 1;
  if (command.kind == Command::Kind::kGet && result.ok) std::printf("%s\n", result.value.c_str());
  if (command.kind == Command::Kind::kSwap && !result.ok) {
    std::printf("not swapped, the value is %s\n", result.value.c_str());
  }
  return result.ok ? 0 : 1;
}

int Load(Cluster cluster, int clients, double seconds, size_t bytes, uint64_t reads) {
  constexpr uint64_t kKeys = 100'000;
  std::mt19937_64 random(std::random_device{}());
  std::vector<uint64_t> latencies;
  uint64_t filled = 0;
  uint64_t begin = 0;  // Unknown until every key has a value.
  uint64_t end = ~uint64_t{0};
  auto next = [&](Cluster::Client* client) {
    bool fill = filled < kKeys;
    uint64_t key = fill ? filled++ : random() % kKeys;
    client->command.key = "key" + std::to_string(key);
    client->command.kind =
        !fill && random() % 100 < reads ? Command::Kind::kGet : Command::Kind::kPut;
    client->command.value.assign(client->command.kind == Command::Kind::kPut ? bytes : 0, 'x');
    if (!fill && begin == 0) {
      begin = Now() + 500'000;
      end = begin + static_cast<uint64_t>(seconds * 1e6);
    }
    cluster.Start(client);
  };
  for (int i = 0; i < clients; ++i) next(&cluster.Add());
  while (Now() < end) {
    cluster.Step(5, [&](Cluster::Client& client, const Result& result) {
      uint64_t now = Now();
      if (client.command.kind == Command::Kind::kGet && result.value.size() != bytes) {
        std::fputs("a value is missing\n", stderr);
        std::exit(1);
      }
      if (begin != 0 && now >= begin && now < end) latencies.push_back(now - client.called);
      next(&client);
    });
  }
  if (latencies.empty()) return std::fputs("no answers\n", stderr), 1;
  std::ranges::sort(latencies);
  auto at = [&](double q) {
    size_t i = static_cast<size_t>(q * static_cast<double>(latencies.size() - 1));
    return static_cast<double>(latencies[i]) / 1000;
  };
  std::printf(
      "{\"clients\": %d, \"bytes\": %zu, \"reads\": %d, \"per_second\": %.0f, "
      "\"p50_ms\": %.2f, \"p99_ms\": %.2f, \"max_ms\": %.2f}\n",
      clients, bytes, static_cast<int>(reads), static_cast<double>(latencies.size()) / seconds,
      at(0.5), at(0.99), at(1));
  return 0;
}

int Check(Cluster cluster, int clients, double seconds) {
  std::mt19937_64 random(std::random_device{}());
  std::map<std::string, std::vector<Operation>> history;
  std::map<uint64_t, std::pair<std::string, size_t>> current;
  std::string prefix = "check" + std::to_string(random() % 1'000'000) + "-";
  uint64_t end = Now() + static_cast<uint64_t>(seconds * 1e6);
  uint64_t count = 0;
  uint64_t key = 0;
  auto next = [&](Cluster::Client* client) {
    Command& c = client->command;
    c.kind = static_cast<Command::Kind>(random() % 5);
    // A new set of keys now and then keeps the histories short enough to search.
    key = count++ / 200 * 4 + random() % 4;
    c.key = prefix + std::to_string(key);
    c.value = std::to_string(count) + " ";
    std::vector<Operation>& ops = history[c.key];
    c.expected.clear();
    if (!ops.empty() && random() % 2) c.expected = ops.back().result.value;
    cluster.Start(client);
    current[c.client] = {c.key, ops.size()};
    ops.push_back({client->called, Operation::kNever, c, {}});
  };
  for (int i = 0; i < clients; ++i) next(&cluster.Add());
  size_t busy = static_cast<size_t>(clients);
  uint64_t longest = 0;
  uint64_t deadline = end + 30'000'000;
  while (busy > 0 && Now() < deadline) {
    cluster.Step(5, [&](Cluster::Client& client, const Result& result) {
      auto& [name, index] = current[client.command.client];
      Operation& op = history[name][index];
      op.returned = Now();
      op.result = result;
      longest = std::max(longest, op.returned - op.called);
      if (op.returned < end) {
        next(&client);
      } else {
        --busy;
      }
    });
  }
  for (const auto& [name, ops] : history) {
    if (!Linearizable(ops)) {
      std::printf("the answers for %s contradict each other\n", name.c_str());
      return 1;
    }
  }
  std::printf("%llu operations, no contradictions, %zu without an answer, longest wait %.1f s\n",
              static_cast<unsigned long long>(count), busy, static_cast<double>(longest) / 1e6);
  return busy == 0 ? 0 : 1;
}

int Main(int argc, char** argv) {
  std::vector<std::string> args(argv + 1, argv + argc);
  std::vector<Address> nodes;
  if (!args.empty()) {
    std::string list = args[0] + ",";
    for (size_t at = 0, comma; (comma = list.find(',', at)) != std::string::npos; at = comma + 1) {
      std::optional<Address> address = ParseAddress(list.substr(at, comma - at));
      if (!address) return std::fputs(kUsage, stderr), 2;
      nodes.push_back(*address);
    }
  }
  if (args.size() < 2) return std::fputs(kUsage, stderr), 2;
  Cluster cluster(nodes);
  const std::string& what = args[1];
  auto is = [&](const char* name, size_t count) {
    return what == name && args.size() == 2 + count;
  };
  using Kind = Command::Kind;
  if (is("get", 1)) return Single(cluster, {0, 0, Kind::kGet, args[2], "", ""});
  if (is("put", 2)) return Single(cluster, {0, 0, Kind::kPut, args[2], args[3], ""});
  if (is("append", 2)) return Single(cluster, {0, 0, Kind::kAppend, args[2], args[3], ""});
  if (is("delete", 1)) return Single(cluster, {0, 0, Kind::kDelete, args[2], "", ""});
  if (is("swap", 3)) return Single(cluster, {0, 0, Kind::kSwap, args[2], args[4], args[3]});
  if (is("load", 4)) {
    return Load(cluster, std::stoi(args[2]), std::stod(args[3]), std::stoul(args[4]),
                std::stoul(args[5]));
  }
  if (is("check", 2)) return Check(cluster, std::stoi(args[2]), std::stod(args[3]));
  return std::fputs(kUsage, stderr), 2;
}

}  // namespace
}  // namespace parley

int main(int argc, char** argv) {
  signal(SIGPIPE, SIG_IGN);
  return parley::Main(argc, argv);
}
