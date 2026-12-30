#pragma once

#include <windows.h>
#include <d3d9.h>

namespace ReflexOverlay {

// Called from the D3D render thread. ImGui is initialized lazily on the first
// visible frame, so the proxy can attach before the game's D3D device exists.
bool Render(IDirect3DDevice9 *device, HWND gameWindow);

// Forward game-window messages to the Dear ImGui Win32 backend.
bool HandleWindowMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam);

void OnDeviceLost();
void OnDeviceReset();
void ResetInputCapture();
bool WantsMouse();
bool WantsKeyboard();
RECT GetWindowBounds();
bool IsInitialized();

} // namespace ReflexOverlay
