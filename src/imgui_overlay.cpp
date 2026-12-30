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
#include <d3d9.h>

#include "imgui_overlay.h"
#include "lua_debug_print.h"
#include "lua_outputs.h"
#include "visual_settings.h"
#include "game_console.h"
#include "freecam.h"

#include <algorithm>
#include <string>

#include "imgui.h"
#include "backends/imgui_impl_dx9.h"
#include "backends/imgui_impl_win32.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND window, UINT message, WPARAM wParam, LPARAM lParam);

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <shellapi.h>

#pragma comment(lib, "shell32.lib")

namespace ReflexOverlay {
namespace {

    char g_consoleInput[512]{};
    std::string g_consoleHistory[32]{};
    int g_consoleHistoryCount = 0;
    int g_consoleHistoryPos = -1;
    bool g_focusConsoleInput = false;

    int ConsoleHistoryCallback(ImGuiInputTextCallbackData* data) {
        if (data->EventFlag == ImGuiInputTextFlags_CallbackHistory) {
            const int prevPos = g_consoleHistoryPos;
            if (data->EventKey == ImGuiKey_UpArrow) {
                if (g_consoleHistoryPos == -1)
                    g_consoleHistoryPos = g_consoleHistoryCount - 1;
                else if (g_consoleHistoryPos > 0)
                    --g_consoleHistoryPos;
            }
            else if (data->EventKey == ImGuiKey_DownArrow) {
                if (g_consoleHistoryPos != -1) {
                    if (++g_consoleHistoryPos >= g_consoleHistoryCount)
                        g_consoleHistoryPos = -1;
                }
            }
            if (prevPos != g_consoleHistoryPos) {
                const char* text =
                    (g_consoleHistoryPos >= 0 &&
                        g_consoleHistoryPos < g_consoleHistoryCount)
                    ? g_consoleHistory[g_consoleHistoryPos].c_str()
                    : "";
                data->DeleteChars(0, data->BufTextLen);
                data->InsertChars(0, text);
            }
        }
        return 0;
    }

ImGuiContext *g_context = nullptr;
IDirect3DDevice9 *g_device = nullptr;
HWND g_window = nullptr;
bool g_win32Ready = false;
bool g_dx9Ready = false;

volatile LONG g_wantsMouse = 0;
volatile LONG g_wantsKeyboard = 0;

RECT g_windowBounds{};
SRWLOCK g_boundsLock = SRWLOCK_INIT;

const ImVec4 ColorBackground(0.055f, 0.063f, 0.075f, 0.97f);
const ImVec4 ColorSurface(0.090f, 0.100f, 0.118f, 1.00f);
const ImVec4 ColorSurfaceHovered(0.145f, 0.155f, 0.175f, 1.00f);
const ImVec4 ColorAccent(0.84f, 0.16f, 0.17f, 1.00f);
const ImVec4 ColorText(0.90f, 0.91f, 0.92f, 1.00f);
const ImVec4 ColorMuted(0.52f, 0.55f, 0.59f, 1.00f);

LuaOutputs::Entry g_snapshot[LuaOutputs::Capacity]{};
LuaOutputs::Entry g_filtered[LuaOutputs::Capacity]{};
char g_search[128]{};

void ApplyStyle() {
  ImGuiStyle &style = ImGui::GetStyle();
  style.WindowPadding = ImVec2(14.0f, 12.0f);
  style.FramePadding = ImVec2(9.0f, 6.0f);
  style.ItemSpacing = ImVec2(8.0f, 8.0f);
  style.ItemInnerSpacing = ImVec2(7.0f, 5.0f);
  style.ScrollbarSize = 12.0f;
  style.WindowRounding = 5.0f;
  style.ChildRounding = 4.0f;
  style.FrameRounding = 3.0f;
  style.PopupRounding = 4.0f;
  style.ScrollbarRounding = 4.0f;
  style.GrabRounding = 3.0f;
  style.TabRounding = 3.0f;
  style.WindowBorderSize = 1.0f;
  style.FrameBorderSize = 0.0f;
  style.PopupBorderSize = 1.0f;
  style.WindowTitleAlign = ImVec2(0.02f, 0.50f);

  ImVec4 *colors = style.Colors;
  colors[ImGuiCol_Text] = ColorText;
  colors[ImGuiCol_TextDisabled] = ColorMuted;
  colors[ImGuiCol_WindowBg] = ColorBackground;
  colors[ImGuiCol_ChildBg] = ImVec4(0.045f, 0.051f, 0.061f, 0.72f);
  colors[ImGuiCol_PopupBg] = ColorSurface;
  colors[ImGuiCol_Border] = ImVec4(0.22f, 0.23f, 0.25f, 0.75f);
  colors[ImGuiCol_FrameBg] = ColorSurface;
  colors[ImGuiCol_FrameBgHovered] = ColorSurfaceHovered;
  colors[ImGuiCol_FrameBgActive] = ImVec4(0.18f, 0.19f, 0.21f, 1.0f);
  colors[ImGuiCol_TitleBg] = ImVec4(0.075f, 0.080f, 0.090f, 1.0f);
  colors[ImGuiCol_TitleBgActive] = ImVec4(0.12f, 0.075f, 0.078f, 1.0f);
  colors[ImGuiCol_TitleBgCollapsed] = ColorBackground;
  colors[ImGuiCol_MenuBarBg] = ColorSurface;
  colors[ImGuiCol_ScrollbarBg] = ImVec4(0.025f, 0.028f, 0.034f, 0.5f);
  colors[ImGuiCol_ScrollbarGrab] = ImVec4(0.25f, 0.26f, 0.28f, 0.8f);
  colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.38f, 0.39f, 0.41f, 1.0f);
  colors[ImGuiCol_ScrollbarGrabActive] = ColorAccent;
  colors[ImGuiCol_CheckMark] = ColorAccent;
  colors[ImGuiCol_SliderGrab] = ColorAccent;
  colors[ImGuiCol_SliderGrabActive] = ImVec4(0.96f, 0.29f, 0.28f, 1.0f);
  colors[ImGuiCol_Button] = ImVec4(0.17f, 0.18f, 0.20f, 1.0f);
  colors[ImGuiCol_ButtonHovered] = ImVec4(0.27f, 0.28f, 0.30f, 1.0f);
  colors[ImGuiCol_ButtonActive] = ImVec4(0.34f, 0.14f, 0.15f, 1.0f);
  colors[ImGuiCol_Header] = ImVec4(0.30f, 0.105f, 0.115f, 0.8f);
  colors[ImGuiCol_HeaderHovered] = ImVec4(0.47f, 0.14f, 0.15f, 0.9f);
  colors[ImGuiCol_HeaderActive] = ColorAccent;
  colors[ImGuiCol_Separator] = ImVec4(0.24f, 0.25f, 0.27f, 0.8f);
  colors[ImGuiCol_SeparatorHovered] = ColorAccent;
  colors[ImGuiCol_SeparatorActive] = ColorAccent;
  colors[ImGuiCol_ResizeGrip] = ImVec4(0.84f, 0.16f, 0.17f, 0.25f);
  colors[ImGuiCol_ResizeGripHovered] = ColorAccent;
  colors[ImGuiCol_ResizeGripActive] = ColorAccent;
  colors[ImGuiCol_Tab] = ImVec4(0.10f, 0.105f, 0.12f, 1.0f);
  colors[ImGuiCol_TabHovered] = ImVec4(0.42f, 0.13f, 0.14f, 1.0f);
  colors[ImGuiCol_TabSelected] = ImVec4(0.30f, 0.10f, 0.11f, 1.0f);
  colors[ImGuiCol_TabSelectedOverline] = ColorAccent;
  colors[ImGuiCol_TableHeaderBg] = ImVec4(0.13f, 0.14f, 0.16f, 1.0f);
  colors[ImGuiCol_TableBorderStrong] = ImVec4(0.28f, 0.29f, 0.31f, 1.0f);
  colors[ImGuiCol_TableBorderLight] = ImVec4(0.19f, 0.20f, 0.22f, 1.0f);
  colors[ImGuiCol_TableRowBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
  colors[ImGuiCol_TableRowBgAlt] = ImVec4(1.0f, 1.0f, 1.0f, 0.025f);
  colors[ImGuiCol_TextSelectedBg] = ImVec4(0.84f, 0.16f, 0.17f, 0.35f);
}

bool Initialize(HWND window, IDirect3DDevice9 *device) {
  if (!window || !IsWindow(window) || !device)
    return false;

  if (g_context && g_device == device && g_window == window &&
      g_win32Ready && g_dx9Ready) {
    return true;
  }

  if (g_context) {
    ImGui::SetCurrentContext(g_context);
    if (g_dx9Ready)
      ImGui_ImplDX9_Shutdown();
    if (g_win32Ready)
      ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext(g_context);
    g_context = nullptr;
    g_dx9Ready = false;
    g_win32Ready = false;
  }

  g_context = ImGui::CreateContext();
  if (!g_context)
    return false;

  ImGui::SetCurrentContext(g_context);
  ImGuiIO &io = ImGui::GetIO();
  io.IniFilename = nullptr; // No per-user config files beside the game.
  io.LogFilename = nullptr;
  io.ConfigFlags = ImGuiConfigFlags_NavEnableKeyboard;
  io.MouseDrawCursor = true;
  ApplyStyle();

  g_window = window;
  g_device = device;
  g_win32Ready = ImGui_ImplWin32_Init(window);
  if (!g_win32Ready) {
    ImGui::DestroyContext(g_context);
    g_context = nullptr;
    g_window = nullptr;
    g_device = nullptr;
    return false;
  }

  g_dx9Ready = ImGui_ImplDX9_Init(device);
  if (!g_dx9Ready) {
    ImGui_ImplWin32_Shutdown();
    g_win32Ready = false;
    ImGui::DestroyContext(g_context);
    g_context = nullptr;
    g_window = nullptr;
    g_device = nullptr;
    return false;
  }

  return true;
}

bool ContainsInsensitiveUtf8(const char *text, const char *query) {
  if (!query || !*query)
    return true;
  if (!text || !*text)
    return false;

  wchar_t wideText[LuaOutputs::MessageCapacity * 2]{};
  wchar_t wideQuery[128]{};
  if (MultiByteToWideChar(CP_UTF8, 0, text, -1, wideText,
                          static_cast<int>(_countof(wideText))) <= 0 ||
      MultiByteToWideChar(CP_UTF8, 0, query, -1, wideQuery,
                          static_cast<int>(_countof(wideQuery))) <= 0) {
    return false;
  }

  CharLowerBuffW(wideText, static_cast<DWORD>(wcslen(wideText)));
  CharLowerBuffW(wideQuery, static_cast<DWORD>(wcslen(wideQuery)));
  return wcsstr(wideText, wideQuery) != nullptr;
}

bool MatchesSearch(const LuaOutputs::Entry &entry) {
  if (!g_search[0])
    return true;
  return ContainsInsensitiveUtf8(entry.timestamp, g_search) ||
         ContainsInsensitiveUtf8(entry.function, g_search) ||
         ContainsInsensitiveUtf8(entry.message, g_search);
}

std::size_t BuildFilteredSnapshot() {
  const std::size_t count = LuaOutputs::Snapshot(g_snapshot, LuaOutputs::Capacity);
  std::size_t filteredCount = 0;
  for (std::size_t i = 0; i < count; ++i) {
    if (MatchesSearch(g_snapshot[i]))
      g_filtered[filteredCount++] = g_snapshot[i];
  }
  return filteredCount;
}

void DrawLuaOutputs() {
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::InputTextWithHint("##LuaOutputSearch", "Search by time, source or message...",
                           g_search, sizeof(g_search));

  if (ImGui::Button(LuaOutputs::IsPaused() ? "Resume" : "Pause"))
    LuaOutputs::SetPaused(!LuaOutputs::IsPaused());

  ImGui::SameLine();
  if (ImGui::Button("Clear"))
    LuaOutputs::Clear();

  char outputCountText[48]{};
  std::snprintf(outputCountText, sizeof(outputCountText), "%zu messages",
                LuaOutputs::StoredCount());
  const float countWidth = ImGui::CalcTextSize(outputCountText).x;
  ImGui::SameLine();
  ImGui::SetCursorPosX(ImGui::GetWindowContentRegionMax().x - countWidth);
  ImGui::TextDisabled("%s", outputCountText);

  const std::size_t count = BuildFilteredSnapshot();
  ImGui::Separator();

  const ImGuiTableFlags tableFlags =
      ImGuiTableFlags_Resizable | ImGuiTableFlags_Reorderable |
      ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
      ImGuiTableFlags_BordersOuter | ImGuiTableFlags_ScrollY |
      ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_Hideable;

  const ImGuiStyle& style = ImGui::GetStyle();
  
  const float consoleHeight =
      1.0f + style.ItemSpacing.y * 2.0f + ImGui::GetFrameHeight();
  const float availHeight = ImGui::GetContentRegionAvail().y;
  const ImVec2 tableSize(0.0f, (std::max)(120.0f, availHeight - consoleHeight));
  if (ImGui::BeginTable("LuaOutputTable", 3, tableFlags, tableSize)) {
    ImGui::TableSetupColumn("Time", ImGuiTableColumnFlags_WidthFixed, 142.0f);
    ImGui::TableSetupColumn("Source", ImGuiTableColumnFlags_WidthFixed, 104.0f);
    ImGui::TableSetupColumn("Message", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableHeadersRow();

    const bool followTail =
        ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 3.0f;

    for (std::size_t i = 0; i < count; ++i) {
      const LuaOutputs::Entry &entry = g_filtered[i];
      ImGui::TableNextRow(0, 0.0f);

      ImGui::TableSetColumnIndex(0);
      ImGui::TextDisabled("%s", entry.timestamp);

      ImGui::TableSetColumnIndex(1);
      ImGui::TextColored(ColorAccent, "%s", entry.function);

      ImGui::TableSetColumnIndex(2);
      ImGui::PushTextWrapPos(0.0f);
      ImGui::TextUnformatted(entry.message);
      ImGui::PopTextWrapPos();
    }

    if (count == 0) {
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(2);
      ImGui::TextDisabled(g_search[0] ? "No matching output." :
                                          "Waiting for outputs...");
    }

    if (followTail && count > 0)
      ImGui::SetScrollHereY(1.0f);
    ImGui::EndTable();

    ImGui::Separator();

    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Game DevConsole");
    ImGui::SameLine();

    ImGui::SetNextItemWidth(-1.0f);
    if (g_focusConsoleInput) {
        ImGui::SetKeyboardFocusHere();
        g_focusConsoleInput = false;
    }
    const ImGuiInputTextFlags consoleFlags =
        ImGuiInputTextFlags_EnterReturnsTrue |
        ImGuiInputTextFlags_CallbackHistory;
    if (ImGui::InputTextWithHint(
        "##GameConsoleInput",
        "Enter the console command...",
        g_consoleInput, sizeof(g_consoleInput), consoleFlags,
        ConsoleHistoryCallback, nullptr)) {
        std::string cmd(g_consoleInput);
        const size_t first = cmd.find_first_not_of(" \t\r\n");
        if (first != std::string::npos) {
            const size_t last = cmd.find_last_not_of(" \t\r\n");
            cmd = cmd.substr(first, last - first + 1);
            SubmitGameCommand(cmd.c_str());

            if (g_consoleHistoryCount == 0 ||
                g_consoleHistory[g_consoleHistoryCount - 1] != cmd) {
                if (g_consoleHistoryCount < 32) {
                    g_consoleHistory[g_consoleHistoryCount++] = cmd;
                }
                else {
                    for (int i = 1; i < 32; ++i)
                        g_consoleHistory[i - 1] = g_consoleHistory[i];
                    g_consoleHistory[31] = cmd;
                }
            }
        }
        g_consoleInput[0] = '\0';
        g_consoleHistoryPos = -1;
        g_focusConsoleInput = true;
    }
  }
}

void DrawVisualTab() {
  const bool hookReady = VisualSettings::AreDrawHooksInstalled();
  bool wireframe = VisualSettings::IsWireframeEnabled();

  if (!hookReady)
    ImGui::BeginDisabled();

  if (ImGui::Checkbox("Wireframe", &wireframe))
    VisualSettings::SetWireframeEnabled(wireframe);

  if (!hookReady) {
    ImGui::EndDisabled();
    ImGui::TextDisabled("Required D3D9 wireframe are unavailable.");
  } else {
    ImGui::TextDisabled(
        "Applies wireframe only to likely 3D geometry draws (depth-tested triangle meshes).");
  }
}

void DrawFreecamTab() {
  Freecam::Settings settings = Freecam::GetSettings();
  bool enabled = settings.enabled;

  ImGui::AlignTextToFramePadding();
  if (!settings.initialized)
    ImGui::BeginDisabled();
  if (ImGui::Checkbox("Enable Freecam", &enabled))
    Freecam::SetEnabled(enabled);
  if (!settings.initialized)
    ImGui::EndDisabled();

  if (!settings.initialized) {
    ImGui::TextDisabled("Freecam camera hooks are unavailable for this game build.");
    return;
  }

  ImGui::Separator();
  if (ImGui::BeginTable("FreecamLayout", 2,
                        ImGuiTableFlags_SizingStretchProp |
                        ImGuiTableFlags_BordersInnerV)) {
    ImGui::TableSetupColumn("Camera tuning", ImGuiTableColumnFlags_WidthStretch, 1.25f);
    ImGui::TableSetupColumn("Controls", ImGuiTableColumnFlags_WidthStretch, 0.85f);

    ImGui::TableNextColumn();
    ImGui::TextDisabled("CAMERA RESPONSE");
    ImGui::Spacing();

    float movementSmoothing = settings.movementSmoothingSeconds;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("Flight smoothing", &movementSmoothing,
                           0.0f, 1.5f, "%.2f s")) {
      Freecam::SetMovementSmoothing(movementSmoothing);
    }
    ImGui::TextDisabled("Acceleration and braking inertia.");
    ImGui::Spacing();

    float rotationSmoothing = settings.rotationSmoothingSeconds;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("Rotation smoothing", &rotationSmoothing,
                           0.0f, 1.5f, "%.2f s")) {
      Freecam::SetRotationSmoothing(rotationSmoothing);
    }
    ImGui::TextDisabled("Smooth mouse turns with a damped, heavy-camera response.");
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::TextDisabled("MOVEMENT SPEED");
    float shiftMultiplier = settings.shiftMultiplier;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("Shift acceleration", &shiftMultiplier,
                           1.0f, 8.0f, "%.1fx")) {
      Freecam::SetShiftMultiplier(shiftMultiplier);
    }
    ImGui::TextDisabled("Multiplier while holding Shift.");
    ImGui::TableNextColumn();
    ImGui::TextDisabled("CAMERA CONTROLS");
    ImGui::Spacing();
    ImGui::BeginChild("FreecamKeyGuide", ImVec2(0.0f, 194.0f), true);
    ImGui::TextColored(ColorAccent, "MOUSE");
    ImGui::SameLine(92.0f);
    ImGui::TextUnformatted("Look around");
    ImGui::Separator();
    ImGui::TextColored(ColorAccent, "I / K");
    ImGui::SameLine(92.0f);
    ImGui::TextUnformatted("Forward / back");
    ImGui::TextColored(ColorAccent, "J / L");
    ImGui::SameLine(92.0f);
    ImGui::TextUnformatted("Left / right");
    ImGui::TextColored(ColorAccent, "U / O");
    ImGui::SameLine(92.0f);
    ImGui::TextUnformatted("Down / up");
    ImGui::Separator();
    ImGui::TextColored(ColorAccent, "SHIFT");
    ImGui::SameLine(92.0f);
    ImGui::TextUnformatted("Acceleration");
    ImGui::TextColored(ColorAccent, "ALT");
    ImGui::SameLine(92.0f);
    ImGui::TextUnformatted("Slow movement");
    ImGui::EndChild();

    ImGui::Spacing();
    ImGui::TextDisabled("SHORTCUTS");
    ImGui::TextColored(ColorAccent, "F7");
    ImGui::SameLine(92.0f);
    ImGui::TextUnformatted("Toggle Freecam");

    ImGui::EndTable();
  }
}

void DrawAboutTab() {
  //ImGui::TextUnformatted("Reflex Debug Overlay");
  //ImGui::Spacing();

  ImGui::TextDisabled("Version");
  ImGui::SameLine(150.0f);
  ImGui::TextUnformatted("0.1.0");

  ImGui::TextDisabled("Author");
  ImGui::SameLine(150.0f);
  ImGui::TextUnformatted("Daniil Korochansky");

  ImGui::TextDisabled("GitHub");
  ImGui::SameLine(150.0f);
  ImGui::PushStyleColor(ImGuiCol_Text, ColorAccent);
  ImGui::TextUnformatted("github.com/daniilkorochansky/reflexdebugoverlay");
  if (ImGui::IsItemHovered()) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      ShellExecuteA(nullptr, "open", "https://github.com/daniilkorochansky/reflexdebugoverlay",
                    nullptr, nullptr, SW_SHOWNORMAL);
    }
  }
  ImGui::PopStyleColor();

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::TextDisabled("F10 Show / Hide");
}

void UpdateWindowBounds(const ImVec2 &position, const ImVec2 &size) {
  RECT bounds{};
  bounds.left = static_cast<LONG>(position.x);
  bounds.top = static_cast<LONG>(position.y);
  bounds.right = static_cast<LONG>(position.x + size.x);
  bounds.bottom = static_cast<LONG>(position.y + size.y);

  AcquireSRWLockExclusive(&g_boundsLock);
  g_windowBounds = bounds;
  ReleaseSRWLockExclusive(&g_boundsLock);
}

} // namespace

bool Render(IDirect3DDevice9 *device, HWND gameWindow) {
  if (!Initialize(gameWindow, device))
    return true;

  ImGui::SetCurrentContext(g_context);
  ImGui_ImplDX9_NewFrame();
  ImGui_ImplWin32_NewFrame();
  ImGui::NewFrame();

  ImGui::SetNextWindowPos(ImVec2(26.0f, 26.0f), ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowSize(ImVec2(850.0f, 560.0f), ImGuiCond_FirstUseEver);

  bool open = true;
  const ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse |
                                 ImGuiWindowFlags_NoSavedSettings;
  const bool contentsVisible = ImGui::Begin("Reflex Debug Overlay", &open, flags);
  const ImVec2 windowPosition = ImGui::GetWindowPos();
  const ImVec2 windowSize = ImGui::GetWindowSize();

  if (contentsVisible) {
    if (ImGui::BeginTabBar("ReflexDebugTabs")) {
      if (ImGui::BeginTabItem("Outputs")) {
        DrawLuaOutputs();
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem("Visual")) {
        DrawVisualTab();
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem("Freecam")) {
        DrawFreecamTab();
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem("About")) {
        DrawAboutTab();
        ImGui::EndTabItem();
      }
      ImGui::EndTabBar();
    }
  }
  ImGui::End();

  UpdateWindowBounds(windowPosition, windowSize);

  ImGui::Render();
  ImGuiIO &io = ImGui::GetIO();
  InterlockedExchange(&g_wantsMouse, io.WantCaptureMouse ? 1 : 0);
  InterlockedExchange(&g_wantsKeyboard, io.WantCaptureKeyboard ? 1 : 0);

  IDirect3DStateBlock9 *stateBlock = nullptr;
  if (SUCCEEDED(device->CreateStateBlock(D3DSBT_ALL, &stateBlock)) && stateBlock) {
    if (SUCCEEDED(stateBlock->Capture())) {
      ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
      stateBlock->Apply();
    }
    stateBlock->Release();
  }

  return open;
}

bool HandleWindowMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
  if (!g_context || !g_win32Ready)
    return false;
  ImGui::SetCurrentContext(g_context);
  return ImGui_ImplWin32_WndProcHandler(window, message, wParam, lParam) != 0;
}

void OnDeviceLost() {
  if (!g_context || !g_dx9Ready)
    return;
  ImGui::SetCurrentContext(g_context);
  ImGui_ImplDX9_InvalidateDeviceObjects();
}

void OnDeviceReset() {
  if (!g_context || !g_dx9Ready)
    return;
  ImGui::SetCurrentContext(g_context);
  ImGui_ImplDX9_CreateDeviceObjects();
}

void ResetInputCapture() {
  InterlockedExchange(&g_wantsMouse, 0);
  InterlockedExchange(&g_wantsKeyboard, 0);
}

bool WantsMouse() {
  return InterlockedCompareExchange(&g_wantsMouse, 0, 0) != 0;
}

bool WantsKeyboard() {
  return InterlockedCompareExchange(&g_wantsKeyboard, 0, 0) != 0;
}

RECT GetWindowBounds() {
  RECT result{};
  AcquireSRWLockShared(&g_boundsLock);
  result = g_windowBounds;
  ReleaseSRWLockShared(&g_boundsLock);
  return result;
}

bool IsInitialized() {
  return g_context != nullptr && g_win32Ready && g_dx9Ready;
}

} // namespace ReflexOverlay
