#pragma once

#include <bit>
#include <concepts>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

#include "types.h"

namespace parley {

static_assert(std::endian::native == std::endian::little);

uint32_t Crc32c(std::string_view data);

class Writer {
 public:
  template <std::integral T>
  Writer& Put(T value) {
    out_.append(reinterpret_cast<const char*>(&value), sizeof value);
    return *this;
  }
  Writer& Put(std::string_view text) {
    Put<uint64_t>(text.size());
    out_.append(text);
    return *this;
  }
  std::string Take() { return std::move(out_); }

 private:
  std::string out_;
};

// Reads what a Writer wrote. After the first thing that does not fit, ok() is false and
// everything reads as zero.
class Reader {
 public:
  explicit Reader(std::string_view in) : in_(in) {}

  template <std::integral T>
  T Get() {
    T value{};
    if (!ok_ || in_.size() < sizeof value) {
      ok_ = false;
      return T{};
    }
    std::memcpy(&value, in_.data(), sizeof value);
    in_.remove_prefix(sizeof value);
    return value;
  }
  std::string GetString() {
    auto size = Get<uint64_t>();
    if (!ok_ || in_.size() < size) {
      ok_ = false;
      return {};
    }
    std::string text(in_.substr(0, size));
    in_.remove_prefix(size);
    return text;
  }
  bool ok() const { return ok_; }
  bool done() const { return ok_ && in_.empty(); }

 private:
  std::string_view in_;
  bool ok_ = true;
};

std::string Encode(const Message& message);
std::optional<Message> Decode(std::string_view bytes);

}  // namespace parley
