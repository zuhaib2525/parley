#include "codec.h"

#include <array>

namespace parley {

uint32_t Crc32c(std::string_view data) {
  // Eight tables, so that eight bytes take one step.
  static const auto kTables = [] {
    std::array<std::array<uint32_t, 256>, 8> t{};
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (c & 1 ? 0x82f63b78 : 0);
      t[0][i] = c;
    }
    for (uint32_t i = 0; i < 256; ++i) {
      for (int k = 1; k < 8; ++k) t[k][i] = (t[k - 1][i] >> 8) ^ t[0][t[k - 1][i] & 255];
    }
    return t;
  }();
  uint32_t crc = ~0u;
  for (; data.size() >= 8; data.remove_prefix(8)) {
    uint64_t word;
    std::memcpy(&word, data.data(), 8);
    word ^= crc;
    crc = 0;
    for (int k = 0; k < 8; ++k) crc ^= kTables[7 - k][(word >> (8 * k)) & 255];
  }
  for (char c : data) crc = (crc >> 8) ^ kTables[0][(crc ^ static_cast<uint8_t>(c)) & 255];
  return ~crc;
}

std::string Encode(const Message& m) {
  Writer w;
  w.Put(static_cast<uint8_t>(m.type)).Put(m.from).Put(m.to).Put(m.term);
  w.Put(m.index).Put(m.index_term).Put(m.commit).Put(m.probe).Put(static_cast<uint8_t>(m.ok));
  w.Put(m.hint).Put(m.damaged).Put(static_cast<uint8_t>(m.wants_snapshot));
  w.Put<uint32_t>(m.entries.size());
  for (const Entry& entry : m.entries) w.Put(entry.term).Put(entry.data);
  return w.Put(m.snapshot).Take();
}

std::optional<Message> Decode(std::string_view bytes) {
  Reader r(bytes);
  Message m;
  auto type = r.Get<uint8_t>();
  if (type > static_cast<uint8_t>(Message::Type::kFetched)) return std::nullopt;
  m.type = static_cast<Message::Type>(type);
  m.from = r.Get<NodeId>();
  m.to = r.Get<NodeId>();
  m.term = r.Get<Term>();
  m.index = r.Get<Index>();
  m.index_term = r.Get<Term>();
  m.commit = r.Get<Index>();
  m.probe = r.Get<uint64_t>();
  m.ok = r.Get<uint8_t>();
  m.hint = r.Get<Index>();
  m.damaged = r.Get<Index>();
  m.wants_snapshot = r.Get<uint8_t>();
  auto count = r.Get<uint32_t>();
  for (uint32_t i = 0; i < count && r.ok(); ++i) {
    Term term = r.Get<Term>();
    m.entries.push_back({term, r.GetString()});
  }
  m.snapshot = r.GetString();
  if (!r.done()) return std::nullopt;
  return m;
}

}  // namespace parley
