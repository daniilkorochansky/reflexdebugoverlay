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
#include <windowsx.h>
#include <d3d9.h>
#include <dinput.h>

#include "imgui_overlay.h"
#include "lua_debug_print.h"
#include "lua_outputs.h"
#include "visual_settings.h"
#include "game_console.h"
#include "freecam.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

#pragma comment(lib, "d3d9.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "dxguid.lib")

using OutputDebugStringA_t = void(WINAPI*)(LPCSTR);
using OutputDebugStringW_t = void(WINAPI*)(LPCWSTR);
static OutputDebugStringA_t g_originalOutputDebugStringA = nullptr;
static OutputDebugStringW_t g_originalOutputDebugStringW = nullptr;

static void WINAPI Hook_OutputDebugStringA(LPCSTR lpOutputString) {
    CaptureGameDebugOutputA(lpOutputString);
    if (g_originalOutputDebugStringA)
        g_originalOutputDebugStringA(lpOutputString);
}

static void WINAPI Hook_OutputDebugStringW(LPCWSTR lpOutputString) {
    CaptureGameDebugOutputW(lpOutputString);
    if (g_originalOutputDebugStringW)
        g_originalOutputDebugStringW(lpOutputString);
}

// -----------------------------------------------------------------------------
// DirectInput proxy
// -----------------------------------------------------------------------------
using DirectInput8Create_t = HRESULT(WINAPI *)(HINSTANCE, DWORD, REFIID,
                                               LPVOID *, LPUNKNOWN);
static DirectInput8Create_t g_originalDirectInput8Create = nullptr;

using DirectInputCreateDevice_t = HRESULT(STDMETHODCALLTYPE *)(
    void *, REFGUID, void **, IUnknown *);
using DirectInputMouseGetState_t = HRESULT(STDMETHODCALLTYPE *)(
    void *, DWORD, LPVOID);
using DirectInputMouseGetData_t = HRESULT(STDMETHODCALLTYPE *)(
    void *, DWORD, DIDEVICEOBJECTDATA *, DWORD *, DWORD);
using DirectInputMouseRelease_t = ULONG(STDMETHODCALLTYPE *)(void *);

static DirectInputCreateDevice_t g_originalDirectInputCreateDevice = nullptr;

struct TrackedSystemInputDevice {
  void *device = nullptr;
  bool keyboard = false;
};

struct DirectInputDeviceVTableHooks {
  void **vtable = nullptr;
  DirectInputMouseGetState_t getState = nullptr;
  DirectInputMouseGetData_t getData = nullptr;
  DirectInputMouseRelease_t release = nullptr;
};

static TrackedSystemInputDevice g_trackedInputDevices[8]{};
static DirectInputDeviceVTableHooks g_directInputDeviceVTables[8]{};
static SRWLOCK g_mouseDeviceLock = SRWLOCK_INIT;

// -----------------------------------------------------------------------------
// D3D9 hooks
// IDirect3D9::CreateDevice       = vtable index 16
// IDirect3DDevice9::Reset        = vtable index 16
// IDirect3DDevice9::EndScene     = vtable index 42
// -----------------------------------------------------------------------------
using Direct3DCreate9_t = IDirect3D9 *(WINAPI *)(UINT);
using CreateDevice_t = HRESULT(STDMETHODCALLTYPE *)(
    IDirect3D9 *, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS *,
    IDirect3DDevice9 **);
using Reset_t = HRESULT(STDMETHODCALLTYPE *)(IDirect3DDevice9 *,
                                             D3DPRESENT_PARAMETERS *);
using EndScene_t = HRESULT(STDMETHODCALLTYPE *)(IDirect3DDevice9 *);
using SetRenderState_t = HRESULT(STDMETHODCALLTYPE *)(
    IDirect3DDevice9 *, D3DRENDERSTATETYPE, DWORD);
using DrawPrimitive_t = HRESULT(STDMETHODCALLTYPE *)(
    IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, UINT);
using DrawIndexedPrimitive_t = HRESULT(STDMETHODCALLTYPE *)(
    IDirect3DDevice9 *, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
using DrawPrimitiveUP_t = HRESULT(STDMETHODCALLTYPE *)(
    IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, const void *, UINT);
using DrawIndexedPrimitiveUP_t = HRESULT(STDMETHODCALLTYPE *)(
    IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, UINT, UINT, const void *,
    D3DFORMAT, const void *, UINT);

static Direct3DCreate9_t g_originalDirect3DCreate9 = nullptr;
static CreateDevice_t g_originalCreateDevice = nullptr;
static Reset_t g_originalReset = nullptr;
static EndScene_t g_originalEndScene = nullptr;
static SetRenderState_t g_originalSetRenderState = nullptr;
static DrawPrimitive_t g_originalDrawPrimitive = nullptr;
static DrawIndexedPrimitive_t g_originalDrawIndexedPrimitive = nullptr;
static DrawPrimitiveUP_t g_originalDrawPrimitiveUP = nullptr;
static DrawIndexedPrimitiveUP_t g_originalDrawIndexedPrimitiveUP = nullptr;

// -----------------------------------------------------------------------------
// Overlay window/input state
// -----------------------------------------------------------------------------
static HWND g_gameWindow = nullptr;
static WNDPROC g_originalWndProc = nullptr;
static bool g_gameWindowUnicode = false;
static volatile LONG g_overlayVisible = 0; // Hidden by default.
static volatile LONG g_windowHookInstalled = 0;
static volatile LONG g_mouseCaptured = 0;

static bool IsCursorOverOverlay();
static void InstallDirectInput8Hook(void *directInput);
static void InstallWindowHook(HWND window);

static bool IsMouseButtonMessage(UINT message) {
  switch (message) {
  case WM_LBUTTONDOWN:
  case WM_LBUTTONUP:
  case WM_LBUTTONDBLCLK:
  case WM_RBUTTONDOWN:
  case WM_RBUTTONUP:
  case WM_RBUTTONDBLCLK:
  case WM_MBUTTONDOWN:
  case WM_MBUTTONUP:
  case WM_MBUTTONDBLCLK:
  case WM_XBUTTONDOWN:
  case WM_XBUTTONUP:
  case WM_XBUTTONDBLCLK:
    return true;
  default:
    return false;
  }
}

static bool IsMouseMessage(UINT message) {
  return IsMouseButtonMessage(message) || message == WM_MOUSEMOVE ||
         message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL;
}

static POINT MouseMessageClientPoint(HWND window, UINT message, LPARAM lParam) {
  POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
  if (message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL)
    ScreenToClient(window, &point);
  return point;
}

static bool IsPointOverOverlay(POINT point) {
  if (InterlockedCompareExchange(&g_overlayVisible, 0, 0) == 0)
    return false;
  const RECT bounds = ReflexOverlay::GetWindowBounds();
  return bounds.right > bounds.left && bounds.bottom > bounds.top &&
         PtInRect(&bounds, point) != FALSE;
}

static bool IsCursorOverOverlay() {
  if (InterlockedCompareExchange(&g_overlayVisible, 0, 0) == 0 ||
      !g_gameWindow || !IsWindow(g_gameWindow)) {
    return false;
  }

  if (InterlockedCompareExchange(&g_mouseCaptured, 0, 0) != 0)
    return true;

  POINT point{};
  return GetCursorPos(&point) && ScreenToClient(g_gameWindow, &point) &&
         IsPointOverOverlay(point);
}

static LRESULT CALLBACK OverlayWindowProc(HWND window, UINT message,
                                          WPARAM wParam, LPARAM lParam) {
  const bool overlayVisible =
      InterlockedCompareExchange(&g_overlayVisible, 0, 0) != 0;
  if (message == WM_INPUT) {
    const HRAWINPUT rawHandle = reinterpret_cast<HRAWINPUT>(lParam);
    Freecam::CaptureRawInput(rawHandle, !overlayVisible);

    // F7 and F10 are reserved by the overlay/Freecam. Keep Raw Input keyboard
    // consumers from seeing those shortcuts even while the overlay is hidden.
    RAWINPUT rawShortcut{};
    UINT rawSize = sizeof(rawShortcut);
    const UINT rawRead = GetRawInputData(rawHandle, RID_INPUT, &rawShortcut,
                                         &rawSize, sizeof(RAWINPUTHEADER));
    if (rawRead != static_cast<UINT>(-1) &&
        rawShortcut.header.dwType == RIM_TYPEKEYBOARD &&
        (rawShortcut.data.keyboard.VKey == VK_F7 ||
         rawShortcut.data.keyboard.VKey == VK_F10)) {
      return g_gameWindowUnicode
                 ? DefWindowProcW(window, message, wParam, lParam)
                 : DefWindowProcA(window, message, wParam, lParam);
    }
  }
  ProcessGameConsole();

  // Keep the Freecam hotkey independent from ImGui keyboard focus.
  if ((message == WM_KEYDOWN || message == WM_SYSKEYDOWN) && wParam == VK_F7) {
    if ((lParam & (1LL << 30)) == 0)
      Freecam::Toggle();
    return 0;
  }
  if ((message == WM_KEYUP || message == WM_SYSKEYUP) && wParam == VK_F7)
    return 0;

  // Keep the visibility hotkey independent from ImGui keyboard focus.
  if ((message == WM_KEYDOWN || message == WM_SYSKEYDOWN) && wParam == VK_F10) {
    if ((lParam & (1LL << 30)) == 0) {
      const LONG current = InterlockedCompareExchange(&g_overlayVisible, 0, 0);
      const LONG next = current ? 0 : 1;
      InterlockedExchange(&g_overlayVisible, next);
      Freecam::OnOverlayVisibilityChanged(next != 0);
      if (current != 0) {
        InterlockedExchange(&g_mouseCaptured, 0);
        ReflexOverlay::ResetInputCapture();
        if (GetCapture() == window)
          ReleaseCapture();
      }
    }
    return 0;
  }
  if ((message == WM_KEYUP || message == WM_SYSKEYUP) && wParam == VK_F10)
    return 0;

  if (overlayVisible) {
    const bool imguiHandled =
        ReflexOverlay::HandleWindowMessage(window, message, wParam, lParam);

    if (IsMouseMessage(message)) {
      const POINT point = MouseMessageClientPoint(window, message, lParam);
      const bool over = IsPointOverOverlay(point);

      if (IsMouseButtonMessage(message) &&
          (message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN ||
           message == WM_MBUTTONDOWN || message == WM_XBUTTONDOWN) && over) {
        InterlockedExchange(&g_mouseCaptured, 1);
      }
      const bool wasCaptured =
          InterlockedCompareExchange(&g_mouseCaptured, 0, 0) != 0;
      if (IsMouseButtonMessage(message) &&
          (message == WM_LBUTTONUP || message == WM_RBUTTONUP ||
           message == WM_MBUTTONUP || message == WM_XBUTTONUP)) {
        InterlockedExchange(&g_mouseCaptured, 0);
      }

      if (over || wasCaptured || imguiHandled) {
        return (message == WM_XBUTTONDOWN || message == WM_XBUTTONUP ||
                message == WM_XBUTTONDBLCLK) ? TRUE : 0;
      }
    } else if (imguiHandled) {
      return message == WM_SETCURSOR ? TRUE : 0;
    }

    if ((message == WM_KEYDOWN || message == WM_KEYUP ||
         message == WM_SYSKEYDOWN || message == WM_SYSKEYUP ||
         message == WM_CHAR || message == WM_IME_CHAR) &&
        ReflexOverlay::WantsKeyboard()) {
      return 0;
    }

    // Raw Input bypasses ordinary mouse messages in some games. Discard only
    // packets that belong to the overlay or its active mouse interaction.
    if (message == WM_INPUT) {
      RAWINPUT rawInput{};
      UINT rawSize = sizeof(rawInput);
      const UINT read = GetRawInputData(
          reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, &rawInput, &rawSize,
          sizeof(RAWINPUTHEADER));
      if (read != static_cast<UINT>(-1)) {
        const bool suppressMouse = rawInput.header.dwType == RIM_TYPEMOUSE &&
                                   IsCursorOverOverlay();
        const bool suppressKeyboard =
            rawInput.header.dwType == RIM_TYPEKEYBOARD &&
            (ReflexOverlay::WantsKeyboard() ||
             rawInput.data.keyboard.VKey == VK_F10 ||
             rawInput.data.keyboard.VKey == VK_F7);
        if (suppressMouse || suppressKeyboard) {
          return g_gameWindowUnicode
                     ? DefWindowProcW(window, message, wParam, lParam)
                     : DefWindowProcA(window, message, wParam, lParam);
        }
      }
    }

    if (message == WM_SETCURSOR && IsCursorOverOverlay() &&
        ReflexOverlay::WantsMouse()) {
      return TRUE;
    }
  }

  if (message == WM_KILLFOCUS) {
    Freecam::OnWindowFocus(false);
    InterlockedExchange(&g_mouseCaptured, 0);
    ReflexOverlay::ResetInputCapture();
    if (GetCapture() == window)
      ReleaseCapture();
  } else if (message == WM_SETFOCUS) {
    Freecam::OnWindowFocus(true);
  } else if (message == WM_ACTIVATEAPP) {
    Freecam::OnWindowFocus(wParam != FALSE);
  }
  if (message == WM_CAPTURECHANGED)
    InterlockedExchange(&g_mouseCaptured, 0);

  if (g_originalWndProc) {
    return g_gameWindowUnicode
               ? CallWindowProcW(g_originalWndProc, window, message, wParam, lParam)
               : CallWindowProcA(g_originalWndProc, window, message, wParam, lParam);
  }
  return g_gameWindowUnicode
             ? DefWindowProcW(window, message, wParam, lParam)
             : DefWindowProcA(window, message, wParam, lParam);
}

static void InstallWindowHook(HWND window) {
  if (!window || !IsWindow(window))
    return;
  if (window == g_gameWindow && g_originalWndProc)
    return;

  SetLastError(0);
  g_gameWindowUnicode = IsWindowUnicode(window) != FALSE;
  const LONG_PTR previous = g_gameWindowUnicode
      ? SetWindowLongPtrW(window, GWLP_WNDPROC,
                          reinterpret_cast<LONG_PTR>(&OverlayWindowProc))
      : SetWindowLongPtrA(window, GWLP_WNDPROC,
                          reinterpret_cast<LONG_PTR>(&OverlayWindowProc));
  if (previous == 0 && GetLastError() != 0) {
    return;
  }

  g_gameWindow = window;
  Freecam::SetGameWindow(window);
  g_originalWndProc = reinterpret_cast<WNDPROC>(previous);
  InterlockedExchange(&g_windowHookInstalled, 1);
}

// -----------------------------------------------------------------------------
// Import/vtable patch helpers
// -----------------------------------------------------------------------------
static bool PatchImportByName(HMODULE module, const char *dllName,
                              const char *functionName, void *replacement,
                              void **original) {
  if (!module || !dllName || !functionName || !replacement || !original)
    return false;

  BYTE *base = reinterpret_cast<BYTE *>(module);
  auto *dosHeader = reinterpret_cast<IMAGE_DOS_HEADER *>(base);
  if (dosHeader->e_magic != IMAGE_DOS_SIGNATURE)
    return false;

  auto *ntHeaders = reinterpret_cast<IMAGE_NT_HEADERS32 *>(
      base + dosHeader->e_lfanew);
  if (ntHeaders->Signature != IMAGE_NT_SIGNATURE ||
      ntHeaders->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC)
    return false;

  const IMAGE_DATA_DIRECTORY imports =
      ntHeaders->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  if (imports.VirtualAddress == 0 || imports.Size == 0)
    return false;

  auto *descriptor = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR *>(
      base + imports.VirtualAddress);
  HMODULE importedModule = GetModuleHandleA(dllName);
  FARPROC importedFunction = importedModule
                                 ? GetProcAddress(importedModule, functionName)
                                 : nullptr;

  for (; descriptor->Name != 0; ++descriptor) {
    const char *currentDll = reinterpret_cast<const char *>(base + descriptor->Name);
    if (_stricmp(currentDll, dllName) != 0)
      continue;

    auto *iat = reinterpret_cast<IMAGE_THUNK_DATA32 *>(base + descriptor->FirstThunk);
    if (descriptor->OriginalFirstThunk != 0) {
      auto *names = reinterpret_cast<IMAGE_THUNK_DATA32 *>(
          base + descriptor->OriginalFirstThunk);
      for (; names->u1.AddressOfData != 0; ++names, ++iat) {
        if (IMAGE_SNAP_BY_ORDINAL32(names->u1.Ordinal))
          continue;
        auto *importByName = reinterpret_cast<IMAGE_IMPORT_BY_NAME *>(
            base + names->u1.AddressOfData);
        if (std::strcmp(reinterpret_cast<const char *>(importByName->Name),
                        functionName) == 0) {
          void **slot = reinterpret_cast<void **>(&iat->u1.Function);
          if (*slot == replacement)
            return true;
          DWORD oldProtection = 0;
          if (!VirtualProtect(slot, sizeof(void *), PAGE_EXECUTE_READWRITE,
                              &oldProtection))
            return false;
          if (!*original)
            *original = *slot;
          InterlockedExchangePointer(reinterpret_cast<PVOID volatile *>(slot),
                                     replacement);
          DWORD ignored = 0;
          VirtualProtect(slot, sizeof(void *), oldProtection, &ignored);
          return true;
        }
      }
    } else if (importedFunction) {
      for (; iat->u1.Function != 0; ++iat) {
        void **slot = reinterpret_cast<void **>(&iat->u1.Function);
        if (*slot == reinterpret_cast<void *>(importedFunction)) {
          DWORD oldProtection = 0;
          if (!VirtualProtect(slot, sizeof(void *), PAGE_EXECUTE_READWRITE,
                              &oldProtection))
            return false;
          if (!*original)
            *original = *slot;
          InterlockedExchangePointer(reinterpret_cast<PVOID volatile *>(slot),
                                     replacement);
          DWORD ignored = 0;
          VirtualProtect(slot, sizeof(void *), oldProtection, &ignored);
          return true;
        }
      }
    }
  }

  return false;
}

template <typename FunctionPointer>
static bool PatchVTableEntry(void **vtable, size_t index, void *replacement,
                             FunctionPointer &original) {
  if (!vtable || !replacement)
    return false;

  void **slot = &vtable[index];
  if (*slot == replacement)
    return true;

  DWORD oldProtection = 0;
  if (!VirtualProtect(slot, sizeof(void *), PAGE_EXECUTE_READWRITE,
                      &oldProtection)) {
    return false;
  }

  if (!original)
    original = reinterpret_cast<FunctionPointer>(*slot);
  InterlockedExchangePointer(reinterpret_cast<PVOID volatile *>(slot),
                             replacement);
  DWORD ignored = 0;
  VirtualProtect(slot, sizeof(void *), oldProtection, &ignored);
  return true;
}

// -----------------------------------------------------------------------------
// D3D9 lifecycle and wireframe hooks.
// D3D9 vtable indices: Reset=16, EndScene=42, SetRenderState=57,
// DrawPrimitive=81, DrawIndexedPrimitive=82,
// DrawPrimitiveUP=83, DrawIndexedPrimitiveUP=84.
//
// Wireframe is scoped to likely 3D world draws only. We deliberately do NOT
// rewrite SetRenderState globally: post-processing full-screen passes also use
// D3DRS_FILLMODE and would otherwise be rendered as a black wireframe quad.
// A draw is eligible only when depth testing is enabled and it contains more
// than two triangles. UP draws are left untouched because they are commonly
// used for screen-space quads and post-processing helpers.
// -----------------------------------------------------------------------------
static bool IsWorldGeometryDraw(IDirect3DDevice9 *device,
                                D3DPRIMITIVETYPE primitiveType,
                                UINT primitiveCount,
                                bool userPointerDraw) {
  if (!device || userPointerDraw || !VisualSettings::IsWireframeEnabled() ||
      VisualSettings::IsOverlayRendering())
    return false;

  if (primitiveType != D3DPT_TRIANGLELIST &&
      primitiveType != D3DPT_TRIANGLESTRIP &&
      primitiveType != D3DPT_TRIANGLEFAN)
    return false;

  // Full-screen post-process triangles/quads usually consist of one or two
  // primitives. Exclude them even if the engine leaves depth testing enabled.
  if (primitiveCount <= 2)
    return false;

  DWORD zEnable = D3DZB_FALSE;
  if (FAILED(device->GetRenderState(D3DRS_ZENABLE, &zEnable)))
    return false;

  // Screen-space/post-process passes normally disable depth testing.
  return zEnable != D3DZB_FALSE;
}

template <typename DrawFunction, typename... Args>
static HRESULT InvokeWorldDrawWithWireframe(DrawFunction original,
                                            IDirect3DDevice9 *device,
                                            D3DPRIMITIVETYPE primitiveType,
                                            UINT primitiveCount,
                                            bool userPointerDraw,
                                            Args... args) {
  if (!original)
    return D3DERR_INVALIDCALL;

  DWORD previousFillMode = D3DFILL_SOLID;
  bool changedFillMode = false;
  if (IsWorldGeometryDraw(device, primitiveType, primitiveCount,
                          userPointerDraw) && g_originalSetRenderState &&
      SUCCEEDED(device->GetRenderState(D3DRS_FILLMODE, &previousFillMode)) &&
      previousFillMode != D3DFILL_WIREFRAME) {
    if (SUCCEEDED(g_originalSetRenderState(device, D3DRS_FILLMODE,
                                          D3DFILL_WIREFRAME)))
      changedFillMode = true;
  }

  const HRESULT result = original(device, args...);

  // Restore exactly what the engine had configured before this draw. This is
  // also what makes disabling the option immediate and prevents state leakage
  // into post-processing or the next frame.
  if (changedFillMode && g_originalSetRenderState)
    g_originalSetRenderState(device, D3DRS_FILLMODE, previousFillMode);

  return result;
}

static HRESULT STDMETHODCALLTYPE Hook_DrawPrimitive(
    IDirect3DDevice9 *device, D3DPRIMITIVETYPE primitiveType,
    UINT startVertex, UINT primitiveCount) {
  return InvokeWorldDrawWithWireframe(
      g_originalDrawPrimitive, device, primitiveType, primitiveCount, false,
      primitiveType, startVertex, primitiveCount);
}

static HRESULT STDMETHODCALLTYPE Hook_DrawIndexedPrimitive(
    IDirect3DDevice9 *device, D3DPRIMITIVETYPE primitiveType,
    INT baseVertexIndex, UINT minVertexIndex, UINT numVertices,
    UINT startIndex, UINT primitiveCount) {
  return InvokeWorldDrawWithWireframe(
      g_originalDrawIndexedPrimitive, device, primitiveType, primitiveCount,
      false, primitiveType, baseVertexIndex, minVertexIndex, numVertices,
      startIndex, primitiveCount);
}

static HRESULT STDMETHODCALLTYPE Hook_DrawPrimitiveUP(
    IDirect3DDevice9 *device, D3DPRIMITIVETYPE primitiveType,
    UINT primitiveCount, const void *vertexStreamZeroData,
    UINT vertexStreamZeroStride) {
  return InvokeWorldDrawWithWireframe(
      g_originalDrawPrimitiveUP, device, primitiveType, primitiveCount, true,
      primitiveType, primitiveCount, vertexStreamZeroData,
      vertexStreamZeroStride);
}

static HRESULT STDMETHODCALLTYPE Hook_DrawIndexedPrimitiveUP(
    IDirect3DDevice9 *device, D3DPRIMITIVETYPE primitiveType,
    UINT minVertexIndex, UINT numVertices, UINT primitiveCount,
    const void *indexData, D3DFORMAT indexDataFormat,
    const void *vertexStreamZeroData, UINT vertexStreamZeroStride) {
  return InvokeWorldDrawWithWireframe(
      g_originalDrawIndexedPrimitiveUP, device, primitiveType, primitiveCount,
      true, primitiveType, minVertexIndex, numVertices, primitiveCount,
      indexData, indexDataFormat, vertexStreamZeroData,
      vertexStreamZeroStride);
}

static HRESULT STDMETHODCALLTYPE Hook_Reset(
    IDirect3DDevice9 *device, D3DPRESENT_PARAMETERS *parameters) {
  if (!g_originalReset)
    return D3DERR_INVALIDCALL;

  ReflexOverlay::OnDeviceLost();
  const HRESULT result = g_originalReset(device, parameters);
  if (SUCCEEDED(result))
    ReflexOverlay::OnDeviceReset();
  return result;
}

static HRESULT STDMETHODCALLTYPE Hook_EndScene(IDirect3DDevice9 *device);

static void HookDeviceVTable(IDirect3DDevice9 *device) {
  if (!device)
    return;

  void **vtable = *reinterpret_cast<void ***>(device);
  // Keep the original entry without patching it. Wireframe changes are scoped
  // to selected world geometry draw calls and never rewrite game state globally.
  g_originalSetRenderState = reinterpret_cast<SetRenderState_t>(vtable[57]);

  const bool resetHooked = PatchVTableEntry(
      vtable, 16, reinterpret_cast<void *>(&Hook_Reset), g_originalReset);
  const bool endSceneHooked = PatchVTableEntry(
      vtable, 42, reinterpret_cast<void *>(&Hook_EndScene),
      g_originalEndScene);
  const bool drawPrimitiveHooked = PatchVTableEntry(
      vtable, 81, reinterpret_cast<void *>(&Hook_DrawPrimitive),
      g_originalDrawPrimitive);
  const bool drawIndexedPrimitiveHooked = PatchVTableEntry(
      vtable, 82, reinterpret_cast<void *>(&Hook_DrawIndexedPrimitive),
      g_originalDrawIndexedPrimitive);
  const bool drawPrimitiveUPHooked = PatchVTableEntry(
      vtable, 83, reinterpret_cast<void *>(&Hook_DrawPrimitiveUP),
      g_originalDrawPrimitiveUP);
  const bool drawIndexedPrimitiveUPHooked = PatchVTableEntry(
      vtable, 84, reinterpret_cast<void *>(&Hook_DrawIndexedPrimitiveUP),
      g_originalDrawIndexedPrimitiveUP);

  const bool drawHooksInstalled =
      resetHooked && endSceneHooked && g_originalSetRenderState &&
      drawPrimitiveHooked && drawIndexedPrimitiveHooked &&
      drawPrimitiveUPHooked && drawIndexedPrimitiveUPHooked;
  VisualSettings::SetDrawHooksInstalled(drawHooksInstalled);
  if (!drawHooksInstalled) {
    LuaOutputs::Add(
        "System",
        "Could not install all D3D9 wireframe hooks; wireframe is unavailable.");
  }
}

static HRESULT STDMETHODCALLTYPE Hook_CreateDevice(
    IDirect3D9 *direct3D, UINT adapter, D3DDEVTYPE deviceType,
    HWND focusWindow, DWORD behaviorFlags,
    D3DPRESENT_PARAMETERS *presentationParameters,
    IDirect3DDevice9 **returnedDevice) {
  if (!g_originalCreateDevice)
    return D3DERR_INVALIDCALL;

  const HRESULT result = g_originalCreateDevice(
      direct3D, adapter, deviceType, focusWindow, behaviorFlags,
      presentationParameters, returnedDevice);

  if (SUCCEEDED(result) && returnedDevice && *returnedDevice) {
    HookDeviceVTable(*returnedDevice);
    HWND targetWindow = focusWindow;
    if (!targetWindow && presentationParameters)
      targetWindow = presentationParameters->hDeviceWindow;
    if (!targetWindow)
      targetWindow = GetForegroundWindow();
    InstallWindowHook(targetWindow);
  }
  return result;
}

static IDirect3D9 *WINAPI Hook_Direct3DCreate9(UINT sdkVersion) {
  if (!g_originalDirect3DCreate9)
    return nullptr;

  IDirect3D9 *direct3D = g_originalDirect3DCreate9(sdkVersion);
  if (direct3D) {
    void **vtable = *reinterpret_cast<void ***>(direct3D);
    PatchVTableEntry(vtable, 16, reinterpret_cast<void *>(&Hook_CreateDevice),
                     g_originalCreateDevice);
  }
  return direct3D;
}

static bool InstallDirect3D9Hook(HMODULE executable) {
  return PatchImportByName(
             executable, "d3d9.dll", "Direct3DCreate9",
             reinterpret_cast<void *>(&Hook_Direct3DCreate9),
             reinterpret_cast<void **>(&g_originalDirect3DCreate9)) &&
         g_originalDirect3DCreate9 != nullptr;
}

// -----------------------------------------------------------------------------
// DirectInput system mouse/keyboard filtering
// -----------------------------------------------------------------------------
static bool IsTrackedSystemInputDevice(void *device, bool *keyboard) {
  bool tracked = false;
  AcquireSRWLockShared(&g_mouseDeviceLock);
  for (const TrackedSystemInputDevice &candidate : g_trackedInputDevices) {
    if (candidate.device == device) {
      tracked = true;
      if (keyboard)
        *keyboard = candidate.keyboard;
      break;
    }
  }
  ReleaseSRWLockShared(&g_mouseDeviceLock);
  return tracked;
}

static void TrackSystemInputDevice(void *device, bool keyboard) {
  if (!device)
    return;
  AcquireSRWLockExclusive(&g_mouseDeviceLock);
  for (const TrackedSystemInputDevice &candidate : g_trackedInputDevices) {
    if (candidate.device == device) {
      ReleaseSRWLockExclusive(&g_mouseDeviceLock);
      return;
    }
  }
  for (TrackedSystemInputDevice &candidate : g_trackedInputDevices) {
    if (!candidate.device) {
      candidate.device = device;
      candidate.keyboard = keyboard;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_mouseDeviceLock);
}

static void UntrackSystemInputDevice(void *device) {
  AcquireSRWLockExclusive(&g_mouseDeviceLock);
  for (TrackedSystemInputDevice &candidate : g_trackedInputDevices) {
    if (candidate.device == device) {
      candidate.device = nullptr;
      candidate.keyboard = false;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_mouseDeviceLock);
}

static ULONG STDMETHODCALLTYPE Hook_DirectInputMouseRelease(void *device);
static HRESULT STDMETHODCALLTYPE Hook_DirectInputMouseGetState(
    void *device, DWORD byteCount, LPVOID state);
static HRESULT STDMETHODCALLTYPE Hook_DirectInputMouseGetData(
    void *device, DWORD objectDataSize, DIDEVICEOBJECTDATA *data,
    DWORD *inOutCount, DWORD flags);

static DirectInputDeviceVTableHooks CopyDirectInputDeviceVTableHooks(void *device) {
  DirectInputDeviceVTableHooks result{};
  if (!device)
    return result;

  void **vtable = *reinterpret_cast<void ***>(device);
  AcquireSRWLockShared(&g_mouseDeviceLock);
  for (const DirectInputDeviceVTableHooks &candidate : g_directInputDeviceVTables) {
    if (candidate.vtable == vtable) {
      result = candidate;
      break;
    }
  }
  ReleaseSRWLockShared(&g_mouseDeviceLock);
  return result;
}

static bool ReplaceDirectInputVTableSlot(void **vtable, size_t index,
                                         void *replacement) {
  if (!vtable || !replacement)
    return false;

  void **slot = &vtable[index];
  if (*slot == replacement)
    return true;

  DWORD oldProtection = 0;
  if (!VirtualProtect(slot, sizeof(void *), PAGE_EXECUTE_READWRITE,
                      &oldProtection))
    return false;

  InterlockedExchangePointer(reinterpret_cast<PVOID volatile *>(slot), replacement);
  DWORD ignored = 0;
  VirtualProtect(slot, sizeof(void *), oldProtection, &ignored);
  return true;
}

static bool InstallDirectInputDeviceVTableHooks(void **vtable) {
  if (!vtable)
    return false;

  AcquireSRWLockExclusive(&g_mouseDeviceLock);
  DirectInputDeviceVTableHooks *record = nullptr;
  for (DirectInputDeviceVTableHooks &candidate : g_directInputDeviceVTables) {
    if (candidate.vtable == vtable) {
      record = &candidate;
      break;
    }
    if (!candidate.vtable && !record)
      record = &candidate;
  }

  if (!record) {
    ReleaseSRWLockExclusive(&g_mouseDeviceLock);
      return false;
  }

  if (!record->vtable) {
    record->vtable = vtable;
    record->release = reinterpret_cast<DirectInputMouseRelease_t>(vtable[2]);
    record->getState = reinterpret_cast<DirectInputMouseGetState_t>(vtable[9]);
    record->getData = reinterpret_cast<DirectInputMouseGetData_t>(vtable[10]);
  }

  const bool releaseHooked = ReplaceDirectInputVTableSlot(
      vtable, 2, reinterpret_cast<void *>(&Hook_DirectInputMouseRelease));
  const bool stateHooked = ReplaceDirectInputVTableSlot(
      vtable, 9, reinterpret_cast<void *>(&Hook_DirectInputMouseGetState));
  const bool dataHooked = ReplaceDirectInputVTableSlot(
      vtable, 10, reinterpret_cast<void *>(&Hook_DirectInputMouseGetData));
  ReleaseSRWLockExclusive(&g_mouseDeviceLock);
  return releaseHooked && stateHooked && dataHooked;
}

static ULONG STDMETHODCALLTYPE Hook_DirectInputMouseRelease(void *device) {
  const bool tracked = IsTrackedSystemInputDevice(device, nullptr);
  const DirectInputDeviceVTableHooks hooks = CopyDirectInputDeviceVTableHooks(device);
  if (!hooks.release)
    return 0;
  const ULONG references = hooks.release(device);
  if (tracked && references == 0)
    UntrackSystemInputDevice(device);
  return references;
}

static HRESULT STDMETHODCALLTYPE Hook_DirectInputMouseGetState(
    void *device, DWORD byteCount, LPVOID state) {
  const DirectInputDeviceVTableHooks hooks = CopyDirectInputDeviceVTableHooks(device);
  if (!hooks.getState)
    return DIERR_NOTINITIALIZED;
  ProcessGameConsole();
  bool keyboard = false;
  const bool tracked = IsTrackedSystemInputDevice(device, &keyboard);
  const bool suppressKeyboard = tracked && keyboard && ReflexOverlay::WantsKeyboard();
  const bool suppressMouse = tracked && !keyboard && IsCursorOverOverlay();
  const bool suppressF10 = tracked && keyboard;
  const bool suppressF7 = tracked && keyboard;

  const HRESULT result = hooks.getState(device, byteCount, state);
  if (SUCCEEDED(result) && state && byteCount > 0) {
    if (tracked && !keyboard)
      Freecam::CaptureDirectInputState(
          state, byteCount,
          InterlockedCompareExchange(&g_overlayVisible, 0, 0) == 0);
    if (suppressKeyboard || suppressMouse) {
      std::memset(state, 0, byteCount);
    } else {
      if (suppressF10 && byteCount > DIK_F10)
        static_cast<BYTE *>(state)[DIK_F10] = 0;
      if (suppressF7 && byteCount > DIK_F7)
        static_cast<BYTE *>(state)[DIK_F7] = 0;
    }
  }
  return result;
}

static HRESULT STDMETHODCALLTYPE Hook_DirectInputMouseGetData(
    void *device, DWORD objectDataSize, DIDEVICEOBJECTDATA *data,
    DWORD *inOutCount, DWORD flags) {
  const DirectInputDeviceVTableHooks hooks = CopyDirectInputDeviceVTableHooks(device);
  if (!hooks.getData)
    return DIERR_NOTINITIALIZED;
  ProcessGameConsole();
  bool keyboard = false;
  const bool tracked = IsTrackedSystemInputDevice(device, &keyboard);
  const bool suppressKeyboard = tracked && keyboard && ReflexOverlay::WantsKeyboard();
  const bool suppressMouse = tracked && !keyboard && IsCursorOverOverlay();
  const bool suppressF10 = tracked && keyboard;
  const bool suppressF7 = tracked && keyboard;

  const HRESULT result = hooks.getData(device, objectDataSize, data,
                                       inOutCount, flags);
  if (SUCCEEDED(result) && inOutCount) {
    if (tracked && !keyboard && data && *inOutCount > 0)
      Freecam::CaptureDirectInputData(
          data, *inOutCount, objectDataSize, flags,
          InterlockedCompareExchange(&g_overlayVisible, 0, 0) == 0);

    if (suppressKeyboard || suppressMouse || ((suppressF10 || suppressF7) && !data)) {
      *inOutCount = 0;
    } else if ((suppressF10 || suppressF7) && data &&
               objectDataSize >= sizeof(DIDEVICEOBJECTDATA)) {
      DWORD writeIndex = 0;
      const DWORD readCount = *inOutCount;
      for (DWORD readIndex = 0; readIndex < readCount; ++readIndex) {
        const DWORD offset = data[readIndex].dwOfs;
        const bool removeEvent =
            (suppressF10 && offset == DIK_F10) ||
            (suppressF7 && offset == DIK_F7);
        if (!removeEvent) {
          if (writeIndex != readIndex)
            data[writeIndex] = data[readIndex];
          ++writeIndex;
        }
      }
      *inOutCount = writeIndex;
    }
  }
  return result;
}

static HRESULT STDMETHODCALLTYPE Hook_DirectInputCreateDevice(
    void *directInput, REFGUID deviceGuid, void **returnedDevice,
    IUnknown *outer) {
  if (!g_originalDirectInputCreateDevice)
    return DIERR_NOTINITIALIZED;

  const HRESULT result = g_originalDirectInputCreateDevice(
      directInput, deviceGuid, returnedDevice, outer);
  const bool isMouse = IsEqualGUID(deviceGuid, GUID_SysMouse) != FALSE;
  const bool isKeyboard = IsEqualGUID(deviceGuid, GUID_SysKeyboard) != FALSE;
  if (SUCCEEDED(result) && returnedDevice && *returnedDevice &&
      (isMouse || isKeyboard)) {
    void *device = *returnedDevice;
    void **vtable = *reinterpret_cast<void ***>(device);
    if (!InstallDirectInputDeviceVTableHooks(vtable)) {
    }
    TrackSystemInputDevice(device, isKeyboard);
  }
  return result;
}

static void InstallDirectInput8Hook(void *directInput) {
  if (!directInput)
    return;
  void **vtable = *reinterpret_cast<void ***>(directInput);
  if (!PatchVTableEntry(vtable, 3,
                        reinterpret_cast<void *>(&Hook_DirectInputCreateDevice),
                        g_originalDirectInputCreateDevice)) {
  }
}

// -----------------------------------------------------------------------------
// Render hook
// -----------------------------------------------------------------------------
static HRESULT STDMETHODCALLTYPE Hook_EndScene(IDirect3DDevice9 *device) {
  // Fallback hotkey in case subclassing the game window failed.
  if (InterlockedCompareExchange(&g_windowHookInstalled, 0, 0) == 0 &&
      (GetAsyncKeyState(VK_F7) & 1) != 0) {
    Freecam::Toggle();
  }
  if (InterlockedCompareExchange(&g_windowHookInstalled, 0, 0) == 0 &&
      (GetAsyncKeyState(VK_F10) & 1) != 0) {
    const LONG current = InterlockedCompareExchange(&g_overlayVisible, 0, 0);
    const LONG next = current ? 0 : 1;
    InterlockedExchange(&g_overlayVisible, next);
    Freecam::OnOverlayVisibilityChanged(next != 0);
    if (current != 0) {
      InterlockedExchange(&g_mouseCaptured, 0);
      ReflexOverlay::ResetInputCapture();
    }
  }

  if (InterlockedCompareExchange(&g_overlayVisible, 0, 0) != 0) {
    VisualSettings::SetOverlayRendering(true);
    // Dear ImGui is rendered in solid mode. Preserve the actual D3D9 state
    // rather than reconstructing it from a cached/global wireframe flag.
    DWORD previousFillMode = D3DFILL_SOLID;
    const bool havePreviousFillMode =
        device && SUCCEEDED(device->GetRenderState(D3DRS_FILLMODE,
                                                   &previousFillMode));
    if (g_originalSetRenderState)
      g_originalSetRenderState(device, D3DRS_FILLMODE, D3DFILL_SOLID);

    const bool keepOpen = ReflexOverlay::Render(device, g_gameWindow);

    if (havePreviousFillMode && g_originalSetRenderState)
      g_originalSetRenderState(device, D3DRS_FILLMODE, previousFillMode);
    VisualSettings::SetOverlayRendering(false);

    if (!keepOpen) {
      InterlockedExchange(&g_overlayVisible, 0);
      Freecam::OnOverlayVisibilityChanged(false);
      InterlockedExchange(&g_mouseCaptured, 0);
      ReflexOverlay::ResetInputCapture();
    }
  }

  return g_originalEndScene ? g_originalEndScene(device) : D3DERR_INVALIDCALL;
}

// -----------------------------------------------------------------------------
// Hook installation and proxy exports
// -----------------------------------------------------------------------------
static DWORD WINAPI InitThread(LPVOID) {
  HMODULE executable = GetModuleHandleA(nullptr);

  (void)InstallDirect3D9Hook(executable);

  // Keep the previous initialization delay: this hook point is expected to be
  // available after the game finishes its initial module setup.
  Sleep(2000);
  (void)InstallDebugPrintHook(executable);

  InstallGameConsoleHooks(executable);
  Freecam::Initialize();

  (void)PatchImportByName(
      executable, "kernel32.dll", "OutputDebugStringA",
      reinterpret_cast<void*>(&Hook_OutputDebugStringA),
      reinterpret_cast<void**>(&g_originalOutputDebugStringA));
  (void)PatchImportByName(
      executable, "kernel32.dll", "OutputDebugStringW",
      reinterpret_cast<void*>(&Hook_OutputDebugStringW),
      reinterpret_cast<void**>(&g_originalOutputDebugStringW));
  return 0;
}

extern "C" HRESULT WINAPI DirectInput8Create(
    HINSTANCE instance, DWORD version, REFIID interfaceId, LPVOID *output,
    LPUNKNOWN outer) {
  if (!g_originalDirect3DCreate9)
    InstallDirect3D9Hook(GetModuleHandleA(nullptr));

  if (!g_originalDirectInput8Create) {
    char systemPath[MAX_PATH]{};
    const UINT pathLength = GetSystemDirectoryA(systemPath, MAX_PATH);
    if (pathLength == 0 || pathLength >= MAX_PATH - sizeof("\\dinput8.dll"))
      return HRESULT_FROM_WIN32(GetLastError());

    strcat_s(systemPath, "\\dinput8.dll");
    HMODULE systemDll = LoadLibraryA(systemPath);
    if (!systemDll)
      return HRESULT_FROM_WIN32(GetLastError());

    g_originalDirectInput8Create = reinterpret_cast<DirectInput8Create_t>(
        GetProcAddress(systemDll, "DirectInput8Create"));
    if (!g_originalDirectInput8Create)
      return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
  }

  const HRESULT result = g_originalDirectInput8Create(
      instance, version, interfaceId, output, outer);
  if (SUCCEEDED(result) && output && *output)
    InstallDirectInput8Hook(*output);
  return result;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(module);
    HANDLE thread = CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr);
    if (thread)
      CloseHandle(thread);
  }
  return TRUE;
}
