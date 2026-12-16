# RE4DLSS 2.0 (no ReShade): builds bin\RE4DLSS.dll, a REFramework plugin holding the whole add-on and
# the rdx D3D12 hook layer (src\rdx) that replaces ReShade. MSVC (Visual Studio 2022+ with C++ tools).
# Usage: .\build.ps1 [-Install] [-Package] [-GameDir <folder of re4.exe>]
#   -Install  copies RE4DLSS.dll to reframework\plugins, the NVIDIA runtimes and the Lua script
#             (game closed). A 1.x install there (RE4DLSS.addon64 for ReShade, RE4DLSS_Reflex.dll) is
#             switched off by renaming it to *.1x-off, so the two never run together.
#   -Package  makes bin\release\RE4DLSS-<version>.zip for Fluffy Mod Manager: one folder, RE4DLSS,
#             with modinfo.ini and the files laid out as they go in the game folder.
# NVIDIA's signed DLSS / Ray Reconstruction 310.9.16 DLLs go in third_party\bin, the Streamline 2.14.16
# release's bin\x64 in third_party\streamline\bin\x64 (none are in git).
param(
    [switch]$Install,
    [switch]$Package,
    [string]$GameDir = "E:\SteamLibrary\steamapps\common\RESIDENT EVIL 4  BIOHAZARD RE4"
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$exe = "re4.exe"
$env:PATH = ($env:PATH -split ';' | Where-Object { $_ -notmatch 'DSX' }) -join ';'  # Steam's DSX entry breaks cmd /c

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$env:PATH = "$(Split-Path $vswhere);$env:PATH"
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "Visual Studio with the C++ x64 tools not found." }
$vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"

$obj = "$root\bin\obj2"
New-Item -ItemType Directory -Force $obj | Out-Null
$dll = "$root\bin\RE4DLSS.dll"

$shaders = @(
    "fxc /nologo /T cs_5_1 /E main /O3 /Vn kUiAlphaCs /Fh `"$obj\ui_alpha_cs.h`" `"$root\src\ui_alpha.hlsl`" >nul",
    "fxc /nologo /T cs_5_1 /E main /O3 /Vn kHudComposeCs /Fh `"$obj\hud_compose_cs.h`" `"$root\src\hud_compose.hlsl`" >nul",
    "fxc /nologo /T cs_5_1 /E main /O3 /Vn kGuideCs /Fh `"$obj\guide_cs.h`" `"$root\src\guide.hlsl`" >nul",
    "fxc /nologo /T cs_5_1 /E main /O3 /Vn kGuideViewCs /Fh `"$obj\guide_view_cs.h`" `"$root\src\guide_view.hlsl`" >nul"
)
# src\rdx comes first: its reshade.hpp and descriptor_tracking.hpp stand in for ReShade's.
$inc = "/I `"$root\src\rdx`" /I `"$obj`" /I `"$root\src`" /I `"$root\third_party\imgui`" /I `"$root\third_party\reshade\include`" " +
       "/I `"$root\third_party\dlss\include`" /I `"$root\third_party\streamline\include`" "
$sources = @("main.cpp", "upscaler.cpp", "dlss.cpp", "framegen.cpp", "refplugin.cpp",
             "rdx\rdx_events.cpp", "rdx\rdx_track.cpp", "rdx\rdx_api.cpp", "rdx\rdx_hooks.cpp", "rdx\rdx_overlay.cpp") |
           ForEach-Object { "`"$root\src\$_`"" }
$cmd = (@("call `"$vcvars`" >nul") + $shaders + @(
    ("cl /nologo /c /O2 /MT /W3 /Fo`"$obj\\`" `"$root\src\rdx\rdx_slots.c`""),
    ("cl /nologo /std:c++17 /O2 /EHsc /MT /W3 /MP /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX /DRD_NO_RESHADE $inc /Fo`"$obj\\`" " +
     ($sources -join ' ') + " `"$obj\rdx_slots.obj`" " +
     "user32.lib advapi32.lib ole32.lib d3d12.lib dxgi.lib `"$root\third_party\dlss\lib\nvsdk_ngx_s.lib`" " +
     "/link /DLL /OUT:`"$dll`" /PDB:`"$obj\RE4DLSS.pdb`" /DEBUG /OPT:REF")
)) -join " && "
cmd /c $cmd
if ($LASTEXITCODE) { throw "build failed" }
Write-Host "Built $dll"

$ngx = "$root\third_party\bin\nvngx_dlss.dll"
$ngxd = "$root\third_party\bin\nvngx_dlssd.dll"
$sl = "$root\third_party\streamline\bin\x64"
$slFiles = "sl.interposer.dll", "sl.common.dll", "sl.dlss_g.dll", "sl.reflex.dll", "sl.pcl.dll", "nvngx_dlssg.dll"
if ($Install -or $Package) {
    foreach ($f in @($ngx, $ngxd) + ($slFiles | ForEach-Object { "$sl\$_" })) {
        if (-not (Test-Path $f)) { throw "$f missing (see the top of build.ps1)" }
    }
}

# The plugin, the NVIDIA runtimes and the Lua script, as they go in the game folder.
function Copy-Runtime([string]$dest) {
    New-Item -ItemType Directory -Force "$dest\reframework\plugins", "$dest\reframework\autorun", "$dest\streamline" | Out-Null
    Copy-Item $dll "$dest\reframework\plugins" -Force
    Copy-Item $ngx, $ngxd $dest -Force
    foreach ($f in $slFiles) { Copy-Item "$sl\$f" "$dest\streamline" -Force }
    # Streamline starts NGX with the streamline folder as where DLSS lives: DLSS looks there too.
    Copy-Item $ngx, $ngxd "$dest\streamline" -Force
    Copy-Item "$root\reframework\RE4DLSS.lua" "$dest\reframework\autorun" -Force
}

if ($Install) {
    if (-not (Test-Path "$GameDir\$exe")) { throw "$exe not found in $GameDir (pass -GameDir)" }
    if (Get-Process ([IO.Path]::GetFileNameWithoutExtension($exe)) -ErrorAction SilentlyContinue) { throw "Close the game first." }
    if (-not (Test-Path "$GameDir\reframework")) { throw "REFramework isn't installed in $GameDir (2.0 is a REFramework plugin)" }
    # 1.x off (kept, renamed).
    foreach ($old in "$GameDir\RE4DLSS.addon64", "$GameDir\reframework\plugins\RE4DLSS_Reflex.dll") {
        if (Test-Path $old) { Move-Item $old "$old.1x-off" -Force; Write-Host "switched off $old" }
    }
    Copy-Runtime $GameDir
    Copy-Item "$obj\RE4DLSS.pdb" "$GameDir\reframework\plugins" -Force
    Write-Host "Installed to $GameDir"
}

if ($Package) {
    # REFramework nightly (third_party\reframework\SOURCE.md): the stable release crashes with frame generation.
    $refw = "$root\third_party\reframework\dinput8.dll"
    if (-not (Test-Path $refw)) { throw "dinput8.dll not found in third_party\reframework (see SOURCE.md there)" }
    $version = [regex]::Match((Get-Content "$root\src\version.h" -Raw), 'RD_VERSION "([^"]+)"').Groups[1].Value
    $stage = "$root\bin\release\RE4DLSS-$version"
    $mod = "$stage\RE4DLSS"
    if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
    New-Item -ItemType Directory -Force "$mod\RE4DLSS-licenses" | Out-Null
    Copy-Runtime $mod
    Copy-Item $refw $mod
    Copy-Item "$root\third_party\reframework\LICENSE.txt" "$mod\RE4DLSS-licenses\REFramework-LICENSE.txt"
    Copy-Item "$root\README.md" "$mod\RE4DLSS-README.md"
    Copy-Item "$root\THIRD_PARTY_NOTICES.txt" "$mod\RE4DLSS-THIRD_PARTY_NOTICES.txt"
    Copy-Item "$root\LICENSE" "$mod\RE4DLSS-licenses\RE4DLSS-LICENSE.txt"
    Copy-Item "$root\third_party\dlss\LICENSE.txt" "$mod\RE4DLSS-licenses\NVIDIA-DLSS-LICENSE.txt"
    Copy-Item "$root\third_party\streamline\license.txt" "$mod\RE4DLSS-licenses\Streamline-LICENSE.txt"
    Copy-Item "$root\third_party\streamline\licenses\reflex.license.txt" "$mod\RE4DLSS-licenses\NVIDIA-Reflex-LICENSE.txt"
    Copy-Item "$root\third_party\reshade\LICENSE.md" "$mod\RE4DLSS-licenses\ReShade-LICENSE.md"
    Copy-Item "$root\third_party\imgui\LICENSE.txt" "$mod\RE4DLSS-licenses\DearImGui-LICENSE.txt"

    # Fluffy Mod Manager's mod information (key=value, one per line).
    @(
        "name=RE4DLSS - DLSS and frame generation for Resident Evil 4",
        "version=v$version",
        "description=NVIDIA DLSS, DLAA, Ray Reconstruction, frame generation and Reflex for Resident Evil 4. NVIDIA only. Turn FSR 2 on in the game. Unofficial trimmed build of RE4DLSS.",
        "author=GreatDanish"
    ) | Set-Content "$mod\modinfo.ini" -Encoding ascii

    # Zip with forward-slash entry names (Compress-Archive in PowerShell 5.1 writes backslashes).
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $zip = "$root\bin\release\RE4DLSS-$version.zip"
    if (Test-Path $zip) { Remove-Item $zip -Force }
    $archive = [IO.Compression.ZipFile]::Open($zip, [IO.Compression.ZipArchiveMode]::Create)
    try {
        Get-ChildItem $stage -Recurse -File | ForEach-Object {
            $entry = $_.FullName.Substring($stage.Length + 1).Replace('\', '/')
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $_.FullName, $entry,
                [IO.Compression.CompressionLevel]::Optimal)
        }
    } finally { $archive.Dispose() }
    Write-Host "Packaged $zip"
    Get-ChildItem $stage -Recurse -File | ForEach-Object {
        "{0,-60} {1,12:N0}" -f $_.FullName.Substring($stage.Length + 1), $_.Length
    }
}
