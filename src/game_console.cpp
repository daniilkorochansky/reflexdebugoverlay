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

#include "game_console.h"
#include "lua_outputs.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

namespace {

constexpr DWORD RvaConsoleExecute   = 0x00413EB0;
constexpr DWORD RvaDevConsolePrint  = 0x004227E0;
constexpr DWORD RvaNetConsoleOutput = 0x00413E30;

std::deque<std::string> g_commandQueue;
SRWLOCK g_queueLock = SRWLOCK_INIT;
volatile LONG g_hasPendingCommands = 0;
volatile LONG g_inProcessCommand = 0;

struct PendingVariableQuery {
  bool active = false;
  char name[64]{};
  GameVariableQueryCallback callback = nullptr;
  void *userData = nullptr;
  ULONGLONG startedAt = 0;
};

PendingVariableQuery g_variableQueries[8]{};
SRWLOCK g_variableQueryLock = SRWLOCK_INIT;

void *g_devConsolePrintTrampoline = nullptr;
void *g_netConsoleOutputTrampoline = nullptr;

using OutputDebugStringA_t = void(WINAPI *)(LPCSTR);
using OutputDebugStringW_t = void(WINAPI *)(LPCWSTR);
static OutputDebugStringA_t g_origOutputDebugStringA = nullptr;
static OutputDebugStringW_t g_origOutputDebugStringW = nullptr;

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

// Возвращает длину, если указатель похож на нормальную C-строку.
// Отсекает бинарные данные/управляющие символы.
std::size_t GetValidCStringLength(const void *pointer, std::size_t maxLen = 4096) {
  if (!pointer || reinterpret_cast<std::uintptr_t>(pointer) < 0x10000)
    return 0;
  if (!IsReadableMemory(pointer, 1))
    return 0;

  const unsigned char *p = static_cast<const unsigned char *>(pointer);
  for (std::size_t i = 0; i < maxLen; ++i) {
    if (!IsReadableMemory(p + i, 1))
      return 0;
    const unsigned char c = p[i];
    if (c == 0)
      return i;
    if (c == 0x7F)
      return 0;
    if (c < 0x20 && c != '\t' && c != '\r' && c != '\n')
      return 0;
  }
  return 0;
}

void AddMultilineOutput(const char *source, std::size_t length, const char *tag) {
  if (!source || length == 0)
    return;

  std::size_t start = 0;
  while (start < length) {
    std::size_t end = start;
    while (end < length && source[end] != '\r' && source[end] != '\n')
      ++end;

    std::size_t lineLen = end - start;
    while (lineLen > 0 &&
           (source[start + lineLen - 1] == ' ' || source[start + lineLen - 1] == '\t')) {
      --lineLen;
    }
    if (lineLen > 0) {
      std::string line(source + start, lineLen);
      LuaOutputs::Add(tag, line.c_str());
    }

    while (end < length && (source[end] == '\r' || source[end] == '\n'))
      ++end;
    start = end;
  }
}

void AddCandidateString(const void *pointer, const char *tag) {
  const std::size_t len = GetValidCStringLength(pointer);
  if (len == 0)
    return;

 
  if (len == 3 && std::memcmp(pointer, "TW?", 3) == 0)
    return;

  AddMultilineOutput(static_cast<const char *>(pointer), len, tag);
}

const void *PickBestString(const void *a, const void *b, const void *c, const void *d) {
  const void *candidates[4] = {a, b, c, d};
  const void *best = nullptr;
  std::size_t bestLen = 0;

  for (const void *cand : candidates) {
    std::size_t len = GetValidCStringLength(cand);
    if (len == 3 && cand && std::memcmp(cand, "TW?", 3) == 0)
      len = 0;
    if (len > bestLen) {
      bestLen = len;
      best = cand;
    }
  }
  return best;
}

int ModRmLength(const BYTE *p, int remaining) {
  if (remaining < 1) return 0;
  const BYTE modrm = p[0];
  const int mod = (modrm >> 6) & 3;
  const int rm = modrm & 7;
  int len = 1;

  if (mod != 3) {
    if (rm == 4) {
      if (remaining < 2) return 0;
      ++len;
      const BYTE sib = p[1];
      const int base = sib & 7;
      if (mod == 0 && base == 5) len += 4;
    } else if (mod == 0 && rm == 5) {
      len += 4;
    }
    if (mod == 1) len += 1;
    else if (mod == 2) len += 4;
  }
  return len <= remaining ? len : 0;
}

int DecodePrologueInstruction(const BYTE *p, int remaining, bool *hasRelBranch) {
  int pos = 0;
  bool operand16 = false;
  bool address16 = false;

  while (pos < remaining) {
    const BYTE b = p[pos];
    if (b == 0x66) { operand16 = true; ++pos; continue; }
    if (b == 0x67) { address16 = true; ++pos; continue; }
    if (b == 0x64 || b == 0x65 || b == 0x2E || b == 0x36 || b == 0x3E ||
        b == 0x26 || b == 0xF0 || b == 0xF2 || b == 0xF3) {
      ++pos; continue;
    }
    break;
  }
  if (pos >= remaining) return 0;

  const BYTE op = p[pos];
  const BYTE *q = p + pos + 1;
  int rem = remaining - (pos + 1);

  if ((op >= 0x50 && op <= 0x5F) || op == 0x90 || op == 0x98 || op == 0x99 ||
      op == 0x9C || op == 0x9D || op == 0xC3 || op == 0xC9 || op == 0xCC ||
      op == 0xF4 || op == 0xF5 || op == 0xF8 || op == 0xF9 || op == 0xFC ||
      op == 0xFD || (op >= 0xA4 && op <= 0xA7) || (op >= 0xAA && op <= 0xAF)) {
    return pos + 1;
  }
  if (op == 0x6A) return pos + 2;
  if (op == 0x68) return pos + 5;
  if (op == 0xE8 || op == 0xE9) { *hasRelBranch = true; return pos + 5; }
  if (op == 0xEB || (op >= 0x70 && op <= 0x7F) || (op >= 0xE0 && op <= 0xE3)) {
    *hasRelBranch = true; return pos + 2;
  }
  if (op == 0x0F) {
    if (rem < 1) return 0;
    const BYTE op2 = q[0];
    if (op2 >= 0x80 && op2 <= 0x8F) { *hasRelBranch = true; return pos + 6; }
    if (op2 == 0xAF || op2 == 0xB6 || op2 == 0xB7 || op2 == 0xBE || op2 == 0xBF ||
        op2 == 0x84 || op2 == 0x85) {
      const int m = ModRmLength(q + 1, rem - 1);
      return m ? pos + 2 + m : 0;
    }
    return 0;
  }
  if (op == 0x04 || op == 0x0C || op == 0x14 || op == 0x1C || op == 0x24 ||
      op == 0x2C || op == 0x34 || op == 0x3C || op == 0xA8 || (op >= 0xB0 && op <= 0xB7)) {
    return pos + 2;
  }
  if (op == 0x05 || op == 0x0D || op == 0x15 || op == 0x1D || op == 0x25 ||
      op == 0x2D || op == 0x35 || op == 0x3D || op == 0xB8 || op == 0xB9 ||
      op == 0xBA || op == 0xBB || op == 0xBC || op == 0xBD || op == 0xBE ||
      op == 0xBF || op == 0xA0 || op == 0xA1 || op == 0xA2 || op == 0xA3) {
    return pos + (address16 ? 3 : 5);
  }
  if (op == 0xC2 || op == 0xCA) return pos + 3;
  if (op == 0xC8) return pos + 4;
  if (op == 0x80 || op == 0x82 || op == 0x83) {
    const int m = ModRmLength(q, rem);
    return m ? pos + 1 + m + 1 : 0;
  }
  if (op == 0x81) {
    const int m = ModRmLength(q, rem);
    return m ? pos + 1 + m + (operand16 ? 2 : 4) : 0;
  }
  if (op == 0xC6) {
    const int m = ModRmLength(q, rem);
    return m ? pos + 1 + m + 1 : 0;
  }
  if (op == 0xC7) {
    const int m = ModRmLength(q, rem);
    return m ? pos + 1 + m + (operand16 ? 2 : 4) : 0;
  }
  if (op == 0x69) {
    const int m = ModRmLength(q, rem);
    return m ? pos + 1 + m + (operand16 ? 2 : 4) : 0;
  }
  if (op == 0x6B) {
    const int m = ModRmLength(q, rem);
    return m ? pos + 1 + m + 1 : 0;
  }
  if (op == 0xF6) {
    const int m = ModRmLength(q, rem);
    if (!m) return 0;
    const BYTE reg = (q[0] >> 3) & 7;
    return pos + 1 + m + ((reg == 0 || reg == 1) ? 1 : 0);
  }
  if (op == 0xF7) {
    const int m = ModRmLength(q, rem);
    if (!m) return 0;
    const BYTE reg = (q[0] >> 3) & 7;
    return pos + 1 + m + ((reg == 0 || reg == 1) ? (operand16 ? 2 : 4) : 0);
  }
  if ((op >= 0x00 && op <= 0x03) || (op >= 0x08 && op <= 0x0B) ||
      (op >= 0x10 && op <= 0x13) || (op >= 0x18 && op <= 0x1B) ||
      (op >= 0x20 && op <= 0x23) || (op >= 0x28 && op <= 0x2B) ||
      (op >= 0x30 && op <= 0x33) || (op >= 0x38 && op <= 0x3B) ||
      (op >= 0x84 && op <= 0x8B) || op == 0x8D || op == 0x8F ||
      (op >= 0xD0 && op <= 0xD3) || (op >= 0xD8 && op <= 0xDF) ||
      op == 0xFE || op == 0xFF) {
    const int m = ModRmLength(q, rem);
    return m ? pos + 1 + m : 0;
  }
  return 0;
}

int GetSafePatchLength(const BYTE *target) {
  int total = 0;
  bool hasRelBranch = false;
  while (total < 5) {
    const int len = DecodePrologueInstruction(target + total, 16, &hasRelBranch);
    if (len <= 0 || hasRelBranch)
      return 0;
    total += len;
  }
  return total;
}

bool InstallTrampolineHook(void *target, void *detour, void **outTrampoline) {
  if (!target || !detour || !outTrampoline)
    return false;

  BYTE *pTarget = static_cast<BYTE *>(target);
  const int patchLen = GetSafePatchLength(pTarget);
  if (patchLen < 5 || patchLen > 16)
    return false;

  BYTE *trampoline = static_cast<BYTE *>(
      VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
  if (!trampoline)
    return false;

  std::memcpy(trampoline, pTarget, patchLen);

  const std::uintptr_t backAddr = reinterpret_cast<std::uintptr_t>(pTarget + patchLen);
  const std::uintptr_t trampBack = reinterpret_cast<std::uintptr_t>(trampoline + patchLen);
  trampoline[patchLen] = 0xE9;
  *reinterpret_cast<DWORD *>(trampoline + patchLen + 1) =
      static_cast<DWORD>(backAddr - (trampBack + 5));

  DWORD oldProtect = 0;
  if (!VirtualProtect(pTarget, patchLen, PAGE_EXECUTE_READWRITE, &oldProtect)) {
    VirtualFree(trampoline, 0, MEM_RELEASE);
    return false;
  }

  pTarget[0] = 0xE9;
  const std::uintptr_t jmpFrom = reinterpret_cast<std::uintptr_t>(pTarget);
  const std::uintptr_t jmpTo = reinterpret_cast<std::uintptr_t>(detour);
  *reinterpret_cast<DWORD *>(pTarget + 1) =
      static_cast<DWORD>(jmpTo - (jmpFrom + 5));
  for (int i = 5; i < patchLen; ++i)
    pTarget[i] = 0x90;

  DWORD ignored = 0;
  VirtualProtect(pTarget, patchLen, oldProtect, &ignored);
  FlushInstructionCache(GetCurrentProcess(), pTarget, patchLen);

  *outTrampoline = trampoline;
  return true;
}

bool PatchImportByNameLocal(HMODULE module, const char *dllName,
                            const char *funcName, void *replacement,
                            void **original) {
  if (!module || !dllName || !funcName || !replacement || !original)
    return false;

  BYTE *base = reinterpret_cast<BYTE *>(module);
  auto *dos = reinterpret_cast<IMAGE_DOS_HEADER *>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE)
    return false;

  auto *nt = reinterpret_cast<IMAGE_NT_HEADERS32 *>(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE ||
      nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC)
    return false;

  const IMAGE_DATA_DIRECTORY imports =
      nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  if (imports.VirtualAddress == 0 || imports.Size == 0)
    return false;

  auto *desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR *>(base + imports.VirtualAddress);
  for (; desc->Name != 0; ++desc) {
    const char *dll = reinterpret_cast<const char *>(base + desc->Name);
    if (_stricmp(dll, dllName) != 0)
      continue;

    auto *iat = reinterpret_cast<IMAGE_THUNK_DATA32 *>(base + desc->FirstThunk);
    if (desc->OriginalFirstThunk != 0) {
      auto *names = reinterpret_cast<IMAGE_THUNK_DATA32 *>(base + desc->OriginalFirstThunk);
      for (; names->u1.AddressOfData != 0; ++names, ++iat) {
        if (IMAGE_SNAP_BY_ORDINAL32(names->u1.Ordinal))
          continue;
        auto *byName = reinterpret_cast<IMAGE_IMPORT_BY_NAME *>(base + names->u1.AddressOfData);
        if (std::strcmp(reinterpret_cast<const char *>(byName->Name), funcName) == 0) {
          void **slot = reinterpret_cast<void **>(&iat->u1.Function);
          if (*slot == replacement)
            return true;
          DWORD oldProt = 0;
          if (!VirtualProtect(slot, sizeof(void *), PAGE_EXECUTE_READWRITE, &oldProt))
            return false;
          if (!*original)
            *original = *slot;
          InterlockedExchangePointer(reinterpret_cast<PVOID volatile *>(slot), replacement);
          DWORD ignored = 0;
          VirtualProtect(slot, sizeof(void *), oldProt, &ignored);
          return true;
        }
      }
    } else {
      HMODULE mod = GetModuleHandleA(dllName);
      FARPROC proc = mod ? GetProcAddress(mod, funcName) : nullptr;
      if (!proc)
        continue;
      for (; iat->u1.Function != 0; ++iat) {
        void **slot = reinterpret_cast<void **>(&iat->u1.Function);
        if (*slot == reinterpret_cast<void *>(proc)) {
          DWORD oldProt = 0;
          if (!VirtualProtect(slot, sizeof(void *), PAGE_EXECUTE_READWRITE, &oldProt))
            return false;
          if (!*original)
            *original = *slot;
          InterlockedExchangePointer(reinterpret_cast<PVOID volatile *>(slot), replacement);
          DWORD ignored = 0;
          VirtualProtect(slot, sizeof(void *), oldProt, &ignored);
          return true;
        }
      }
    }
  }
  return false;
}

bool IsVariableNameChar(char c) {
  const unsigned char value = static_cast<unsigned char>(c);
  return (value >= 'a' && value <= 'z') ||
         (value >= 'A' && value <= 'Z') ||
         (value >= '0' && value <= '9') || value == '_';
}

const char *FindInsensitive(const char *text, const char *needle) {
  if (!text || !needle || !*needle)
    return nullptr;
  const size_t needleLength = std::strlen(needle);
  for (const char *cursor = text; *cursor; ++cursor) {
    if (_strnicmp(cursor, needle, needleLength) == 0)
      return cursor;
  }
  return nullptr;
}

bool TryExtractVariableValue(const char *line, const char *name,
                             char *value, size_t valueCapacity) {
  if (!line || !name || !*name || !value || valueCapacity < 2)
    return false;

  const size_t nameLength = std::strlen(name);
  const char *match = line;
  while ((match = FindInsensitive(match, name)) != nullptr) {
    const bool leftBoundary = match == line ||
        !IsVariableNameChar(match[-1]);
    const char afterName = match[nameLength];
    const bool rightBoundary = afterName == '\0' ||
        !IsVariableNameChar(afterName);
    if (leftBoundary && rightBoundary)
      break;
    ++match;
  }
  if (!match)
    return false;

  const char *cursor = match + nameLength;
  while (*cursor == ' ' || *cursor == '\t' || *cursor == '"' || *cursor == '\'')
    ++cursor;

  if (*cursor == '=' || *cursor == ':') {
    ++cursor;
  } else if (cursor[0] != '\0' && cursor[1] != '\0' &&
             _strnicmp(cursor, "is", 2) == 0 &&
             !IsVariableNameChar(cursor[2])) {
    cursor += 2;
  }

  while (*cursor == ' ' || *cursor == '\t' || *cursor == '"' ||
         *cursor == '\'' || *cursor == '[' || *cursor == '(')
    ++cursor;

  char *end = nullptr;
  (void)std::strtod(cursor, &end);
  if (end == cursor || !end)
    return false;

  const size_t length = static_cast<size_t>(end - cursor);
  if (length == 0 || length >= valueCapacity)
    return false;
  std::memcpy(value, cursor, length);
  value[length] = '\0';
  return true;
}

void DispatchVariableQueryLine(const char *line) {
  if (!line || !*line)
    return;

  struct Completion {
    char name[64]{};
    char value[64]{};
    GameVariableQueryCallback callback = nullptr;
    void *userData = nullptr;
  } completions[8]{};
  size_t completionCount = 0;

  AcquireSRWLockExclusive(&g_variableQueryLock);
  for (PendingVariableQuery &query : g_variableQueries) {
    if (!query.active || !query.callback || completionCount >= 8)
      continue;
    char parsedValue[64]{};
    if (!TryExtractVariableValue(line, query.name, parsedValue, sizeof(parsedValue)))
      continue;

    Completion &completion = completions[completionCount++];
    strncpy_s(completion.name, query.name, _TRUNCATE);
    strncpy_s(completion.value, parsedValue, _TRUNCATE);
    completion.callback = query.callback;
    completion.userData = query.userData;
    query = PendingVariableQuery{};
  }
  ReleaseSRWLockExclusive(&g_variableQueryLock);

  for (size_t i = 0; i < completionCount; ++i) {
    completions[i].callback(completions[i].name,
                            completions[i].value,
                            completions[i].userData);
  }
}

void DispatchVariableQueryText(const char *text, size_t length) {
  if (!text || length == 0)
    return;
  std::string line;
  line.reserve(length);
  for (size_t i = 0; i < length; ++i) {
    const char c = text[i];
    if (c == '\r' || c == '\n') {
      if (!line.empty()) {
        DispatchVariableQueryLine(line.c_str());
        line.clear();
      }
    } else {
      line.push_back(c);
    }
  }
  if (!line.empty())
    DispatchVariableQueryLine(line.c_str());
}

void ExpireVariableQueries() {
  struct Expired {
    char name[64]{};
    GameVariableQueryCallback callback = nullptr;
    void *userData = nullptr;
  } expired[8]{};
  size_t expiredCount = 0;
  const ULONGLONG now = GetTickCount64();

  AcquireSRWLockExclusive(&g_variableQueryLock);
  for (PendingVariableQuery &query : g_variableQueries) {
    if (!query.active || !query.callback ||
        static_cast<ULONGLONG>(now - query.startedAt) < 2500u)
      continue;
    Expired &item = expired[expiredCount++];
    strncpy_s(item.name, query.name, _TRUNCATE);
    item.callback = query.callback;
    item.userData = query.userData;
    query = PendingVariableQuery{};
  }
  ReleaseSRWLockExclusive(&g_variableQueryLock);

  for (size_t i = 0; i < expiredCount; ++i)
    expired[i].callback(expired[i].name, nullptr, expired[i].userData);
}

} // namespace

extern "C" void __cdecl OnDevConsolePrintCaptured(void* ecxVal, void* edxVal,
    void* stackArg1, void* stackArg2) {
    (void)ecxVal;
    (void)edxVal;

    auto tryCandidate = [](const void* ptr) -> bool {
        if (!ptr)
            return false;

        const std::size_t len = GetValidCStringLength(ptr);
        if (len == 0)
            return false;

        if (len == 3 && std::memcmp(ptr, "TW?", 3) == 0)
            return false;

        DispatchVariableQueryText(static_cast<const char*>(ptr), len);
        AddMultilineOutput(static_cast<const char*>(ptr), len, "Console");
        return true;
        };

 
    if (tryCandidate(stackArg2))
        return;


    tryCandidate(stackArg1);
}


extern "C" void __cdecl OnNetConsoleOutputCaptured(void* ecxVal, void* edxVal,
    void* stackArg1, void* stackArg2) {
    (void)edxVal;
    (void)stackArg2;

    auto tryCandidate = [](const void* ptr) -> bool {
        if (!ptr)
            return false;

        const std::size_t len = GetValidCStringLength(ptr);
        if (len == 0)
            return false;

        if (len == 3 && std::memcmp(ptr, "TW?", 3) == 0)
            return false;

        DispatchVariableQueryText(static_cast<const char*>(ptr), len);
        AddMultilineOutput(static_cast<const char*>(ptr), len, "Console");
        return true;
        };

    if (tryCandidate(stackArg1))
        return;
    tryCandidate(ecxVal);
}

extern "C" void __declspec(naked) Hook_DevConsolePrint() {
    __asm {
        pushfd
        pushad
 
        sub esp, 16
        mov eax, dword ptr[esp + 40]; ECX
        mov dword ptr[esp + 0], eax
        mov eax, dword ptr[esp + 36]; EDX
        mov dword ptr[esp + 4], eax
        mov eax, dword ptr[esp + 56]; stackArg1
        mov dword ptr[esp + 8], eax
        mov eax, dword ptr[esp + 60]; stackArg2
        mov dword ptr[esp + 12], eax
        call OnDevConsolePrintCaptured
        add esp, 16
        popad
        popfd
        jmp dword ptr[g_devConsolePrintTrampoline]
    }
}

extern "C" void __declspec(naked) Hook_NetConsoleOutput() {
    __asm {
        pushfd
        pushad
        sub esp, 16
        mov eax, dword ptr[esp + 40]; ECX
        mov dword ptr[esp + 0], eax
        mov eax, dword ptr[esp + 36]; EDX
        mov dword ptr[esp + 4], eax
        mov eax, dword ptr[esp + 56]; stackArg1
        mov dword ptr[esp + 8], eax
        mov eax, dword ptr[esp + 60]; stackArg2
        mov dword ptr[esp + 12], eax
        call OnNetConsoleOutputCaptured
        add esp, 16
        popad
        popfd
        jmp dword ptr[g_netConsoleOutputTrampoline]
    }
}


static void WINAPI Hook_OutputDebugStringA(LPCSTR lpOutputString) {
  CaptureGameDebugOutputA(lpOutputString);
  if (g_origOutputDebugStringA)
    g_origOutputDebugStringA(lpOutputString);
}

static void WINAPI Hook_OutputDebugStringW(LPCWSTR lpOutputString) {
  CaptureGameDebugOutputW(lpOutputString);
  if (g_origOutputDebugStringW)
    g_origOutputDebugStringW(lpOutputString);
}

void InstallGameConsoleHooks(HMODULE executable) {
  if (!executable)
    return;

  BYTE *base = reinterpret_cast<BYTE *>(executable);
  (void)InstallTrampolineHook(base + RvaDevConsolePrint,
                              reinterpret_cast<void *>(&Hook_DevConsolePrint),
                              &g_devConsolePrintTrampoline);
  (void)InstallTrampolineHook(base + RvaNetConsoleOutput,
                              reinterpret_cast<void *>(&Hook_NetConsoleOutput),
                              &g_netConsoleOutputTrampoline);
  (void)PatchImportByNameLocal(executable, "kernel32.dll", "OutputDebugStringA",
                               reinterpret_cast<void *>(&Hook_OutputDebugStringA),
                               reinterpret_cast<void **>(&g_origOutputDebugStringA));
  (void)PatchImportByNameLocal(executable, "kernel32.dll", "OutputDebugStringW",
                               reinterpret_cast<void *>(&Hook_OutputDebugStringW),
                               reinterpret_cast<void **>(&g_origOutputDebugStringW));
}

void SubmitGameCommand(const char *command) {
  if (!command || !*command)
    return;

  std::string cmd(command);
  const size_t first = cmd.find_first_not_of(" \t\r\n");
  if (first == std::string::npos)
    return;
  const size_t last = cmd.find_last_not_of(" \t\r\n");
  cmd = cmd.substr(first, last - first + 1);

  {
    AcquireSRWLockExclusive(&g_queueLock);
    g_commandQueue.push_back(cmd);
    ReleaseSRWLockExclusive(&g_queueLock);
  }
  InterlockedExchange(&g_hasPendingCommands, 1);
  LuaOutputs::Add("Command", cmd.c_str());
}

bool QueryGameVariable(const char *name,
                       GameVariableQueryCallback callback,
                       void *userData) {
  if (!name || !*name || !callback || std::strlen(name) >= sizeof(g_variableQueries[0].name))
    return false;
  for (const char *p = name; *p; ++p) {
    if (!IsVariableNameChar(*p))
      return false;
  }

  bool stored = false;
  AcquireSRWLockExclusive(&g_variableQueryLock);
  for (PendingVariableQuery &query : g_variableQueries) {
    if (query.active && _stricmp(query.name, name) == 0) {
      ReleaseSRWLockExclusive(&g_variableQueryLock);
      return false;
    }
  }
  for (PendingVariableQuery &query : g_variableQueries) {
    if (!query.active) {
      query.active = true;
      strncpy_s(query.name, name, _TRUNCATE);
      query.callback = callback;
      query.userData = userData;
      query.startedAt = GetTickCount64();
      stored = true;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_variableQueryLock);
  if (!stored)
    return false;

  char command[96]{};
  const int written = std::snprintf(command, sizeof(command), "get %s", name);
  if (written <= 0 || static_cast<size_t>(written) >= sizeof(command)) {
    AcquireSRWLockExclusive(&g_variableQueryLock);
    for (PendingVariableQuery &query : g_variableQueries) {
      if (query.active && _stricmp(query.name, name) == 0) {
        query = PendingVariableQuery{};
        break;
      }
    }
    ReleaseSRWLockExclusive(&g_variableQueryLock);
    return false;
  }
  SubmitGameCommand(command);
  return true;
}

void ProcessGameConsole() {
  ExpireVariableQueries();
  if (InterlockedCompareExchange(&g_hasPendingCommands, 0, 0) == 0)
    return;
  if (InterlockedCompareExchange(&g_inProcessCommand, 1, 0) != 0)
    return;

  std::string cmd;
  bool hasCmd = false;
  {
    AcquireSRWLockExclusive(&g_queueLock);
    if (!g_commandQueue.empty()) {
      cmd = std::move(g_commandQueue.front());
      g_commandQueue.pop_front();
      hasCmd = true;
    }
    if (g_commandQueue.empty())
      InterlockedExchange(&g_hasPendingCommands, 0);
    ReleaseSRWLockExclusive(&g_queueLock);
  }

  if (hasCmd && !cmd.empty()) {
    HMODULE exe = GetModuleHandleA(nullptr);
    BYTE *base = reinterpret_cast<BYTE *>(exe);
    using ConsoleExecute_t = void(__cdecl *)(const char *);
    auto execute = reinterpret_cast<ConsoleExecute_t>(base + RvaConsoleExecute);
    execute(cmd.c_str());
  }

  InterlockedExchange(&g_inProcessCommand, 0);
}

void CaptureGameDebugOutputA(LPCSTR text) {
  if (!text || !*text)
    return;
  if (std::strstr(text, "[ReflexDebugOverlay]") != nullptr)
    return;
  const std::size_t len = GetValidCStringLength(text);
  if (len > 0)
    AddMultilineOutput(text, len, "DebugOut");
}

void CaptureGameDebugOutputW(LPCWSTR text) {
  if (!text || !*text)
    return;
  if (wcsstr(text, L"[ReflexDebugOverlay]") != nullptr)
    return;

  const int needed = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  if (needed <= 1)
    return;

  std::vector<char> utf8(static_cast<size_t>(needed));
  const int written = WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8.data(), needed, nullptr, nullptr);
  if (written <= 1)
    return;

  AddMultilineOutput(utf8.data(), static_cast<size_t>(written - 1), "DebugOut");
}