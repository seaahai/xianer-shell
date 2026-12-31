#Requires -Version 5.1
<#
.SYNOPSIS
  安装本地编译 XianerShell 所需的工具链：VS 2022 Build Tools
  （MSVC v143 + Windows SDK + C++ CMake tools + Ninja）。

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File scripts\install-toolchain.ps1

.NOTES
  会弹出 UAC 授权框并下载约 3–5 GB（微软 CDN）。安装完成后运行 scripts\build.ps1 即可本地编译。
  安装器返回 1602 表示 UAC 被取消，重新运行脚本即可。
#>
param(
    [string]$InstallPath = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\2022\BuildTools"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"

function Test-MsvcInstalled {
    if (-not (Test-Path $vswhere)) { return $null }
    $inst = & $vswhere -all -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
    if ($inst) { return @($inst)[0] }
    return $null
}

$existing = Test-MsvcInstalled
if ($existing) {
    Write-Host "已检测到 MSVC 工具链：$existing" -ForegroundColor Green
    Write-Host "无需重复安装，直接运行：powershell -ExecutionPolicy Bypass -File scripts\build.ps1"
    exit 0
}

$bootstrap = Join-Path $env:TEMP "vs_BuildTools.exe"
if (-not (Test-Path $bootstrap)) {
    Write-Host "==> 下载 VS Build Tools 引导程序..." -ForegroundColor Cyan
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    Invoke-WebRequest -Uri "https://aka.ms/vs/17/release/vs_BuildTools.exe" -OutFile $bootstrap -UseBasicParsing
}

$argList = @(
    "--quiet", "--wait", "--norestart",
    "--installPath", "`"$InstallPath`"",
    "--add", "Microsoft.VisualStudio.Workload.VCTools",
    "--includeRecommended",
    "--add", "Microsoft.VisualStudio.Component.VC.CMake.Project"
)

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if ($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Write-Host "==> 正在安装 VS 2022 Build Tools（静默），约 3–5 GB，请耐心等待..." -ForegroundColor Cyan
    & $bootstrap @argList
    $code = $LASTEXITCODE
} else {
    Write-Host "==> 正在请求管理员权限，请在弹出的 UAC 窗口点『是』..." -ForegroundColor Yellow
    $p = Start-Process -FilePath $bootstrap -ArgumentList $argList -Verb RunAs -Wait -PassThru
    $code = $p.ExitCode
}

if ($code -ne 0 -and $code -ne 3010) {
    throw "安装器返回 $code（1602 表示 UAC 被取消）。可重新运行本脚本。"
}

$inst = Test-MsvcInstalled
if (-not $inst) { throw "安装结束但未检测到 MSVC 组件。" }

Write-Host "==> 安装完成：$inst" -ForegroundColor Green
$cmake = Join-Path $inst "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if (Test-Path $cmake) { Write-Host "cmake: $cmake" } else { Write-Host "(未找到自带 cmake，但仍可继续尝试构建)" -ForegroundColor Yellow }
Write-Host "下一步：powershell -ExecutionPolicy Bypass -File scripts\build.ps1"
