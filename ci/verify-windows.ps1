param(
    [Parameter(Mandatory = $true, Position = 0)]
    [string] $InstallDir
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

function Get-RequiredCommandPath {
    param([Parameter(Mandatory = $true)][string] $Name)

    $command = Get-Command $Name -ErrorAction SilentlyContinue
    if (-not $command) {
        throw "$Name not found on PATH"
    }
    return $command.Source
}

function Get-RequiredArtifact {
    param(
        [Parameter(Mandatory = $true)][string] $Root,
        [Parameter(Mandatory = $true)][string] $RelativePath
    )

    $path = Join-Path $Root $RelativePath
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "Missing artifact: $path"
    }

    $item = Get-Item -LiteralPath $path
    if ($item.Length -le 0) {
        throw "Empty artifact: $path"
    }

    Write-Host "$RelativePath : $($item.Length) bytes"
    return $item.FullName
}

function Assert-X64Artifact {
    param(
        [Parameter(Mandatory = $true)][string] $Dumpbin,
        [Parameter(Mandatory = $true)][string] $Path
    )

    $headers = & $Dumpbin /headers $Path
    if ($LASTEXITCODE -ne 0) {
        throw "dumpbin failed for: $Path"
    }

    $headerText = $headers -join "`n"
    if ($headerText -notmatch "(?i)(8664 machine|machine \((x64|amd64)\))") {
        throw "Artifact is not x64: $Path"
    }
}

$scriptDir = Split-Path -Parent $PSCommandPath
$repoRoot = Split-Path -Parent $scriptDir
Set-Location $repoRoot

$installRoot = (Resolve-Path -LiteralPath $InstallDir).Path
$dumpbin = Get-RequiredCommandPath "dumpbin.exe"
Write-Host "Using dumpbin: $dumpbin"
Write-Host "Verifying install directory: $installRoot"

$exports = (& $dumpbin /exports (Join-Path $installRoot "bin\partout.dll")) -join "`n"
if ($LASTEXITCODE -ne 0) { throw "Cannot inspect DLL exports" }
$hasCHeader = Test-Path -LiteralPath (Join-Path $installRoot "include\partout.h")
if (-not $hasCHeader) { throw "The SDK must install partout.h" }
if ($exports -notmatch '\bpartout_version\b') { throw "The core DLL must export the C ABI" }
if ($exports -match '\bpartout_daemon_bindings_set_platform\b') {
    throw "The platform binding must not be exported by the core DLL"
}
if ($exports -match '\s\?\S+' -or $exports -match '\spp_\w+') {
    throw "The core DLL must not export C++ symbols or private helpers"
}

$requiredArtifacts = @(
    "bin\partout.dll",
    "lib\partout.lib"
)
$hasWintun = Test-Path -LiteralPath (Join-Path $installRoot "lib\partout-wintun-runtime.lib") -PathType Leaf
$hasWinRT = Test-Path -LiteralPath (Join-Path $installRoot "lib\partout-winrt-runtime.lib") -PathType Leaf
if ($hasWintun -or $hasWinRT -or (Test-Path -LiteralPath (Join-Path $installRoot "include\partout\models"))) {
    $requiredArtifacts += "lib\partout-models.lib", "lib\partout-cpp-runtime.lib"
}

if ($hasWintun) {
    $null = Get-RequiredArtifact -Root $installRoot -RelativePath "include\partout\platform.h"
    $requiredArtifacts += "bin\wintun.dll", "lib\partout-wintun-runtime.lib"
}
if ($hasWinRT) {
    $null = Get-RequiredArtifact -Root $installRoot -RelativePath "include\partout\winrt\VpnChannelRuntime.h"
    $requiredArtifacts += "lib\partout-winrt-runtime.lib"
}

foreach ($artifact in $requiredArtifacts) {
    $path = Get-RequiredArtifact -Root $installRoot -RelativePath $artifact
    Assert-X64Artifact -Dumpbin $dumpbin -Path $path
}
