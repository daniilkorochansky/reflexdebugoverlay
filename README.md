[![Build ReflexDebugOverlay](https://github.com/daniilkorochansky/reflexdebugoverlay/actions/workflows/build.yml/badge.svg)](https://github.com/daniilkorochansky/reflexdebugoverlay/actions/workflows/build.yml)
[![Release](https://img.shields.io/github/v/release/daniilkorochansky/reflexdebugoverlay)](https://github.com/daniilkorochansky/reflexdebugoverlay/releases)
![Platform](https://img.shields.io/badge/platform-Windows%20(x86)-blue)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

# Reflex Debug Overlay
A standalone game overlay for debugging and modifying **MX vs. ATV Reflex**, implemented as the `dinput8.dll` proxy library, which installs without any additional configuration. 
For the first time since the game’s release in 2009, it restores access to internal developer tools, including Lua interface debug output, a developer console with 95 convars and commands, rendering of textured wireframe models, and a fully functional Freecam.

## Installation

1. Download the latest `dinput8.dll` from the [Releases](https://github.com/daniilkorochansky/reflexdebugoverlay/releases) page.
2. Copy `dinput8.dll` into your **MX vs. ATV Reflex** root directory (where `MXReflex.exe` is located).
3. Launch the game.

## Controls & Hotkeys

| Key | Action |
| :--- | :--- |
| `F10` | Toggle Debug Overlay |
| `F7` | Toggle Freecam (in First Person Camera) |
| `IJKL` + `Mouse` | Move & Look around (in Freecam) |
| `UO` | Down / Up (in Freecam) |
| `Shift` / `Alt` | Speed up / Slow down camera movement |

## Building from Source

### Prerequisites
* Windows with **Visual Studio 2026** (Desktop development with C++ workload)
* Windows SDK

### Build Steps
1. Clone the repository:
   ```bash
   git clone https://github.com/daniilkorochansky/reflexdebugoverlay.git
   cd reflexdebugoverlay
   ```
2. Run the bootstrap script to fetch Dear ImGui dependencies:
   ```powershell
   .\tools_bootstrap_imgui.ps1
   ```
3. Compile the DLL:
   ```powershell
   .\build.ps1
   ```
   The compiled `dinput8.dll` will be generated in the output folder.

## Third-Party Libraries
* [Dear ImGui](https://github.com/ocornut/imgui) — Bloat-free Graphical User Interface for C++
