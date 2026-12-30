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

#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>

#include "freecam.h"
#include "game_console.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace Freecam {
namespace {

constexpr uintptr_t kPreferredImageBase = 0x00400000u;
constexpr uintptr_t kFPCameraUpdateVA = 0x00642680u;
constexpr uintptr_t kCameraTransformVA = 0x0063DEE0u;
constexpr size_t kFPCameraPatchLength = 6;
constexpr size_t kTransformPatchLength = 5;
constexpr float kMouseSensitivity = 0.0025f;
constexpr float kBaseMoveSpeed = 25.0f;
constexpr float kMinimumSmoothingSeconds = 0.06f;
constexpr float kMaximumSmoothingSeconds = 1.50f;

using FPCamUpdate_t = void(__thiscall*)(void* cameraThis, float deltaTime);
static FPCamUpdate_t g_OriginalUpdate = nullptr;
static uint8_t* g_UpdateTrampoline = nullptr;
static uint8_t* g_TransformTrampoline = nullptr;

static volatile LONG g_InitializeState = 0; // 0=not started, 1=ready, 2=installing, -1=failed
static volatile LONG g_Enabled = 0;
static volatile LONG g_InputActive = 0;
static volatile LONG g_CursorCaptured = 0;
static volatile LONG g_OverlayVisible = 0;
static volatile LONG g_HasFocus = 1;
static HWND g_GameWindow = nullptr;

static volatile LONG g_MouseDeltaX = 0;
static volatile LONG g_MouseDeltaY = 0;
static volatile LONG g_LastRawInputDeltaTick = 0;
static volatile LONG g_LastDirectInputDeltaTick = 0;
static volatile LONG g_LastMouseStatePollTick = 0;

static RECT g_PreviousClipRect{};
static bool g_HadPreviousClipRect = false;
static LONG g_ShowCursorCalls = 0;

// Settings are shared by the ImGui render thread and the camera update thread.
static volatile LONG g_MovementSmoothingBits = 0;
static volatile LONG g_RotationSmoothingBits = 0;
static volatile LONG g_ShiftMultiplierBits = 0;

// Camera state is only accessed by the game camera thread.
static float g_Position[3]{};
static float g_Yaw = 0.0f;
static float g_Pitch = 0.0f;
static float g_TargetYaw = 0.0f;
static float g_TargetPitch = 0.0f;
static float g_YawVelocity = 0.0f;
static float g_PitchVelocity = 0.0f;
static float g_MoveVelocity[3]{};
static float g_MoveAcceleration[3]{};
static bool g_StateInitialized = false;
static void* g_ActiveCameraThis = nullptr;
static float g_ActiveFrameDt = 1.0f / 60.0f;

static bool IsFinite(float value) {
    return std::isfinite(value) != 0;
}

static float LoadSetting(const volatile LONG& bits) {
    const LONG raw = InterlockedCompareExchange(
        const_cast<volatile LONG*>(&bits), 0, 0);
    float value = 0.0f;
    std::memcpy(&value, &raw, sizeof(value));
    return value;
}

static void StoreSetting(volatile LONG& bits, float value) {
    LONG raw = 0;
    std::memcpy(&raw, &value, sizeof(raw));
    InterlockedExchange(&bits, raw);
}

static bool IsReadableRange(const void* address, size_t size) {
    if (!address || size == 0)
        return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(address, &mbi, sizeof(mbi)) != sizeof(mbi))
        return false;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_GUARD) != 0 ||
        (mbi.Protect & 0xFF) == PAGE_NOACCESS)
        return false;
    const uintptr_t begin = reinterpret_cast<uintptr_t>(address);
    const uintptr_t regionBegin = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
    const uintptr_t regionEnd = regionBegin + mbi.RegionSize;
    return begin >= regionBegin && begin <= regionEnd && size <= regionEnd - begin;
}

static bool IsGameForeground() {
    const HWND foreground = GetForegroundWindow();
    if (!foreground)
        return false;
    DWORD processId = 0;
    GetWindowThreadProcessId(foreground, &processId);
    return processId == GetCurrentProcessId();
}

static bool IsRecentTick(LONG tick, ULONGLONG now, DWORD maxAgeMs) {
    return tick != 0 && static_cast<DWORD>(now - static_cast<DWORD>(tick)) <= maxAgeMs;
}

static bool WasRawInputDeltaSeenRecently() {
    return IsRecentTick(
        InterlockedCompareExchange(&g_LastRawInputDeltaTick, 0, 0),
        GetTickCount64(), 30u);
}

static bool WasDirectInputDeltaSeenRecently() {
    return IsRecentTick(
        InterlockedCompareExchange(&g_LastDirectInputDeltaTick, 0, 0),
        GetTickCount64(), 30u);
}

static bool WasMouseStatePolledRecently() {
    const LONG last = InterlockedCompareExchange(&g_LastMouseStatePollTick, 0, 0);
    return last != 0 &&
        static_cast<DWORD>(GetTickCount64() - static_cast<DWORD>(last)) <= 50u;
}

static void AddMouseDelta(LONG dx, LONG dy) {
    if (dx)
        InterlockedExchangeAdd(&g_MouseDeltaX, dx);
    if (dy)
        InterlockedExchangeAdd(&g_MouseDeltaY, dy);
}

static void ClearMouseInput() {
    InterlockedExchange(&g_MouseDeltaX, 0);
    InterlockedExchange(&g_MouseDeltaY, 0);
    InterlockedExchange(&g_LastRawInputDeltaTick, 0);
    InterlockedExchange(&g_LastDirectInputDeltaTick, 0);
    InterlockedExchange(&g_LastMouseStatePollTick, 0);
}

static bool CaptureCursorForGame() {
    HWND window = g_GameWindow;
    if (!window || !IsWindow(window) || !IsGameForeground())
        return false;

    RECT client{};
    if (!GetClientRect(window, &client))
        return false;
    POINT topLeft{ client.left, client.top };
    POINT bottomRight{ client.right, client.bottom };
    if (!ClientToScreen(window, &topLeft) || !ClientToScreen(window, &bottomRight))
        return false;

    RECT screenRect{ topLeft.x, topLeft.y, bottomRight.x, bottomRight.y };
    if (screenRect.right - screenRect.left < 4 || screenRect.bottom - screenRect.top < 4)
        return false;

    g_HadPreviousClipRect = GetClipCursor(&g_PreviousClipRect) != FALSE;
    if (!ClipCursor(&screenRect))
        return false;

    g_ShowCursorCalls = 0;
    int showCount = ShowCursor(FALSE);
    ++g_ShowCursorCalls;
    while (showCount >= 0 && g_ShowCursorCalls < 16) {
        showCount = ShowCursor(FALSE);
        ++g_ShowCursorCalls;
    }

    InterlockedExchange(&g_CursorCaptured, 1);
    return true;
}

static void ReleaseCursorCapture() {
    if (InterlockedExchange(&g_CursorCaptured, 0) == 0)
        return;

    if (g_HadPreviousClipRect)
        ClipCursor(&g_PreviousClipRect);
    else
        ClipCursor(nullptr);
    g_HadPreviousClipRect = false;

    while (g_ShowCursorCalls > 0) {
        ShowCursor(TRUE);
        --g_ShowCursorCalls;
    }
}

static void UpdateInputAccess() {
    const bool shouldAcceptInput =
        InterlockedCompareExchange(&g_Enabled, 0, 0) != 0 &&
        InterlockedCompareExchange(&g_OverlayVisible, 0, 0) == 0 &&
        InterlockedCompareExchange(&g_HasFocus, 0, 0) != 0 &&
        IsGameForeground();

    InterlockedExchange(&g_InputActive, shouldAcceptInput ? 1 : 0);
    if (shouldAcceptInput) {
        if (InterlockedCompareExchange(&g_CursorCaptured, 0, 0) == 0)
            CaptureCursorForGame();
    } else {
        ReleaseCursorCapture();
    }
}

static void CriticallyDampedStep(float& current, float target,
                                 float& velocity, float smoothingSeconds,
                                 float dt) {
    if (smoothingSeconds <= 0.001f) {
        current = target;
        velocity = 0.0f;
        return;
    }

    const float tau = (std::max)(kMinimumSmoothingSeconds,
                                 (std::min)(smoothingSeconds, kMaximumSmoothingSeconds));
    const float omega = 2.0f / tau;
    const float offset = current - target;
    const float exponential = std::exp(-omega * dt);
    const float temporary = (velocity + omega * offset) * dt;
    current = target + (offset + temporary) * exponential;
    velocity = (velocity - omega * temporary) * exponential;
}

static void ResetInertia() {
    g_YawVelocity = 0.0f;
    g_PitchVelocity = 0.0f;
    for (int i = 0; i < 3; ++i) {
        g_MoveVelocity[i] = 0.0f;
        g_MoveAcceleration[i] = 0.0f;
    }
}

static bool InitializeFromTransform(const float* matrix) {
    if (!IsReadableRange(matrix, sizeof(float) * 16u))
        return false;

    const float px = matrix[12];
    const float py = matrix[13];
    const float pz = matrix[14];
    float fx = matrix[8];
    float fy = matrix[9];
    float fz = matrix[10];
    if (!IsFinite(px) || !IsFinite(py) || !IsFinite(pz) ||
        !IsFinite(fx) || !IsFinite(fy) || !IsFinite(fz))
        return false;

    const float length = std::sqrt(fx * fx + fy * fy + fz * fz);
    if (!IsFinite(length) || length < 0.0001f)
        return false;
    fx /= length;
    fy /= length;
    fz /= length;

    g_Position[0] = px;
    g_Position[1] = py;
    g_Position[2] = pz;
    g_Yaw = std::atan2(fx, fz);
    if (fy > 1.0f) fy = 1.0f;
    if (fy < -1.0f) fy = -1.0f;
    g_Pitch = std::asin(fy);
    g_TargetYaw = g_Yaw;
    g_TargetPitch = g_Pitch;
    ResetInertia();
    g_StateInitialized = true;
    return true;
}

static void UpdateMovement(float dt) {
    if (!IsFinite(dt) || dt <= 0.0f || dt > 0.2f)
        dt = 1.0f / 60.0f;
    dt = (std::min)(dt, 0.1f);

    const bool inputActive =
        InterlockedCompareExchange(&g_InputActive, 0, 0) != 0;

    LONG dx = 0;
    LONG dy = 0;
    if (inputActive) {
        dx = InterlockedExchange(&g_MouseDeltaX, 0);
        dy = InterlockedExchange(&g_MouseDeltaY, 0);
        g_TargetYaw += static_cast<float>(dx) * kMouseSensitivity;
        g_TargetPitch -= static_cast<float>(dy) * kMouseSensitivity;
        if (g_TargetPitch > 1.55f) g_TargetPitch = 1.55f;
        if (g_TargetPitch < -1.55f) g_TargetPitch = -1.55f;
    } else {
        InterlockedExchange(&g_MouseDeltaX, 0);
        InterlockedExchange(&g_MouseDeltaY, 0);
    }

    const float rotationSmoothing = LoadSetting(g_RotationSmoothingBits);
    CriticallyDampedStep(g_Yaw, g_TargetYaw, g_YawVelocity,
                         rotationSmoothing, dt);
    CriticallyDampedStep(g_Pitch, g_TargetPitch, g_PitchVelocity,
                         rotationSmoothing, dt);

    float desired[3]{};
    if (inputActive) {
        const float moveForward[3] = {
            std::sin(g_Yaw), 0.0f, std::cos(g_Yaw)
        };
        const float moveRight[3] = {
            std::cos(g_Yaw), 0.0f, -std::sin(g_Yaw)
        };

        if ((GetAsyncKeyState('I') & 0x8000) != 0) {
            for (int i = 0; i < 3; ++i) desired[i] += moveForward[i];
        }
        if ((GetAsyncKeyState('K') & 0x8000) != 0) {
            for (int i = 0; i < 3; ++i) desired[i] -= moveForward[i];
        }
        if ((GetAsyncKeyState('L') & 0x8000) != 0) {
            for (int i = 0; i < 3; ++i) desired[i] += moveRight[i];
        }
        if ((GetAsyncKeyState('J') & 0x8000) != 0) {
            for (int i = 0; i < 3; ++i) desired[i] -= moveRight[i];
        }
        if ((GetAsyncKeyState('O') & 0x8000) != 0) desired[1] += 1.0f;
        if ((GetAsyncKeyState('U') & 0x8000) != 0) desired[1] -= 1.0f;
    }

    const float directionLength = std::sqrt(
        desired[0] * desired[0] + desired[1] * desired[1] + desired[2] * desired[2]);
    if (directionLength > 1.0f) {
        desired[0] /= directionLength;
        desired[1] /= directionLength;
        desired[2] /= directionLength;
    }

    float speed = kBaseMoveSpeed;
    if (inputActive && (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0)
        speed *= LoadSetting(g_ShiftMultiplierBits);
    if (inputActive && (GetAsyncKeyState(VK_MENU) & 0x8000) != 0)
        speed *= 0.25f;

    const float targetVelocity[3] = {
        desired[0] * speed,
        desired[1] * speed,
        desired[2] * speed
    };
    const float moveSmoothing = LoadSetting(g_MovementSmoothingBits);
    for (int i = 0; i < 3; ++i) {
        CriticallyDampedStep(g_MoveVelocity[i], targetVelocity[i],
                             g_MoveAcceleration[i], moveSmoothing, dt);
        g_Position[i] += g_MoveVelocity[i] * dt;
    }
}

static bool ApplyCameraTransform(float* matrix) {
    if (!IsReadableRange(matrix, sizeof(float) * 16u))
        return false;

    const float sy = std::sin(g_Yaw);
    const float cy = std::cos(g_Yaw);
    const float sp = std::sin(g_Pitch);
    const float cp = std::cos(g_Pitch);

    // Confirmed by the working standalone Freecam: rows 0..2 are the camera
    // basis; row 3 stores translation at offsets +0x30/+0x34/+0x38.
    matrix[0] = cy;
    matrix[1] = 0.0f;
    matrix[2] = -sy;
    matrix[3] = 0.0f;
    matrix[4] = -sy * sp;
    matrix[5] = cp;
    matrix[6] = -cy * sp;
    matrix[7] = 0.0f;
    matrix[8] = sy * cp;
    matrix[9] = sp;
    matrix[10] = cy * cp;
    matrix[11] = 0.0f;
    matrix[12] = g_Position[0];
    matrix[13] = g_Position[1];
    matrix[14] = g_Position[2];
    matrix[15] = 1.0f;
    return true;
}

static void __cdecl ProcessCameraTransform(void* cameraThis, float* matrix) {
    if (InterlockedCompareExchange(&g_Enabled, 0, 0) == 0 ||
        cameraThis != g_ActiveCameraThis)
        return;

    if (!g_StateInitialized && !InitializeFromTransform(matrix))
        return;

    UpdateMovement(g_ActiveFrameDt);
    ApplyCameraTransform(matrix);
}

// [ESP+4]=camera object, [ESP+8]=matrix pointer.
// The two stolen instructions are complete: PUSH EBX; MOV EBX,[ESP+0xC].
__declspec(naked) static void HookedCameraTransform() {
    __asm {
        pushfd
        pushad
        mov eax, dword ptr [esp + 44]
        mov edx, dword ptr [esp + 40]
        push eax
        push edx
        call ProcessCameraTransform
        add esp, 8
        popad
        popfd
        jmp dword ptr [g_TransformTrampoline]
    }
}

static void __fastcall HookedFPCamUpdate(void* cameraThis, void* /*edx*/, float dt) {
    const FPCamUpdate_t original = g_OriginalUpdate;
    if (!original)
        return;

    if (InterlockedCompareExchange(&g_Enabled, 0, 0) == 0) {
        g_StateInitialized = false;
        original(cameraThis, dt);
        return;
    }

    void* previousCamera = g_ActiveCameraThis;
    const float previousDt = g_ActiveFrameDt;
    g_ActiveCameraThis = cameraThis;
    g_ActiveFrameDt = dt;
    original(cameraThis, dt);
    g_ActiveCameraThis = previousCamera;
    g_ActiveFrameDt = previousDt;
}

static bool InstallTransformHook() {
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    if (!base)
        return false;
    auto* target = reinterpret_cast<uint8_t*>(
        base + (kCameraTransformVA - kPreferredImageBase));

    static constexpr uint8_t expected[kTransformPatchLength] = {
        0x53, 0x8B, 0x5C, 0x24, 0x0C
    };
    if (std::memcmp(target, expected, sizeof(expected)) != 0) {
        return false;
    }

    g_TransformTrampoline = static_cast<uint8_t*>(VirtualAlloc(
        nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_TransformTrampoline)
        return false;

    std::memcpy(g_TransformTrampoline, target, kTransformPatchLength);
    g_TransformTrampoline[5] = 0xE9;
    const uint32_t trampolineAfterJump = static_cast<uint32_t>(
        reinterpret_cast<uintptr_t>(g_TransformTrampoline + 10));
    const uint32_t resumeAddress = static_cast<uint32_t>(
        reinterpret_cast<uintptr_t>(target + kTransformPatchLength));
    const uint32_t backRel32 = resumeAddress - trampolineAfterJump;
    std::memcpy(g_TransformTrampoline + 6, &backRel32, sizeof(backRel32));
    FlushInstructionCache(GetCurrentProcess(), g_TransformTrampoline, 10);

    DWORD oldProtection = 0;
    if (!VirtualProtect(target, kTransformPatchLength,
                        PAGE_EXECUTE_READWRITE, &oldProtection)) {
        VirtualFree(g_TransformTrampoline, 0, MEM_RELEASE);
        g_TransformTrampoline = nullptr;
        return false;
    }

    target[0] = 0xE9;
    const uint32_t hookAddress = static_cast<uint32_t>(
        reinterpret_cast<uintptr_t>(&HookedCameraTransform));
    const uint32_t hookAfterJump = static_cast<uint32_t>(
        reinterpret_cast<uintptr_t>(target + 5));
    const uint32_t hookRel32 = hookAddress - hookAfterJump;
    std::memcpy(target + 1, &hookRel32, sizeof(hookRel32));
    FlushInstructionCache(GetCurrentProcess(), target, kTransformPatchLength);

    DWORD ignored = 0;
    VirtualProtect(target, kTransformPatchLength, oldProtection, &ignored);
    return true;
}

static bool InstallUpdateHook() {
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    if (!base)
        return false;
    auto* target = reinterpret_cast<uint8_t*>(
        base + (kFPCameraUpdateVA - kPreferredImageBase));

    static constexpr uint8_t expected[kFPCameraPatchLength] = {
        0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0
    };
    if (std::memcmp(target, expected, sizeof(expected)) != 0) {
        return false;
    }

    g_UpdateTrampoline = static_cast<uint8_t*>(VirtualAlloc(
        nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_UpdateTrampoline)
        return false;

    std::memcpy(g_UpdateTrampoline, target, kFPCameraPatchLength);
    g_UpdateTrampoline[6] = 0xE9;
    const uint32_t trampolineAfterJump = static_cast<uint32_t>(
        reinterpret_cast<uintptr_t>(g_UpdateTrampoline + 11));
    const uint32_t resumeAddress = static_cast<uint32_t>(
        reinterpret_cast<uintptr_t>(target + kFPCameraPatchLength));
    const uint32_t backRel32 = resumeAddress - trampolineAfterJump;
    std::memcpy(g_UpdateTrampoline + 7, &backRel32, sizeof(backRel32));
    FlushInstructionCache(GetCurrentProcess(), g_UpdateTrampoline, 11);
    g_OriginalUpdate = reinterpret_cast<FPCamUpdate_t>(
        static_cast<void*>(g_UpdateTrampoline));

    DWORD oldProtection = 0;
    if (!VirtualProtect(target, kFPCameraPatchLength,
                        PAGE_EXECUTE_READWRITE, &oldProtection)) {
        g_OriginalUpdate = nullptr;
        VirtualFree(g_UpdateTrampoline, 0, MEM_RELEASE);
        g_UpdateTrampoline = nullptr;
        return false;
    }

    target[0] = 0xE9;
    const uint32_t hookAddress = static_cast<uint32_t>(
        reinterpret_cast<uintptr_t>(&HookedFPCamUpdate));
    const uint32_t hookAfterJump = static_cast<uint32_t>(
        reinterpret_cast<uintptr_t>(target + 5));
    const uint32_t hookRel32 = hookAddress - hookAfterJump;
    std::memcpy(target + 1, &hookRel32, sizeof(hookRel32));
    target[5] = 0x90;
    FlushInstructionCache(GetCurrentProcess(), target, kFPCameraPatchLength);

    DWORD ignored = 0;
    VirtualProtect(target, kFPCameraPatchLength, oldProtection, &ignored);
    return true;
}

static void RequestVariableOverrides() {
    // Query first so the game's current value is also printed in Outputs.
    // Then force mouse steering off while Freecam is active.
    SubmitGameCommand("get MouseLeanMethod");
    SubmitGameCommand("set MouseLeanMethod 1");
}

static void RestoreVariableOverrides() {
    SubmitGameCommand("set MouseLeanMethod 0");
}

} // namespace

bool Initialize() {
    LONG state = InterlockedCompareExchange(&g_InitializeState, 0, 0);
    if (state == 1)
        return true;
    if (state == -1 || state == 2)
        return false;
    if (InterlockedCompareExchange(&g_InitializeState, 2, 0) != 0)
        return InterlockedCompareExchange(&g_InitializeState, 0, 0) == 1;

    StoreSetting(g_MovementSmoothingBits, 0.28f);
    StoreSetting(g_RotationSmoothingBits, 0.20f);
    StoreSetting(g_ShiftMultiplierBits, 3.0f);

    static_assert(sizeof(void*) == 4, "Freecam camera hooks require Win32 / x86.");
    const bool transformReady = InstallTransformHook();
    const bool updateReady = transformReady && InstallUpdateHook();
    const bool ready = transformReady && updateReady;
    InterlockedExchange(&g_InitializeState, ready ? 1 : -1);

    return ready;
}

bool IsInitialized() {
    return InterlockedCompareExchange(&g_InitializeState, 0, 0) == 1;
}

bool IsEnabled() {
    return InterlockedCompareExchange(&g_Enabled, 0, 0) != 0;
}

bool SetEnabled(bool enabled) {
    if (enabled == IsEnabled())
        return true;

    if (enabled) {
        if (!IsInitialized())
            return false;
        if (!IsGameForeground())
            return false;

        g_StateInitialized = false;
        ResetInertia();
        ClearMouseInput();
        InterlockedExchange(&g_Enabled, 1);
        RequestVariableOverrides();
        UpdateInputAccess();
        return true;
    }

    InterlockedExchange(&g_Enabled, 0);
    InterlockedExchange(&g_InputActive, 0);
    g_StateInitialized = false;
    ReleaseCursorCapture();
    ClearMouseInput();
    ResetInertia();
    RestoreVariableOverrides();
    return true;
}

void Toggle() {
    SetEnabled(!IsEnabled());
}

Settings GetSettings() {
    Settings settings{};
    settings.initialized = IsInitialized();
    settings.enabled = IsEnabled();
    settings.movementSmoothingSeconds = LoadSetting(g_MovementSmoothingBits);
    settings.rotationSmoothingSeconds = LoadSetting(g_RotationSmoothingBits);
    settings.shiftMultiplier = LoadSetting(g_ShiftMultiplierBits);
    return settings;
}

void SetMovementSmoothing(float seconds) {
    if (!IsFinite(seconds)) seconds = 0.0f;
    StoreSetting(g_MovementSmoothingBits,
                 (std::max)(0.0f, (std::min)(kMaximumSmoothingSeconds, seconds)));
}

void SetRotationSmoothing(float seconds) {
    if (!IsFinite(seconds)) seconds = 0.0f;
    StoreSetting(g_RotationSmoothingBits,
                 (std::max)(0.0f, (std::min)(kMaximumSmoothingSeconds, seconds)));
}

void SetShiftMultiplier(float multiplier) {
    if (!IsFinite(multiplier)) multiplier = 3.0f;
    StoreSetting(g_ShiftMultiplierBits,
                 (std::max)(1.0f, (std::min)(8.0f, multiplier)));
}


void SetGameWindow(HWND window) {
    g_GameWindow = window;
    UpdateInputAccess();
}

void OnOverlayVisibilityChanged(bool visible) {
    InterlockedExchange(&g_OverlayVisible, visible ? 1 : 0);
    UpdateInputAccess();
}

void OnWindowFocus(bool focused) {
    InterlockedExchange(&g_HasFocus, focused ? 1 : 0);
    UpdateInputAccess();
}

void CaptureRawInput(HRAWINPUT input, bool allowCapture) {
    if (!allowCapture ||
        InterlockedCompareExchange(&g_Enabled, 0, 0) == 0 ||
        InterlockedCompareExchange(&g_InputActive, 0, 0) == 0 ||
        !IsGameForeground() || !input)
        return;

    RAWINPUT raw{};
    UINT rawSize = sizeof(raw);
    const UINT read = GetRawInputData(input, RID_INPUT, &raw, &rawSize,
                                      sizeof(RAWINPUTHEADER));
    if (read == static_cast<UINT>(-1) || raw.header.dwType != RIM_TYPEMOUSE)
        return;

    const RAWMOUSE& mouse = raw.data.mouse;
    if ((mouse.usFlags & MOUSE_MOVE_ABSOLUTE) != 0 ||
        (mouse.lLastX == 0 && mouse.lLastY == 0))
        return;

    if (!WasDirectInputDeltaSeenRecently()) {
        AddMouseDelta(mouse.lLastX, mouse.lLastY);
        InterlockedExchange(&g_LastRawInputDeltaTick,
                            static_cast<LONG>(GetTickCount64()));
    }
}

void CaptureDirectInputState(const void* state, DWORD byteCount, bool allowCapture) {
    if (!allowCapture || !state || byteCount < sizeof(LONG) * 2u ||
        InterlockedCompareExchange(&g_Enabled, 0, 0) == 0 ||
        InterlockedCompareExchange(&g_InputActive, 0, 0) == 0 ||
        !IsGameForeground())
        return;

    LONG dx = 0;
    LONG dy = 0;
    std::memcpy(&dx, state, sizeof(dx));
    std::memcpy(&dy, static_cast<const BYTE*>(state) + sizeof(LONG), sizeof(dy));
    InterlockedExchange(&g_LastMouseStatePollTick, static_cast<LONG>(GetTickCount64()));
    if ((dx != 0 || dy != 0) && !WasRawInputDeltaSeenRecently()) {
        AddMouseDelta(dx, dy);
        InterlockedExchange(&g_LastDirectInputDeltaTick,
                            static_cast<LONG>(GetTickCount64()));
    }
}

void CaptureDirectInputData(const DIDEVICEOBJECTDATA* events,
                            DWORD count,
                            DWORD objectDataSize,
                            DWORD flags,
                            bool allowCapture) {
    if (!allowCapture || !events || count == 0 ||
        objectDataSize < sizeof(DIDEVICEOBJECTDATA) || (flags & DIGDD_PEEK) != 0 ||
        InterlockedCompareExchange(&g_Enabled, 0, 0) == 0 ||
        InterlockedCompareExchange(&g_InputActive, 0, 0) == 0 ||
        !IsGameForeground())
        return;

    const bool mayCapture = !WasMouseStatePolledRecently();
    for (DWORD i = 0; i < count; ++i) {
        const DIDEVICEOBJECTDATA& event = *reinterpret_cast<const DIDEVICEOBJECTDATA*>(
            reinterpret_cast<const BYTE*>(events) + static_cast<size_t>(i) * objectDataSize);
        if (event.dwOfs != DIMOFS_X && event.dwOfs != DIMOFS_Y)
            continue;
        if (mayCapture && !WasRawInputDeltaSeenRecently()) {
            const LONG value = static_cast<LONG>(event.dwData);
            if (value != 0) {
                if (event.dwOfs == DIMOFS_X) AddMouseDelta(value, 0);
                else AddMouseDelta(0, value);
                InterlockedExchange(&g_LastDirectInputDeltaTick,
                                    static_cast<LONG>(GetTickCount64()));
            }
        }
    }
}

} // namespace Freecam
