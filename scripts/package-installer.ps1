[CmdletBinding()]
param(
    [string]$Version = '1.0.1',
    [switch]$SkipBuild,
    [string]$ReleaseDirectory = 'out'
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$distDir = Join-Path $repoRoot 'dist'
$releaseDir = if ([IO.Path]::IsPathRooted($ReleaseDirectory)) { $ReleaseDirectory } else { Join-Path $repoRoot $ReleaseDirectory }
$makensis = Join-Path $repoRoot '.toolchain\w64devkit\bin\makensis.exe'
$nsiScript = Join-Path $repoRoot 'installer\scrcpy-tray.nsi'
$iconPath = Join-Path $repoRoot 'app\data\icon.ico'

if (-not $SkipBuild) {
    $buildScript = Join-Path $PSScriptRoot 'build.ps1'
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $buildScript -Release -Tests -TrayVersion $Version
    if ($LASTEXITCODE -ne 0) {
        throw "build.ps1 failed with exit code $LASTEXITCODE"
    }
}

if (-not (Test-Path -LiteralPath (Join-Path $distDir 'scrcpy-tray.exe') -PathType Leaf)) {
    throw "dist\scrcpy-tray.exe not found. Run without -SkipBuild first."
}
if (-not (Test-Path -LiteralPath $makensis -PathType Leaf)) {
    throw "makensis.exe not found at $makensis"
}

if (Test-Path -LiteralPath $releaseDir) {
    Remove-Item -LiteralPath $releaseDir -Recurse -Force
}
New-Item -ItemType Directory -Path $releaseDir -Force | Out-Null

$installerName = "scrcpy-tray-Setup-v$Version-win64.exe"
$installerPath = Join-Path $releaseDir $installerName
$portableName = "scrcpy-tray-v$Version-win64-portable.zip"
$portablePath = Join-Path $releaseDir $portableName
$checksumsPath = Join-Path $releaseDir 'SHA256SUMS.txt'

Write-Host "[nsis] building $installerName"
& $makensis /V2 /INPUTCHARSET UTF8 `
    "-DAPP_VERSION=$Version" `
    "-DDIST_DIR=$distDir" `
    "-DICON_PATH=$iconPath" `
    "-DOUT_FILE=$installerPath" `
    $nsiScript
if ($LASTEXITCODE -ne 0) {
    throw "makensis failed with exit code $LASTEXITCODE"
}

Write-Host "[zip] creating $portableName"
Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::CreateFromDirectory($distDir, $portablePath, [System.IO.Compression.CompressionLevel]::Optimal, $false)

Write-Host "[sha256] writing SHA256SUMS.txt"
$lines = @()
foreach ($artifact in @($installerPath, $portablePath)) {
    $hash = (Get-FileHash -LiteralPath $artifact -Algorithm SHA256).Hash.ToLowerInvariant()
    $name = Split-Path -Leaf $artifact
    $lines += "$hash  $name"
}
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText($checksumsPath, ($lines -join "`n") + "`n", $utf8NoBom)

Write-Host "[done] release artifacts in $releaseDir"
Get-ChildItem -LiteralPath $releaseDir | Select-Object Name, Length | Format-Table -AutoSize
Get-Content -LiteralPath $checksumsPath
