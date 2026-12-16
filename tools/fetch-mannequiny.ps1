# GDQuest godot-3d-mannequin의 Mannequiny 0.3.0(glb, 스킨드 사람형 + 애니메이션 10개)을 assets/external/Mannequiny/에 받는다.
# 커밋을 고정하고 파일마다 SHA256을 확인한다. 이미 받은 파일은 해시가 맞으면 다시 받지 않는다.
# 에셋은 커밋하지 않는다 (assets/external/는 .gitignore에 있다).
# 근거: docs/tech/skeletal-dynamic.md "에셋" 절 (후보 셋 중 고른 이유)
#
# 사용: powershell -ExecutionPolicy Bypass -File tools\fetch-mannequiny.ps1 [-Destination <폴더>] [-Force]
# 결과: <Destination>\mannequiny-0.3.0.glb (기본 Destination은 <저장소>\assets\external\Mannequiny)
# 라이선스: 저장소는 이중 라이선스다. 코드는 MIT, 아트 에셋은 CC BY 4.0 (GDQuest and contributors, https://www.gdquest.com/).
#           받은 LICENSE에 그 문구가 있다.
param(
    [string]$Destination = "",
    [switch]$Force
)

$ErrorActionPreference = "Stop"
# PowerShell 5.1의 기본 TLS 설정은 GitHub에 붙지 못할 수 있다.
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$Commit = "d48a4fdb49a3930f38cdbeb854cf5be3ae4b6b2a"   # GDQuest/godot-3d-mannequin, 2021-08-04
$BaseUrl = "https://raw.githubusercontent.com/GDQuest/godot-3d-mannequin/$Commit"

if ($Destination -eq "") {
    $root = Split-Path -Parent $PSScriptRoot
    $Destination = Join-Path $root "assets\external\Mannequiny"
}

# 저장소 안 경로, 받을 이름, SHA256, 크기(B).
$Files = @(
    @("LICENSE", "LICENSE", "571ec1d87f266565d599dbeff1ba59ad24416b6c2703fe8cd70f867e4ce4dc8a", 1476),
    @("godot/assets/3d/mannequiny/mannequiny-0.3.0.glb", "mannequiny-0.3.0.glb",
      "8005cc2ab9221ad605be2d1cbb89eea894583e72bd5f50a5fbe40243a64f0493", 1843984)
)

function Get-Sha256([string]$path) {
    return (Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash.ToLowerInvariant()
}

if (-not (Test-Path $Destination)) { New-Item -ItemType Directory -Path $Destination | Out-Null }

$downloaded = 0
$skipped = 0
$bytes = 0
$sw = [Diagnostics.Stopwatch]::StartNew()

foreach ($entry in $Files) {
    $src = $entry[0]
    $name = $entry[1]
    $expected = $entry[2]
    $size = $entry[3]
    $target = Join-Path $Destination $name

    if (-not $Force -and (Test-Path $target) -and ((Get-Sha256 $target) -eq $expected)) {
        $skipped++
        continue
    }

    $tmp = "$target.part"
    Invoke-WebRequest -UseBasicParsing -Uri "$BaseUrl/$src" -OutFile $tmp
    $actualSize = (Get-Item -LiteralPath $tmp).Length
    $actual = Get-Sha256 $tmp
    if ($actual -ne $expected) {
        Remove-Item -LiteralPath $tmp
        throw "SHA256이 맞지 않는다: $src (기대 $expected / $size B, 실제 $actual / $actualSize B)"
    }
    Move-Item -Force -LiteralPath $tmp -Destination $target
    $bytes += $actualSize
    $downloaded++
}

$sw.Stop()
Write-Host ("Mannequiny: 받음 {0}개 ({1:N1}MB), 이미 있음 {2}개, {3:N1}초" -f $downloaded, ($bytes / 1MB), $skipped, $sw.Elapsed.TotalSeconds)
Write-Host ("경로: {0}" -f (Join-Path $Destination "mannequiny-0.3.0.glb"))
