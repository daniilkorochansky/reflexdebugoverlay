/*
 * Copyright(c) 2026 Daniil Korochansky
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files(the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and /or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 */

#include <windows.h>

#include "lua_outputs.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace LuaOutputs {
namespace {

Entry g_entries[Capacity]{};
std::size_t g_writeIndex = 0;
std::size_t g_count = 0;
SRWLOCK g_entriesLock = SRWLOCK_INIT;

Entry g_pausedEntries[Capacity]{};
std::size_t g_pausedCount = 0;
SRWLOCK g_pausedLock = SRWLOCK_INIT;

volatile LONG g_paused = 0;

void CopyAsUtf8(char *destination, std::size_t capacity, const char *source) {
  if (!destination || capacity == 0)
    return;
  destination[0] = '\0';
  if (!source || !*source)
    return;

  wchar_t wide[MessageCapacity * 2]{};
  int converted = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, source, -1,
                                      wide, static_cast<int>(_countof(wide)));
  if (converted == 0) {
    converted = MultiByteToWideChar(CP_ACP, 0, source, -1, wide,
                                    static_cast<int>(_countof(wide)));
  }
  if (converted <= 0)
    return;

  int wideLength = static_cast<int>(wcsnlen_s(wide, _countof(wide)));
  while (wideLength > 0) {
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide, wideLength,
                                          destination,
                                          static_cast<int>(capacity - 1),
                                          nullptr, nullptr);
    if (bytes > 0) {
      destination[bytes] = '\0';
      return;
    }
    --wideLength; // Avoid ending the truncated output in the middle of UTF-8.
  }
  destination[0] = '\0';
}

std::size_t CopyLiveSnapshot(Entry *destination, std::size_t capacity) {
  if (!destination || capacity == 0)
    return 0;

  AcquireSRWLockShared(&g_entriesLock);
  const std::size_t count = (std::min)(g_count, capacity);
  const std::size_t oldest = (g_writeIndex + Capacity - g_count) % Capacity;
  const std::size_t skip = g_count - count;
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t index = (oldest + skip + i) % Capacity;
    destination[i] = g_entries[index];
  }
  ReleaseSRWLockShared(&g_entriesLock);
  return count;
}

} // namespace

void Add(const char *function, const char *message) {
  Entry entry{};
  SYSTEMTIME time{};
  GetLocalTime(&time);

  std::snprintf(entry.timestamp, sizeof(entry.timestamp),
                "%02u:%02u:%02u %02u.%02u.%04u",
                static_cast<unsigned>(time.wHour),
                static_cast<unsigned>(time.wMinute),
                static_cast<unsigned>(time.wSecond),
                static_cast<unsigned>(time.wDay),
                static_cast<unsigned>(time.wMonth),
                static_cast<unsigned>(time.wYear));

  CopyAsUtf8(entry.function, sizeof(entry.function),
             function ? function : "Unknown");
  CopyAsUtf8(entry.message, sizeof(entry.message), message ? message : "");

  AcquireSRWLockExclusive(&g_entriesLock);
  g_entries[g_writeIndex] = entry;
  g_writeIndex = (g_writeIndex + 1) % Capacity;
  if (g_count < Capacity)
    ++g_count;
  ReleaseSRWLockExclusive(&g_entriesLock);
}

std::size_t Snapshot(Entry *destination, std::size_t capacity) {
  if (!destination || capacity == 0)
    return 0;

  if (IsPaused()) {
    AcquireSRWLockShared(&g_pausedLock);
    const std::size_t count = (std::min)(g_pausedCount, capacity);
    if (count > 0)
      std::memcpy(destination, g_pausedEntries, count * sizeof(Entry));
    ReleaseSRWLockShared(&g_pausedLock);
    return count;
  }

  return CopyLiveSnapshot(destination, capacity);
}

void Clear() {
  AcquireSRWLockExclusive(&g_entriesLock);
  g_writeIndex = 0;
  g_count = 0;
  std::memset(g_entries, 0, sizeof(g_entries));
  ReleaseSRWLockExclusive(&g_entriesLock);

  AcquireSRWLockExclusive(&g_pausedLock);
  g_pausedCount = 0;
  std::memset(g_pausedEntries, 0, sizeof(g_pausedEntries));
  ReleaseSRWLockExclusive(&g_pausedLock);
}

void SetPaused(bool paused) {
  const bool current = IsPaused();
  if (current == paused)
    return;

  if (paused) {
    // Copy directly between the static buffers. A Capacity-sized local array
    // would consume close to 1 MiB of the game's render-thread stack.
    AcquireSRWLockShared(&g_entriesLock);
    AcquireSRWLockExclusive(&g_pausedLock);

    const std::size_t count = g_count;
    const std::size_t oldest = (g_writeIndex + Capacity - g_count) % Capacity;
    for (std::size_t i = 0; i < count; ++i) {
      const std::size_t index = (oldest + i) % Capacity;
      g_pausedEntries[i] = g_entries[index];
    }
    g_pausedCount = count;

    ReleaseSRWLockExclusive(&g_pausedLock);
    ReleaseSRWLockShared(&g_entriesLock);
    InterlockedExchange(&g_paused, 1);
  } else {
    InterlockedExchange(&g_paused, 0);
  }
}

bool IsPaused() {
  return InterlockedCompareExchange(&g_paused, 0, 0) != 0;
}

std::size_t StoredCount() {
  if (IsPaused()) {
    AcquireSRWLockShared(&g_pausedLock);
    const std::size_t count = g_pausedCount;
    ReleaseSRWLockShared(&g_pausedLock);
    return count;
  }

  AcquireSRWLockShared(&g_entriesLock);
  const std::size_t count = g_count;
  ReleaseSRWLockShared(&g_entriesLock);
  return count;
}

} // namespace LuaOutputs
