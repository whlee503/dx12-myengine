# profile 빌드를 띄우고 tracy-capture로 붙어 .tracy를 남긴 뒤, tracy-csvexport로 zone 집계를 뽑는다.
#
# 앱 출력(stdout, stderr)은 파일로 받는다. 파이프로 받고 캡처가 끝날 때까지 읽지 않으면, 로그가 파이프 버퍼(4 KiB)를
# 넘는 순간 Log::Write의 WriteFile이 막혀 게임 스레드가 멈춘다. 그러면 Tracy에는 첫 프레임 뒤 데이터가 끊긴 것처럼
# 보이고, 시간 제한 없이 잡으면 종료 때 서로 기다리며 멈춘다 (M4-0, 결정 0030).
#
# Tracy 도구는 저장소에 없다. GitHub 릴리스의 windows-0.14.1.zip(SHA256 f7499d74…58c97fb5, 결정 0006)을 풀어
# -TracyDir로 넘긴다. 클라이언트(cmake/Dependencies.cmake)와 버전이 같아야 붙는다.
#
# 사용: powershell -ExecutionPolicy Bypass -File tools\tracy-capture.ps1 -TracyDir <폴더> [-Name sponza]
#         [-Seconds 5] [-Delay 3] [-AppArgs "--no-vsync --scene sponza --frames 60000"]
#   -Seconds 0이면 시간 제한 없이 앱이 끝날 때까지 잡는다 (앱에 --frames를 준다).
#   -Delay는 앱을 띄운 뒤 붙기까지 기다리는 초다. Tracy는 붙기 전 이벤트도 메모리에 모아 두었다가 보낸다.
# 결과: <OutDir>\<Name>.tracy, <Name>_app.log, <Name>_zones.csv (기본 OutDir은 build\<Preset>\tracy, 커밋하지 않는다)
# 종료 코드: 앱의 종료 코드. 앱이 -TimeoutSeconds 안에 끝나지 않으면 강제로 끝내고 4를 돌려준다.
param(
    [Parameter(Mandatory = $true)][string]$TracyDir,
    [string]$Preset = "profile",
    [string]$Name = "capture",
    [string]$OutDir = "",
    [double]$Seconds = 5,
    [double]$Delay = 3,
    [int]$TimeoutSeconds = 300,
    [string]$AppArgs = ""
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root "build\$Preset\bin\myengine.exe"
if (-not (Test-Path $exe)) { throw "$exe 이 없다. 먼저 빌드한다." }
$capture = Join-Path $TracyDir "tracy-capture.exe"
$csvexport = Join-Path $TracyDir "tracy-csvexport.exe"
if (-not (Test-Path $capture) -or -not (Test-Path $csvexport)) { throw "$TracyDir 에 tracy-capture.exe, tracy-csvexport.exe가 없다." }
if ($OutDir -eq "") { $OutDir = Join-Path $root "build\$Preset\tracy" }
New-Item -ItemType Directory -Force $OutDir | Out-Null

$trace = Join-Path $OutDir "$Name.tracy"
$appLog = Join-Path $OutDir "${Name}_app.log"
$appErr = Join-Path $OutDir "${Name}_app.err.log"
$zones = Join-Path $OutDir "${Name}_zones.csv"

# 앱 출력은 파일로 (위 설명). Start-Process의 ArgumentList는 문자열 하나로 넘긴다 (window-stress.ps1과 같다).
$startArgs = @{ FilePath = $exe; WorkingDirectory = $root; RedirectStandardOutput = $appLog; RedirectStandardError = $appErr; PassThru = $true }
if ($AppArgs -ne "") { $startArgs.ArgumentList = $AppArgs }
$app = Start-Process @startArgs
$null = $app.Handle   # 종료 코드를 읽으려면 핸들을 잡아 둔다 (PowerShell 5.1)
Start-Sleep -Milliseconds ([int]($Delay * 1000))

$captureArgs = @("-a", "127.0.0.1", "-o", $trace, "-f")
if ($Seconds -gt 0) { $captureArgs += @("-s", "$Seconds") }
$captureOutput = & $capture @captureArgs 2>&1 | ForEach-Object { "$_" }
$captureExit = $LASTEXITCODE

if (-not $app.WaitForExit($TimeoutSeconds * 1000)) {
    Stop-Process -Id $app.Id -Force
    Write-Host "앱이 ${TimeoutSeconds}초 안에 끝나지 않아 강제로 끝냈다."
    $appExit = 4
} else {
    $app.WaitForExit()
    $appExit = $app.ExitCode
}

# tracy-capture는 진행 표시를 \r로 덮어 쓴다. 마지막 요약 줄만 남긴다.
$summary = ($captureOutput -join "`n") -split "[`r`n]+" | Where-Object { $_ -match "^(Frames|Time span|Zones|Elapsed time|Trace size)" }
Write-Host "tracy-capture 종료 코드 $captureExit"
$summary | ForEach-Object { Write-Host "  $_" }

if (Test-Path $trace) {
    & $csvexport $trace | Out-File -Encoding utf8 $zones
    Write-Host "zone (이름, 횟수):"
    Import-Csv $zones | Sort-Object { [int64]$_.counts } -Descending | ForEach-Object { Write-Host ("  {0,-28} {1}" -f $_.name, $_.counts) }
}
Write-Host "앱 종료 코드 $appExit, 로그 $appLog"
exit $appExit
