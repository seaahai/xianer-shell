#Requires -Version 5.1
<#
.SYNOPSIS
  本地一键构建 XianerShell（Release）。
.EXAMPLE
  powershell -ExecutionPolicy Bypass -File scripts\build.ps1
.NOTES
  需要先运行 scripts\install-toolchain.ps1 安装 VS 2022 Build Tools（MSVC + CMake）。
  cmake 会依次在 PATH、vswhere 找到的 VS 安装目录（自带 CMake）里查找。
#>
param(
    [string]$Preset = "vs2022-x64",
    [string]$BuildPreset = "release"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Push-Location $root
try {
    function Find-CMake {
        $cmd = Get-Command cmake -ErrorAction SilentlyContinue
        if ($cmd) { return $cmd.Source }
        $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
        if (Test-Path $vswhere) {
            $paths = & $vswhere -all -products * -property installationPath 2>$null
            foreach ($p in @($paths)) {
                $c = Join-Path $p "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
                if (Test-Path $c) { return $c }
            }
        }
        return $null
    }

    $cmake = Find-CMake
    if (-not $cmake) {
        throw "找不到 cmake。请先运行 scripts\install-toolchain.ps1 安装 VS 2022 Build Tools（含 C++ CMake 工具）。"
    }
    Write-Host "cmake: $cmake" -ForegroundColor DarkGray

    Write-Host "==> Configure ($Preset)" -ForegroundColor Cyan
    & $cmake --preset $Preset
    if ($LASTEXITCODE -ne 0) { throw "cmake configure failed" }

    Write-Host "==> Build ($BuildPreset)" -ForegroundColor Cyan
    & $cmake --build --preset $BuildPreset
    if ($LASTEXITCODE -ne 0) { throw "cmake build failed" }

    $exe = Get-ChildItem -Path (Join-Path $root "build") -Recurse -Filter "XianerShell.exe" |
        Where-Object { $_.FullName -match "\\Release\\" } |
        Sort-Object LastWriteTime -Descending |
        Select-Object -First 1
    if ($exe) {
        $kb = [math]::Round($exe.Length / 1KB, 0)
        Write-Host "==> OK: $($exe.FullName) ($kb KB)" -ForegroundColor Green
    } else {
        throw "构建完成但没找到 Release\XianerShell.exe"
    }
}
finally {
    Pop-Location
}
