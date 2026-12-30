$ErrorActionPreference = 'Stop'

$version = 'v1.93.1'
$root = $PSScriptRoot
$target = Join-Path $root 'third_party\imgui'
$requiredFiles = @(
    'imgui.cpp',
    'imgui_draw.cpp',
    'imgui_tables.cpp',
    'imgui_widgets.cpp',
    'backends\imgui_impl_win32.cpp',
    'backends\imgui_impl_dx9.cpp'
)
$missingFiles = @($requiredFiles | Where-Object { -not (Test-Path (Join-Path $target $_)) })

if ($missingFiles.Count -eq 0) {
    Write-Host "Dear ImGui $version is already present." -ForegroundColor DarkGreen
    exit 0
}

New-Item -ItemType Directory -Force -Path (Join-Path $root 'third_party') | Out-Null
$tempRoot = Join-Path $env:TEMP ("ReflexDebugOverlay-ImGui-" + [guid]::NewGuid().ToString('N'))
$archive = Join-Path $tempRoot 'imgui.zip'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
$extract = Join-Path $tempRoot 'extract'

try {
    New-Item -ItemType Directory -Force -Path $tempRoot, $extract | Out-Null
    $url = "https://github.com/ocornut/imgui/archive/refs/tags/$version.zip"
    Write-Host "Downloading Dear ImGui $version..."
    Invoke-WebRequest -Uri $url -OutFile $archive
    Expand-Archive -LiteralPath $archive -DestinationPath $extract -Force

    $folderVersion = $version.Substring(1)
    $source = Join-Path $extract "imgui-$folderVersion"
    $sourceMissing = @($requiredFiles | Where-Object { -not (Test-Path (Join-Path $source $_)) })
    if ($sourceMissing.Count -gt 0) {
        throw "Dear ImGui archive is incomplete at $source. Missing: $($sourceMissing -join ', ')"
    }

    if (Test-Path $target) {
        Remove-Item -LiteralPath $target -Recurse -Force
    }
    Move-Item -LiteralPath $source -Destination $target
    Write-Host "Dear ImGui $version installed to third_party\imgui." -ForegroundColor Green
}
finally {
    if (Test-Path $tempRoot) {
        Remove-Item -LiteralPath $tempRoot -Recurse -Force
    }
}
