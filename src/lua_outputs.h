#pragma once

#include <cstddef>

namespace LuaOutputs {

constexpr std::size_t Capacity = 1024;
constexpr std::size_t FunctionCapacity = 32;
constexpr std::size_t MessageCapacity = 768;

struct Entry {
  char timestamp[32]{};
  char function[FunctionCapacity]{};
  char message[MessageCapacity]{};
};

// Thread-safe append. Messages are stored as UTF-8; non-UTF-8 input is
// converted from the active Windows ANSI code page.
void Add(const char *function, const char *message);

// Copies the currently visible snapshot (the frozen snapshot while paused,
// otherwise the live ring buffer) into caller-owned storage.
std::size_t Snapshot(Entry *destination, std::size_t capacity);

void Clear();
void SetPaused(bool paused);
bool IsPaused();
std::size_t StoredCount();

} // namespace LuaOutputs
