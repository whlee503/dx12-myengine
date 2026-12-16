# myengine_game 입력 → 표시 지연 측정 (M9-2, 결정 0053, 0010의 방법).
# 자동 입력(--auto-input probe)이 D/A 탭을 보내고, LatencyProbe가 탭마다 키 이벤트 → 입력 샘플링 → 플레이어가 처음 움직인 프레임
# → 그 프레임의 GPU 완료(와 present 표시)를 잰다. 시간 처리(고정 스텝/가변 스텝) × frames in flight 1~3 × vsync on/off를 돈다.
#
# 사용: powershell -ExecutionPolicy Bypass -File tools\game-latency.ps1 [-Preset release] [-Taps 150] [-Out <폴더>]
#       [-TimeSteps fixed,variable] [-Extra "--render-blend extrapolate"] [-Tag 이름]
# 결과: <Out>\<조건>.csv(탭마다), <Out>\<조건>.txt(로그), <Out>\summary.txt("Latency probe:" 줄 모음)
param(
    [string]$Preset = "release",
    [int]$Taps = 150,
    [string]$Out = "",
    [string[]]$TimeSteps = @("fixed", "variable"),
    [string]$Extra = "",
    [string]$Tag = ""
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root "build\$Preset\bin\myengine_game.exe"
if (-not (Test-Path $exe)) {
    throw "myengine_game.exe가 없다: $exe"
}
if ($Out -eq "") {
    $Out = Join-Path $root "build\$Preset\game-latency"
}
New-Item -ItemType Directory -Force $Out | Out-Null

$lines = @()
foreach ($timeStep in $TimeSteps) {
    foreach ($vsync in @("--vsync", "--no-vsync")) {
        foreach ($fif in 1..3) {
            $name = "$($Tag)$($timeStep)_$($vsync.TrimStart('-'))_fif$fif"
            $csv = Join-Path $Out "$name.csv"
            $log = Join-Path $Out "$name.txt"
            $arguments = @("--time-step", $timeStep, $vsync, "--frames-in-flight", "$fif", "--auto-input", "probe", "--probe-taps", "$Taps",
                "--latency-csv", "`"$csv`"")
            if ($Extra -ne "") { $arguments += $Extra.Split(" ") }
            $p = Start-Process -FilePath $exe -ArgumentList $arguments -Wait -PassThru -NoNewWindow -RedirectStandardOutput $log
            $probe = Select-String -Path $log -Pattern "Latency probe:" | Select-Object -Last 1
            $summary = Select-String -Path $log -Pattern "Game loop summary:" | Select-Object -Last 1
            $lines += "$name | exit $($p.ExitCode) | $($probe.Line) | $($summary.Line)"
        }
    }
}
$lines | Set-Content -Path (Join-Path $Out "summary.txt") -Encoding utf8
$lines | ForEach-Object { Write-Output $_ }
