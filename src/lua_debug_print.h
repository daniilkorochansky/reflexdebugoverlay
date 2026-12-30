#pragma once

#include <windows.h>

bool InstallDebugPrintHook(HMODULE executable);
bool IsDebugPrintHookInstalled();
