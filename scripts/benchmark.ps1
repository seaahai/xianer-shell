#Requires -Version 5.1
<#
.SYNOPSIS
  在当前机器上测量 Xianer Shell 的发布包体积与空闲常驻开销，输出 Markdown 表格。
.DESCRIPTION
  用一份临时设置（Dock + 灵动岛 + 托盘区镜像开启、固定项取内置默认）启动 Release 版
  XianerShell.exe：等镜像线程发布第一份快照后再静置若干秒，然后在一个采样窗口内统计
  空闲 CPU（进程 CPU 时间增量 / 窗口时长）、工作集、私有字节、线程数、句柄数、进程数。
  结束后结束该进程并恢复原来的 settings.json。用于 docs/PERFORMANCE.md 的可复现记录。
.PARAMETER Configuration
  要测的构建配置，默认 Release。
.PARAMETER SettleSeconds
  第一份镜像快照发布后再等多久开始采样，默认 8 秒。
.PARAMETER SampleSeconds
  采样窗口长度，默认 10 秒。
.PARAMETER OutFile
  可选：把 Markdown 结果写到该文件（UTF-8）。
.EXAMPLE
  powershell -ExecutionPolicy Bypass -File scripts\benchmark.ps1
#>
param(
    [string]$Configuration = "Release",
    [int]$SettleSeconds = 8,
    [int]$SampleSeconds = 10,
    [string]$OutFile = ""
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Push-Location $root
$proc = $null
$settingsPath = $null
$settingsBackup = $null
$logPath = $null
try {
    if (Get-Process -Name "XianerShell" -ErrorAction SilentlyContinue) {
        throw "XianerShell.exe 正在运行：请先从托盘菜单退出，再运行基准测试。"
    }

    # 与 package.ps1 相同的产物定位逻辑（VS 多配置 / Ninja 单配置都支持）
    $candidates = Get-ChildItem -Path (Join-Path $root "build") -Recurse -Filter "XianerShell.exe" -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -notmatch "\\package\\" }
    $exe = $candidates | Where-Object { $_.FullName -match "\\$Configuration\\" } | Select-Object -First 1
    if (-not $exe) { $exe = $candidates | Sort-Object LastWriteTime -Descending | Select-Object -First 1 }
    if (-not $exe) { throw "未找到 XianerShell.exe，请先运行 scripts\build.ps1。" }

    $local = Join-Path $env:LOCALAPPDATA "XianerShell"
    if (-not (Test-Path $local)) { New-Item -ItemType Directory -Path $local | Out-Null }
    $settingsPath = Join-Path $local "settings.json"
    $logPath = Join-Path $local "shell.log"
    if (Test-Path $settingsPath) { $settingsBackup = [System.IO.File]::ReadAllBytes($settingsPath) }

    # 临时设置：Dock + 灵动岛 + 托盘镜像，固定项用内置默认；不写壁纸/账号
    $benchSettings = '{"version":1,"dock":{"visible":true,"tray":true,"monitor":"","items":[]},"island":{"visible":true,"monitor":""},"wallpaper":{"source":"none","path":"","fit":"fill"}}'
    [System.IO.File]::WriteAllText($settingsPath, $benchSettings, (New-Object System.Text.UTF8Encoding($false)))
    if (Test-Path $logPath) { Remove-Item -Force $logPath }

    $started = Get-Date
    $proc = Start-Process -FilePath $exe.FullName -PassThru

    # 等到镜像线程发布第一份快照（Dock 上的任务栏项与托盘项都到位）
    $deadline = (Get-Date).AddSeconds(25)
    while ((Get-Date) -lt $deadline) {
        if ($proc.HasExited) { throw "XianerShell.exe 启动后立即退出（exit code $($proc.ExitCode)）。" }
        if (Test-Path $logPath) {
            $text = Get-Content -Path $logPath -Raw -ErrorAction SilentlyContinue
            if ($text -and $text -match "Mirror: applied generation") { break }
        }
        Start-Sleep -Milliseconds 200
    }
    $readyMs = [math]::Round(((Get-Date) - $started).TotalMilliseconds)
    Start-Sleep -Seconds $SettleSeconds

    $proc.Refresh()
    if ($proc.HasExited) { throw "XianerShell.exe 在采样前退出。" }
    $wsMb = [math]::Round($proc.WorkingSet64 / 1MB, 1)
    $privMb = [math]::Round($proc.PrivateMemorySize64 / 1MB, 1)
    $threads = $proc.Threads.Count
    $handles = $proc.HandleCount
    $cpu0 = $proc.TotalProcessorTime.TotalSeconds
    $t0 = Get-Date
    Start-Sleep -Seconds $SampleSeconds
    $proc.Refresh()
    if ($proc.HasExited) { throw "XianerShell.exe 在采样期间退出。" }
    $cpu1 = $proc.TotalProcessorTime.TotalSeconds
    $elapsed = ((Get-Date) - $t0).TotalSeconds
    $cpuUsed = [math]::Round($cpu1 - $cpu0, 3)
    $cpuPct = [math]::Round(($cpu1 - $cpu0) / $elapsed * 100.0, 2)
    $procs = @(Get-Process -Name "XianerShell" -ErrorAction SilentlyContinue).Count

    $exeBytes = (Get-Item $exe.FullName).Length
    $zip = Get-ChildItem -Path (Join-Path $root "dist") -Filter "XianerShell-*.zip" -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime -Descending | Select-Object -First 1
    $zipBytes = if ($zip) { $zip.Length } else { 0 }

    $os = Get-CimInstance Win32_OperatingSystem
    $cpu = Get-CimInstance Win32_Processor | Select-Object -First 1
    $gpus = @(Get-CimInstance Win32_VideoController | ForEach-Object { $_.Name })
    $ramGb = [math]::Round((Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory / 1GB, 1)

    $lines = @()
    $lines += "Measured on $(Get-Date -Format 'yyyy-MM-dd HH:mm') by ``scripts/benchmark.ps1`` (Settle ${SettleSeconds}s, sample ${SampleSeconds}s):"
    $lines += ""
    $lines += "| Item | Value |"
    $lines += "|---|---|"
    $lines += "| OS | $($os.Caption) $($os.Version) build $($os.BuildNumber) |"
    $lines += "| CPU | $($cpu.Name) ($($cpu.NumberOfCores) cores / $($cpu.NumberOfLogicalProcessors) threads) |"
    $lines += "| Memory | $ramGb GB |"
    $lines += "| GPU | $($gpus -join ', ') |"
    $lines += "| ``XianerShell.exe`` | $('{0:N0}' -f $exeBytes) bytes ($([math]::Round($exeBytes / 1KB)) KB) |"
    if ($zip) {
        $lines += "| Package zip (``$($zip.Name)``) | $('{0:N0}' -f $zipBytes) bytes ($([math]::Round($zipBytes / 1KB)) KB) |"
    }
    $lines += "| Working set (Dock + island + taskbar/tray mirror, idle) | $wsMb MB |"
    $lines += "| Private bytes | $privMb MB |"
    $lines += "| Threads / handles | $threads / $handles |"
    $lines += "| Idle CPU over ${SampleSeconds} s | $cpuUsed s ($cpuPct% of one core) |"
    $lines += "| Processes | $procs |"
    $lines += "| Start to first mirrored snapshot | $readyMs ms |"

    $md = ($lines -join "`n")
    Write-Output $md
    if ($OutFile) {
        $outFull = if ([System.IO.Path]::IsPathRooted($OutFile)) { $OutFile } else { Join-Path $root $OutFile }
        [System.IO.File]::WriteAllText($outFull, $md + "`n", (New-Object System.Text.UTF8Encoding($false)))
        Write-Host "==> OK: $outFull" -ForegroundColor Green
    }
}
finally {
    if ($proc -and -not $proc.HasExited) {
        Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
        try { $proc.WaitForExit(3000) | Out-Null } catch { }
    }
    if ($settingsPath) {
        Start-Sleep -Milliseconds 300
        if ($null -ne $settingsBackup) {
            [System.IO.File]::WriteAllBytes($settingsPath, $settingsBackup)
        } elseif (Test-Path $settingsPath) {
            Remove-Item -Force $settingsPath -ErrorAction SilentlyContinue
        }
    }
    Pop-Location
}
