#Requires -Version 5.1
<#
.SYNOPSIS
  把 Release 产物打成可直接发布的 zip。
.EXAMPLE
  powershell -ExecutionPolicy Bypass -File scripts\package.ps1
#>
param(
    [string]$Configuration = "Release",
    [string]$OutDir = "dist"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Push-Location $root
try {
    # 兼容 VS 多配置（build\...\Release\）与 Ninja 单配置（build\ci-x64\）
    $candidates = Get-ChildItem -Path (Join-Path $root "build") -Recurse -Filter "XianerShell.exe" -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -notmatch "\\package\\" }
    $exe = $candidates | Where-Object { $_.FullName -match "\\$Configuration\\" } | Select-Object -First 1
    if (-not $exe) { $exe = $candidates | Sort-Object LastWriteTime -Descending | Select-Object -First 1 }
    if (-not $exe) { throw "未找到 XianerShell.exe，请先运行构建脚本（scripts\build.ps1 或 CI）" }

    $version = "0.1.0"
    if (Test-Path (Join-Path $root "CMakeLists.txt")) {
        $m = Select-String -Path (Join-Path $root "CMakeLists.txt") -Pattern 'project\(XianerShell VERSION ([0-9.]+)' | Select-Object -First 1
        if ($m) { $version = $m.Matches[0].Groups[1].Value }
    }

    $stage = Join-Path $root "build\package"
    if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
    New-Item -ItemType Directory -Path $stage | Out-Null
    Copy-Item $exe.FullName $stage
    foreach ($f in @("README.md", "LICENSE")) {
        $p = Join-Path $root $f
        if (Test-Path $p) { Copy-Item $p $stage }
    }

    $outFull = Join-Path $root $OutDir
    if (-not (Test-Path $outFull)) { New-Item -ItemType Directory -Path $outFull | Out-Null }
    $zip = Join-Path $outFull "XianerShell-$version-win64.zip"
    if (Test-Path $zip) { Remove-Item -Force $zip }
    Compress-Archive -Path (Join-Path $stage "*") -DestinationPath $zip -CompressionLevel Optimal

    $kb = [math]::Round((Get-Item $zip).Length / 1KB, 0)
    Write-Host "==> OK: $zip ($kb KB)" -ForegroundColor Green
}
finally {
    Pop-Location
}
