#pragma once

#include <windows.h>

void InstallGameConsoleHooks(HMODULE executable);

void SubmitGameCommand(const char* command);

// Query one console CVAR with `get <name>`. The callback receives the parsed
// value printed by the game, or nullptr if no value was captured before timeout.
// Callbacks run from the game console/output thread.
using GameVariableQueryCallback = void (*)(const char* name,
                                           const char* value,
                                           void* userData);
bool QueryGameVariable(const char* name,
                       GameVariableQueryCallback callback,
                       void* userData);

void ProcessGameConsole();

void CaptureGameDebugOutputA(LPCSTR text);
void CaptureGameDebugOutputW(LPCWSTR text);
