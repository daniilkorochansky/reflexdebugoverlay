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

## Console Commands
<details>
<summary><b>Core</b></summary>

| Command / ConVar | Description |
| :--- | :--- |
| `devui <parameter> <value>` | Configures the developer's user interface (Parameters: screensize, alpha) |
| `bind <key> “<command>”` | Command for binding console commands and variable toggles to keyboard keys or gamepad buttons |
| `unbind <key>` | Unbinds a command from a key |
| `reset <variable>` | Resets the value of the specified console variable |
| `toggle <variable>` | Toggles the specified variable |
| `set <variable> <value>` | Sets the value of a variable |
| `get <variable>` | Displays the value of a variable |
| `load <filename>` | ? |
</details>

<details>
<summary><b>Graphics & UI</b></summary>

| Command / ConVar | Description |
| :--- | :--- |
| `set enableDOF 1` | Enables Depth of Field |
| `set dofFarDistance 1000.0` | Sets the distance from the camera at which the far background reaches maximum depth-of-field blur |
| `set dofNearDistance 0.0` | Sets the distance from the camera up to which near-field blur is applied |
| `set msaa 1` | Sets the level of hardware-accelerated multisample anti-aliasing |
| `set DisableParticle 1` | Disables particle system simulation and rendering |
| `set renderenable 1` | Shows or hides the game UI |
| `set MudWaterForcedOn 1` | Forces the application of dirt and water to the driver and vehicle models |
</details>

<details>
<summary><b>Gameplay, Physics & AI</b></summary>

| Command / ConVar | Description |
| :--- | :--- |
| `set RaceAIsEnabled 1` | Enables or disables artificial intelligence (bots) during the race |
| `set UserResetEnabled 1` | Includes the option for the player to manually spawn a vehicle (automatically by default) onto the track by pressing a special respawn button |
| `set CustomResetTime 1.0` | Sets a custom delay (in seconds) before forcing the vehicle to return. |
| `set savegameenabled 0` | Disables saving the game |
| `set NumLapsOverride 0` | Sets a forced override for the number of laps in a race |
| `set DurationOverride 0.0` | Sets a forced override of the duration of a run or session (in seconds) for timed modes |
| `set StartAtRestart 0` | Determines whether the player returns to the starting grid behind the closed starting gates with a full countdown upon a restart |
| `set StuntsEnabled 0` | Disables the ability to perform stunts |
| `set MouseLeanMethod 1` | Disables mouse control of the character |
| `set MinStick 0.5` | Sets the minimum threshold for analog joystick movement (50% of full travel) to register discrete/directional control events |
| `set StepUpBarIncrement 0.69` | Sets the fill rate / increment step for the progress bar when completing tests in MotoSkills training mode (specifically, the Step-Up exercise) |
| `set StepUpBarInitHeight 40.0` | Sets the initial height (40.0 pixels or UI grid units) of the progress bar when a Step-Up challenge begins in MotoSkills training mode |
| `set resetslopetolerance 0.8` | Sets the maximum surface tilt angle at which the game allows respawning |
| `set TerrainZoneTimeTheshold 0.5` | Sets the threshold time (0.5 seconds / 500 ms) that a vehicle must remain on a new type of terrain before the game switches the active surface zone |
</details>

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
