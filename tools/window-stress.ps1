# 창 크기 변경, 최소화/복원, 최대화/복원을 반복한 뒤 창을 닫고, 종료 코드와 검증 요약을 출력한다.
# 다른 프로세스에서 SetWindowPos/ShowWindow를 호출하므로 실제 WM_SIZE 경로를 그대로 탄다.
#
# 사용: powershell -ExecutionPolicy Bypass -File tools\window-stress.ps1 [-Preset debug] [-Iterations 30] [-ExtraArgs "--no-vsync"] [-Scenario modal]
# -Scenario modal: 크기 반복 대신 Win32 모달 크기 루프(WM_SYSCOMMAND SC_SIZE + 오른쪽 화살표 4번 + Enter, PostMessage) 뒤 WM_CLOSE를
#   한 번 보내고 5초 안에 끝나는지 본다 (M3에서 본 "모달 루프 뒤 WM_CLOSE가 처리되지 않음" 재현용, M5-2).
# 종료 코드는 myengine.exe의 종료 코드를 그대로 돌려준다 (0 정상, 2 경고나 남은 객체, 3 치명적 오류).
param(
    [string]$Preset = "debug",
    [int]$Iterations = 30,
    [string]$ExtraArgs = "",
    [string]$Scenario = "resize"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root "build\$Preset\bin\myengine.exe"
if (-not (Test-Path $exe)) { throw "$exe 이 없다. 먼저 빌드한다." }

Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class Win32 {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
    [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr ctx);
}
"@

# 이 스크립트도 per-monitor DPI를 인식해야 GetClientRect가 실제 픽셀 크기를 돌려준다.
[Win32]::SetProcessDpiAwarenessContext([IntPtr](-4)) | Out-Null

$log = Join-Path $env:TEMP "myengine-window-stress.log"
$argList = @() + ($ExtraArgs -split " " | Where-Object { $_ })
$proc = if ($argList.Count -gt 0) {
    Start-Process $exe -ArgumentList $argList -RedirectStandardOutput $log -PassThru
} else {
    Start-Process $exe -RedirectStandardOutput $log -PassThru
}

# ExitCode를 읽으려면 핸들을 미리 잡아 둬야 한다 (Start-Process -PassThru의 알려진 동작).
$null = $proc.Handle

# 창이 뜰 때까지 기다린다.
for ($i = 0; $i -lt 100 -and $proc.MainWindowHandle -eq 0; $i++) { Start-Sleep -Milliseconds 100; $proc.Refresh() }
$hwnd = $proc.MainWindowHandle
if ($hwnd -eq 0) { $proc.Kill(); throw "창을 찾지 못했다." }
Start-Sleep -Milliseconds 500

# 클라이언트 영역 가운데 픽셀 (PW_RENDERFULLCONTENT = 2 로 flip model 내용까지 가져온다).
function Get-CenterPixel {
    $r = New-Object Win32+RECT
    [Win32]::GetClientRect($hwnd, [ref]$r) | Out-Null
    $bmp = New-Object System.Drawing.Bitmap ([Math]::Max($r.Right, 1)), ([Math]::Max($r.Bottom, 1))
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $hdc = $g.GetHdc()
    [Win32]::PrintWindow($hwnd, $hdc, 3) | Out-Null   # PW_CLIENTONLY | PW_RENDERFULLCONTENT
    $g.ReleaseHdc($hdc)
    $c = $bmp.GetPixel([int]($r.Right / 2), [int]($r.Bottom / 2))
    $g.Dispose(); $bmp.Dispose()
    return "{0},{1},{2} (client {3}x{4})" -f $c.R, $c.G, $c.B, $r.Right, $r.Bottom
}

Write-Host "가운데 픽셀 (시작, 큐브 또는 clear 색): $(Get-CenterPixel)"

if ($Scenario -eq "modal") {
    $wr = New-Object Win32+RECT
    [Win32]::GetWindowRect($hwnd, [ref]$wr) | Out-Null
    $before = $wr.Right - $wr.Left
    [Win32]::PostMessage($hwnd, 0x0112, [IntPtr]0xF000, [IntPtr]::Zero) | Out-Null   # WM_SYSCOMMAND SC_SIZE (키보드 모달 크기 루프)
    Start-Sleep -Milliseconds 300
    foreach ($k in 0x27, 0x27, 0x27, 0x27, 0x0D) {   # VK_RIGHT 4번, VK_RETURN
        [Win32]::PostMessage($hwnd, 0x0100, [IntPtr]$k, [IntPtr]1) | Out-Null
        Start-Sleep -Milliseconds 50
        [Win32]::PostMessage($hwnd, 0x0101, [IntPtr]$k, [IntPtr]0xC0000001) | Out-Null
        Start-Sleep -Milliseconds 50
    }
    Start-Sleep -Milliseconds 500
    [Win32]::GetWindowRect($hwnd, [ref]$wr) | Out-Null
    Write-Host "모달 크기 루프: 창 너비 $before -> $($wr.Right - $wr.Left)"
    [Win32]::PostMessage($hwnd, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null   # WM_CLOSE
    if (-not $proc.WaitForExit(5000)) {
        Write-Host "WM_CLOSE 뒤 5초가 지나도 끝나지 않았다. 다시 보낸다."
        [Win32]::PostMessage($hwnd, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
        if (-not $proc.WaitForExit(10000)) { $proc.Kill(); throw "두 번째 WM_CLOSE에도 끝나지 않았다." }
        Write-Host "두 번째 WM_CLOSE로 끝났다 (현상 재현)."
    } else {
        Write-Host "첫 WM_CLOSE로 끝났다."
    }
    Get-Content $log | Select-String "\[warn\]|\[error\]|Validation summary" | ForEach-Object { Write-Host $_.Line }
    Write-Host "exit code: $($proc.ExitCode) (log: $log)"
    exit $proc.ExitCode
}

$SWP_NOMOVE_NOZORDER = 0x0002 -bor 0x0004
$rand = New-Object System.Random 1
for ($i = 0; $i -lt $Iterations; $i++) {
    [Win32]::SetWindowPos($hwnd, [IntPtr]::Zero, 0, 0, $rand.Next(200, 1600), $rand.Next(150, 1000), $SWP_NOMOVE_NOZORDER) | Out-Null
    Start-Sleep -Milliseconds 30
    if ($i % 5 -eq 0) {
        [Win32]::ShowWindow($hwnd, 6) | Out-Null   # SW_MINIMIZE
        Start-Sleep -Milliseconds 100
        [Win32]::ShowWindow($hwnd, 9) | Out-Null   # SW_RESTORE
        Start-Sleep -Milliseconds 50
    }
    if ($i % 10 -eq 0) {
        [Win32]::ShowWindow($hwnd, 3) | Out-Null   # SW_MAXIMIZE
        Start-Sleep -Milliseconds 100
        [Win32]::ShowWindow($hwnd, 9) | Out-Null
        Start-Sleep -Milliseconds 50
    }
}
Start-Sleep -Milliseconds 300
Write-Host "가운데 픽셀 (반복 후): $(Get-CenterPixel)"

# 최소화한 상태에서 닫기도 확인한다.
[Win32]::ShowWindow($hwnd, 6) | Out-Null
Start-Sleep -Milliseconds 200
[Win32]::PostMessage($hwnd, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null   # WM_CLOSE
if (-not $proc.WaitForExit(30000)) { $proc.Kill(); throw "30초 안에 끝나지 않았다." }

$lines = Get-Content $log
$resizes = ($lines | Select-String "Swapchain resized").Count
Write-Host "Swapchain resize 횟수: $resizes"
$lines | Select-String "\[warn\]|\[error\]|Validation summary|Frames:" | ForEach-Object { Write-Host $_.Line }
Write-Host "exit code: $($proc.ExitCode) (log: $log)"
exit $proc.ExitCode
