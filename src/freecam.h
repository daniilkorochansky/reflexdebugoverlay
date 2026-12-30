#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef DIRECTINPUT_VERSION
#define DIRECTINPUT_VERSION 0x0800
#endif
#include <windows.h>
#include <dinput.h>

namespace Freecam {

struct Settings {
    bool initialized;
    bool enabled;
    float movementSmoothingSeconds;
    float rotationSmoothingSeconds;
    float shiftMultiplier;
};

// Installs the two verified MXReflex camera hooks. Call once after the game
// module and console hooks are available.
bool Initialize();
bool IsInitialized();
bool IsEnabled();
bool SetEnabled(bool enabled);
void Toggle();

// UI-facing settings. Smoothing = 0 means the original immediate response.
Settings GetSettings();
void SetMovementSmoothing(float seconds);
void SetRotationSmoothing(float seconds);
void SetShiftMultiplier(float multiplier);

// The overlay already owns the game-window subclass and DirectInput hooks.
// These entry points let Freecam consume the same input without installing a
// competing WndProc or a second DirectInput proxy.
void SetGameWindow(HWND window);
void OnOverlayVisibilityChanged(bool visible);
void OnWindowFocus(bool focused);
void CaptureRawInput(HRAWINPUT input, bool allowCapture);
void CaptureDirectInputState(const void* state, DWORD byteCount, bool allowCapture);
void CaptureDirectInputData(const DIDEVICEOBJECTDATA* events,
                            DWORD count,
                            DWORD objectDataSize,
                            DWORD flags,
                            bool allowCapture);

} // namespace Freecam
