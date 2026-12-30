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

#include "lua_debug_print.h"
#include "lua_outputs.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace {

// This RVA is specific to the expected 32-bit MXReflex.exe build.
constexpr DWORD RvaAppDebugPrint = 0x003130A0;
volatile LONG g_hookInstalled = 0;

bool IsReadableProtection(DWORD protection) {
  if ((protection & (PAGE_GUARD | PAGE_NOACCESS)) != 0)
    return false;

  switch (protection & 0xFF) {
  case PAGE_READONLY:
  case PAGE_READWRITE:
  case PAGE_WRITECOPY:
  case PAGE_EXECUTE_READ:
  case PAGE_EXECUTE_READWRITE:
  case PAGE_EXECUTE_WRITECOPY:
    return true;
  default:
    return false;
  }
}

bool IsReadableMemory(const void *pointer, std::size_t size) {
  if (!pointer || reinterpret_cast<std::uintptr_t>(pointer) < 0x10000 || size == 0)
    return false;

  const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(pointer);
  if (size > static_cast<std::uintptr_t>(-1) - address)
    return false;

  MEMORY_BASIC_INFORMATION mbi{};
  if (VirtualQuery(pointer, &mbi, sizeof(mbi)) == 0 ||
      mbi.State != MEM_COMMIT || !IsReadableProtection(mbi.Protect)) {
    return false;
  }

  const std::uintptr_t regionStart = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
  const std::uintptr_t regionEnd = regionStart + mbi.RegionSize;
  return address >= regionStart && address + size <= regionEnd;
}

bool CopyReadableCString(const char *source, char *destination,
                         std::size_t destinationCapacity) {
  if (!source || !destination || destinationCapacity < 2)
    return false;

  MEMORY_BASIC_INFORMATION mbi{};
  if (VirtualQuery(source, &mbi, sizeof(mbi)) == 0 ||
      mbi.State != MEM_COMMIT || !IsReadableProtection(mbi.Protect)) {
    destination[0] = '\0';
    return false;
  }

  const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(source);
  const std::uintptr_t regionStart = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
  const std::uintptr_t regionEnd = regionStart + mbi.RegionSize;
  if (address < regionStart || address >= regionEnd) {
    destination[0] = '\0';
    return false;
  }

  const std::size_t available = static_cast<std::size_t>(regionEnd - address);
  const std::size_t copyLimit = (std::min)(destinationCapacity - 1, available);
  if (copyLimit == 0) {
    destination[0] = '\0';
    return false;
  }

  const void *terminator = std::memchr(source, '\0', copyLimit);
  const std::size_t length = terminator
      ? static_cast<std::size_t>(static_cast<const char *>(terminator) - source)
      : copyLimit;
  if (length == 0) {
    destination[0] = '\0';
    return false;
  }

  std::memcpy(destination, source, length);
  destination[length] = '\0';
  return true;
}

} // namespace

// Hook target for the game's internal App.DebugPrint callback.
// The patch point/calling convention match the previously tested hook.
extern "C" int __cdecl Hook_AppDebugPrint(BYTE *luaState) {
  if (!IsReadableMemory(luaState, 0x10))
    return 0;

  BYTE *stackTop = *reinterpret_cast<BYTE **>(luaState + 0x08);
  BYTE *stackBase = *reinterpret_cast<BYTE **>(luaState + 0x0C);
  const std::uintptr_t top = reinterpret_cast<std::uintptr_t>(stackTop);
  const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(stackBase);

  if (IsReadableMemory(stackBase, 12) && top > base) {
    const int typeAt4 = *reinterpret_cast<int *>(stackBase + 4);
    const int typeAt8 = *reinterpret_cast<int *>(stackBase + 8);
    if (typeAt4 == 4 || typeAt8 == 4) { // LUA_TSTRING
      BYTE *luaString = *reinterpret_cast<BYTE **>(stackBase);
      if (IsReadableMemory(luaString, 20)) {
        char message[LuaOutputs::MessageCapacity]{};
        if (CopyReadableCString(reinterpret_cast<const char *>(luaString + 16),
                                message, sizeof(message))) {
          LuaOutputs::Add("DebugPrint", message);
        }
      }
    }
  }

  return 0;
}

bool InstallDebugPrintHook(HMODULE executable) {
  if (!executable)
    return false;

  BYTE *target = reinterpret_cast<BYTE *>(executable) + RvaAppDebugPrint;
  DWORD oldProtection = 0;
  if (!VirtualProtect(target, 5, PAGE_EXECUTE_READWRITE, &oldProtection))
    return false;

  target[0] = 0xE9; // JMP rel32
  const std::uintptr_t hookAddress = reinterpret_cast<std::uintptr_t>(&Hook_AppDebugPrint);
  const std::uintptr_t jumpAddress = reinterpret_cast<std::uintptr_t>(target + 5);
  *reinterpret_cast<DWORD *>(target + 1) =
      static_cast<DWORD>(hookAddress - jumpAddress);

  DWORD ignoredProtection = 0;
  VirtualProtect(target, 5, oldProtection, &ignoredProtection);
  FlushInstructionCache(GetCurrentProcess(), target, 5);
  InterlockedExchange(&g_hookInstalled, 1);
  return true;
}

bool IsDebugPrintHookInstalled() {
  return InterlockedCompareExchange(&g_hookInstalled, 0, 0) != 0;
}
