#Requires -Version 5.1
<#
.SYNOPSIS
  CI 单步执行：跑 cmake / ctest 并把输出记到 build\ci-<step>.log；失败时把日志尾部写成 GitHub 注解。
  这样即使没有仓库管理员权限读取 Actions 原始日志，也能从公开 API 的 check-run annotations 拿到报错。
#>
param(
    [Parameter(Mandatory)][ValidateSet("configure", "build", "test")][string]$Step
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Push-Location $root
try {
    $logDir = Join-Path $root "build"
    if (-not (Test-Path $logDir)) { New-Item -ItemType Directory -Path $logDir | Out-Null }
    $log = Join-Path $logDir "ci-$Step.log"

    if ($Step -eq "test") {
        & ctest --test-dir (Join-Path $root "build\ci-x64") --output-on-failure 2>&1 | Tee-Object -FilePath $log | ForEach-Object { "$_" }
    } else {
        $cmakeArgs = if ($Step -eq "configure") {
            @("--preset", "ci-x64")
        } else {
            @("--build", "--preset", "ci-release")
        }
        & cmake @cmakeArgs 2>&1 | Tee-Object -FilePath $log | ForEach-Object { "$_" }
    }
    $code = $LASTEXITCODE

    if ($code -ne 0) {
        $text = Get-Content -Path $log -Raw -ErrorAction SilentlyContinue
        if ($text) {
            if ($text.Length -gt 4000) { $text = $text.Substring($text.Length - 4000) }
            $esc = $text.Replace("%", "%25").Replace("`r", "%0D").Replace("`n", "%0A")
            Write-Host "::error title=$Step failed::$esc"
        }
        throw "ci $Step failed with exit code $code"
    }
}
finally {
    Pop-Location
}
