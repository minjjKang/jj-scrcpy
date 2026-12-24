[CmdletBinding()]
param(
    [string]$BuildDirectory = 'build',
    [string]$DistDirectory = 'dist',
    [string]$ConfigPath = '.toolchain\build.local.json',
    [switch]$Release,
    [switch]$Tests,
    [switch]$Reconfigure,
    [string]$TrayVersion = ''
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$resolvedConfig = if ([IO.Path]::IsPathRooted($ConfigPath)) { $ConfigPath } else { Join-Path $repoRoot $ConfigPath }
if (-not (Test-Path -LiteralPath $resolvedConfig -PathType Leaf)) {
    throw "Toolchain config not found: $resolvedConfig. Run scripts/bootstrap-toolchain.py first."
}

$cfg = Get-Content -LiteralPath $resolvedConfig -Raw | ConvertFrom-Json
$resolvedBuild = if ([IO.Path]::IsPathRooted($BuildDirectory)) { $BuildDirectory } else { Join-Path $repoRoot $BuildDirectory }
$resolvedDist = if ([IO.Path]::IsPathRooted($DistDirectory)) { $DistDirectory } else { Join-Path $repoRoot $DistDirectory }

$envNames = @('PATH', 'CC', 'AR', 'WINDRES', 'PKG_CONFIG', 'PKG_CONFIG_PATH', 'NINJA')
$origEnv = @{}
foreach ($name in $envNames) {
    $origEnv[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
}

function Format-MesonCmd {
    param([string]$Path)
    if ($Path -match '\s') { return '"' + $Path + '"' }
    return $Path
}

try {
    $env:PATH = "$($cfg.compilerBinDirectory);$($cfg.runtimeDirectory);$env:PATH"
    $env:CC = Format-MesonCmd $cfg.compiler
    $env:AR = Format-MesonCmd $cfg.archiver
    $env:WINDRES = Format-MesonCmd $cfg.windres
    $env:PKG_CONFIG = Format-MesonCmd $cfg.pkgConfig
    $env:PKG_CONFIG_PATH = ($cfg.pkgConfigDirectories -join ';')
    $env:NINJA = $cfg.ninja

    $buildType = if ($Release) { 'release' } else { 'debugoptimized' }
    $stripFlag = if ($Release) { 'true' } else { 'false' }

    $mesonArgs = @(
        '-Dcompile_server=false',
        '-Dportable=true',
        '-Dusb=false',
        '-Dd3d11va=true',
        "-Dtests=$($Tests.IsPresent.ToString().ToLowerInvariant())",
        "-Dbuildtype=$buildType",
        "-Dstrip=$stripFlag"
    )

    if ($TrayVersion) {
        $mesonArgs += "-Dtray_version=$TrayVersion"
    }
    $coreData = Join-Path $resolvedBuild 'meson-private\coredata.dat'
    if (-not (Test-Path -LiteralPath $coreData)) {
        Write-Host "[meson] setup $resolvedBuild ($buildType)"
        & $cfg.meson setup $resolvedBuild $repoRoot @mesonArgs
        if ($LASTEXITCODE -ne 0) { throw "meson setup failed with exit code $LASTEXITCODE" }
    } elseif ($Reconfigure) {
        Write-Host "[meson] reconfigure $resolvedBuild ($buildType)"
        & $cfg.meson setup --reconfigure $resolvedBuild $repoRoot @mesonArgs
        if ($LASTEXITCODE -ne 0) { throw "meson reconfigure failed with exit code $LASTEXITCODE" }
    } else {
        Write-Host "[meson] configure $resolvedBuild ($buildType)"
        & $cfg.meson configure $resolvedBuild @mesonArgs
        if ($LASTEXITCODE -ne 0) { throw "meson configure failed with exit code $LASTEXITCODE" }
    }

    Write-Host "[meson] compile $resolvedBuild"
    & $cfg.meson compile -C $resolvedBuild
    if ($LASTEXITCODE -ne 0) { throw "meson compile failed with exit code $LASTEXITCODE" }

    if ($Tests) {
        Write-Host "[meson] test $resolvedBuild"
        & $cfg.meson test -C $resolvedBuild --print-errorlogs
        if ($LASTEXITCODE -ne 0) { throw "meson test failed with exit code $LASTEXITCODE" }
    }

    # Stage portable output into dist/
    $exeCandidates = @(
        (Join-Path $resolvedBuild 'app\scrcpy-tray.exe'),
        (Join-Path $resolvedBuild 'app\scrcpy.exe')
    )
    $builtExe = $exeCandidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
    if (-not $builtExe) {
        throw "Could not find compiled executable under $(Join-Path $resolvedBuild 'app')"
    }

    if (Test-Path -LiteralPath $resolvedDist) {
        Remove-Item -LiteralPath $resolvedDist -Recurse -Force
    }
    New-Item -ItemType Directory -Path $resolvedDist -Force | Out-Null

    Copy-Item -LiteralPath $builtExe -Destination $resolvedDist -Force

    $runtimeFiles = @(
        'scrcpy-server',
        'adb.exe',
        'AdbWinApi.dll',
        'AdbWinUsbApi.dll',
        'SDL3.dll'
    )
    # Include all DLLs from the scrcpy runtime directory (FFmpeg, libusb if needed, etc.)
    Get-ChildItem -LiteralPath $cfg.runtimeDirectory -Filter '*.dll' -File | ForEach-Object {
        if ($runtimeFiles -notcontains $_.Name) {
            $runtimeFiles += $_.Name
        }
    }

    foreach ($fileName in $runtimeFiles) {
        $srcPath = Join-Path $cfg.runtimeDirectory $fileName
        if (Test-Path -LiteralPath $srcPath -PathType Leaf) {
            Copy-Item -LiteralPath $srcPath -Destination $resolvedDist -Force
        }
    }

    foreach ($iconName in @('scrcpy.png', 'disconnected.png')) {
        $iconPath = Join-Path $repoRoot "app\data\$iconName"
        if (Test-Path -LiteralPath $iconPath -PathType Leaf) {
            Copy-Item -LiteralPath $iconPath -Destination $resolvedDist -Force
        }
    }

    Write-Host "[done] staged portable build to $resolvedDist"
    Get-ChildItem -LiteralPath $resolvedDist | Select-Object Name, Length | Format-Table -AutoSize
} finally {
    foreach ($name in $envNames) {
        [Environment]::SetEnvironmentVariable($name, $origEnv[$name], 'Process')
    }
}
