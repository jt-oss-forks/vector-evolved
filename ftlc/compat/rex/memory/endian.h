#pragma once
// Just the scalar loads and stores used by guest_memory.h. memcpy also works
// for unaligned guest addresses. byteswap lets FTLC select a single instruction.
#include <bit>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace rex::memory {
template<class T>
using Bits = std::conditional_t<sizeof(T) == 2, uint16_t,
             std::conditional_t<sizeof(T) == 4, uint32_t, uint64_t>>;

template<class T>
T load_and_swap(const void* address) {
  Bits<T> value;
  std::memcpy(&value, address, sizeof(T));
  return std::bit_cast<T>(std::byteswap(value));
}

template<class T>
void store_and_swap(void* address, T value) {
  const auto raw = std::byteswap(std::bit_cast<Bits<T>>(value));
  std::memcpy(address, &raw, sizeof(T));
}
}  // namespace rex::memory
