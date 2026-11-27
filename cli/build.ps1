# SPDX-FileCopyrightText: 2026 Davide De Rosa
# SPDX-License-Identifier: GPL-3.0

param(
    [Parameter(Position = 0)]
    [ValidateSet("x64", "ARM64")]
    [string]$Arch,
    [Parameter(Position = 1)]
    [ValidateSet("Debug", "Release", "RelWithDebInfo", "MinSizeRel")]
    [string]$Configuration = "Release"
)

$ErrorActionPreference = "Stop"
if (-not $Arch) {
    $hostArchitecture = $env:PROCESSOR_ARCHITEW6432
    if (-not $hostArchitecture) {
        $hostArchitecture = $env:PROCESSOR_ARCHITECTURE
    }
    $Arch = switch ($hostArchitecture) {
        "AMD64" { "x64" }
        "ARM64" { "arm64" }
        default { throw "Unsupported host architecture: $hostArchitecture" }
    }
}
$architecture = $Arch.ToLowerInvariant()
$buildDirectory = Join-Path $PSScriptRoot "build/$architecture"
$outputDirectory = Join-Path $PSScriptRoot "out/$architecture"

& cmake -S $PSScriptRoot -B $buildDirectory -G "Visual Studio 17 2022" -A $Arch
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& cmake --build $buildDirectory --config $Configuration --target partout-cli --parallel
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& cmake --install $buildDirectory --config $Configuration --prefix $outputDirectory
exit $LASTEXITCODE
