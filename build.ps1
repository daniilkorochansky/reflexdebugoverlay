$ErrorActionPreference = 'Stop'

$bootstrap = Join-Path $PSScriptRoot 'tools_bootstrap_imgui.ps1'
& $bootstrap

$solution = Join-Path $PSScriptRoot 'ReflexDebugOverlay.sln'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'

if (-not (Test-Path $vswhere)) {
    throw 'Visual Studio Installer / vswhere.exe was not found. Install Visual Studio 2026 with the Desktop development with C++ workload.'
}

$msbuild = & $vswhere -latest -products '*' -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
if (-not $msbuild -or -not (Test-Path $msbuild)) {
    throw 'MSBuild was not found. Install the Visual Studio 2026 C++ build tools (MSVC v145) and a Windows SDK.'
}

& $msbuild $solution /m /nologo /p:Configuration=Release /p:Platform=Win32
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

$output = Join-Path $PSScriptRoot 'bin\Win32\Release\dinput8.dll'
if (-not (Test-Path $output)) {
    throw "Build completed but output DLL was not found: $output"
}

Write-Host "Built: $output" -ForegroundColor Green
Write-Host 'Dear ImGui is compiled into dinput8.dll; no separate ImGui DLL is required.' -ForegroundColor DarkGreen
