#Requires -Version 5.1
<#
.SYNOPSIS
  本地一键构建 XianerShell（Release）。
.EXAMPLE
  powershell -ExecutionPolicy Bypass -File scripts\build.ps1
#>
param(
    [string]$Preset = "vs2022-x64",
    [string]$BuildPreset = "release"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Push-Location $root
try {
    if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
        throw "找不到 cmake。请先安装 CMake >= 3.25 和 Visual Studio 2022（含『使用 C++ 的桌面开发』工作负载）。"
    }

    Write-Host "==> Configure ($Preset)" -ForegroundColor Cyan
    cmake --preset $Preset
    if ($LASTEXITCODE -ne 0) { throw "cmake configure failed" }

    Write-Host "==> Build ($BuildPreset)" -ForegroundColor Cyan
    cmake --build --preset $BuildPreset
    if ($LASTEXITCODE -ne 0) { throw "cmake build failed" }

    $exe = Get-ChildItem -Path (Join-Path $root "build") -Recurse -Filter "XianerShell.exe" |
        Where-Object { $_.FullName -match "\\Release\\" } |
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
