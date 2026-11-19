# SPDX-FileCopyrightText: 2026 Davide De Rosa
# SPDX-License-Identifier: GPL-3.0

param(
    [ValidateSet("Debug", "Release", "RelWithDebInfo", "MinSizeRel")]
    [string]$Configuration = "Release"
)

$ErrorActionPreference = "Stop"
$buildDirectory = Join-Path $PSScriptRoot "build"
$outputDirectory = Join-Path $PSScriptRoot "out"

& cmake -S $PSScriptRoot -B $buildDirectory
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& cmake --build $buildDirectory --config $Configuration --target partout-cli --parallel
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& cmake --install $buildDirectory --config $Configuration --prefix $outputDirectory
exit $LASTEXITCODE
