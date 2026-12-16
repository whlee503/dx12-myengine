# myengine_game 결정론 통합 테스트 (M9-2, 결정 0054; M9-4 규칙 경로 결정 0063; M11-2 Sponza 기본 레벨 결정 0084·0085).
# 자동 입력(--auto-input demo: 시작 → 웨이포인트를 따라 클리어 → 재시작 → 시간 초과 → 재시작 → 무작위)으로 스텝 입력을 한 번 기록하고, vsync on/off × frames in flight 1~3 × 렌더 스레드 켬/끔의
# 12조합으로 재생한다. 재생은 스텝마다 기록의 상태 해시와 비교하고(GameLoop), 끝 해시를 "Replay check:" 줄에 남긴다.
# 모든 재생이 "match"이고 끝 해시가 기록과 같아야 통과다. 기록에 시작, 클리어, 시간 초과, 재시작이 다 들어 있어야 한다
# ("Game rules:" 줄). 낙하 실패는 세기만 한다: 기본 레벨(Sponza 1층)에는 떨어질 곳이 없다 (결정 0080). 그레이박스(--level greybox)의
# 낙하 규칙과 그 기록·재생은 단위 테스트(myengine_game_tests)가 덮는다.
# 제한 시간은 15초로 줄여 기록한다 (--time-limit): Sponza 규칙 경로의 클리어(약 9.6 s)가 들어가고, 시간 초과 구간이 짧다.
# 스텝 3600(30 s) = 시작 + 클리어 + 시간 초과 15 s + 무작위 몇 초. 재생은 기록 머리의 레벨, 제한 시간, 시작 상태를 따른다 (결정 0063, 0081).
#
# 사용: powershell -ExecutionPolicy Bypass -File tools\game-determinism.ps1 [-Preset release] [-Steps 3600] [-TimeLimit 15] [-Out <폴더>]
#       [-NoScene] [-DebugLayer]
# 결과: <Out>\record.bin, 실행마다 로그, <Out>\summary.txt. 하나라도 어긋나면 종료 코드 1.
param(
    [string]$Preset = "release",
    [int]$Steps = 3600,
    [int]$TimeLimit = 15,
    [string]$Out = "",
    [switch]$NoScene,
    [switch]$DebugLayer
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root "build\$Preset\bin\myengine_game.exe"
if (-not (Test-Path $exe)) {
    throw "myengine_game.exe가 없다: $exe"
}
if ($Out -eq "") {
    $Out = Join-Path $root "build\$Preset\game-determinism"
}
New-Item -ItemType Directory -Force $Out | Out-Null
$record = Join-Path $Out "record.bin"

$common = @()
if ($NoScene) { $common += "--no-scene" }
if ($DebugLayer) { $common += "--debug-layer" }

function Invoke-Game([string]$name, [string[]]$arguments) {
    $log = Join-Path $Out "$name.txt"
    $p = Start-Process -FilePath $exe -ArgumentList $arguments -Wait -PassThru -NoNewWindow -RedirectStandardOutput $log
    return @{ Code = $p.ExitCode; Log = $log }
}

function Get-Line([string]$log, [string]$pattern) {
    $line = Select-String -Path $log -Pattern $pattern | Select-Object -Last 1
    if ($null -eq $line) { return "" }
    return $line.Line
}

$lines = @()
$failed = $false

# 기록: vsync on, frames in flight 2, 렌더 스레드 켬 (기본 설정).
$r = Invoke-Game "record" (@("--steps", "$Steps", "--auto-input", "demo", "--time-limit", "$TimeLimit", "--record", "`"$record`"") + $common)
$state = Get-Line $r.Log "Game state:"
if ($r.Code -ne 0 -or $state -eq "") {
    throw "기록 실행 실패 (종료 코드 $($r.Code)): $($r.Log)"
}
$recordedHash = ([regex]::Match($state, "hash ([0-9a-f]{16})")).Groups[1].Value
$rules = Get-Line $r.Log "Game rules: phase"
$lines += "record: exit $($r.Code) | $state | $rules"
$counts = @{}
foreach ($name in @("starts", "cleared", "failed \(fell\)", "failed \(time up\)", "restarts")) {
    $counts[$name] = [int]([regex]::Match($rules, "$name (\d+)")).Groups[1].Value
}
# 낙하(failed (fell))는 세기만 한다 (위 머리 설명).
$required = @("starts", "cleared", "failed \(time up\)", "restarts")
$missing = @($counts.GetEnumerator() | Where-Object { $required -contains $_.Key -and $_.Value -lt 1 } | ForEach-Object { $_.Key })
if ($missing.Count -gt 0) {
    $lines += "record is missing rule transitions: $($missing -join ', ')"
    $failed = $true
}

foreach ($vsync in @("--vsync", "--no-vsync")) {
    foreach ($fif in 1..3) {
        foreach ($thread in @("--render-thread", "--no-render-thread")) {
            $name = "replay_$($vsync.TrimStart('-'))_fif$($fif)_$($thread.TrimStart('-'))"
            $r = Invoke-Game $name (@("--replay", "`"$record`"", $vsync, "--frames-in-flight", "$fif", $thread) + $common)
            $check = Get-Line $r.Log "Replay check:"
            $summary = Get-Line $r.Log "Game loop summary:"
            $hash = ([regex]::Match($check, "final hash ([0-9a-f]{16})")).Groups[1].Value
            $ok = ($r.Code -eq 0) -and ($check -match ": match$") -and ($hash -eq $recordedHash)
            if (-not $ok) { $failed = $true }
            $verdict = if ($ok) { "OK" } else { "FAILED" }
            $lines += "$name : $verdict | exit $($r.Code) | $check | $summary"
        }
    }
}

$result = if ($failed) { "FAILED" } else { "all replays match (hash $recordedHash)" }
$lines += "result: $result"
$lines | Set-Content -Path (Join-Path $Out "summary.txt") -Encoding utf8
$lines | ForEach-Object { Write-Output $_ }
if ($failed) { exit 1 }
exit 0
