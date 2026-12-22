param(
    [ValidateSet("Release", "Debug")]
    [string]$Config = "Release",
    [switch]$RunTests
)

$ErrorActionPreference = "Stop"

$vsWhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vsPath = & $vsWhere -latest -products * -property installationPath
if (-not $vsPath) {
    throw "Visual Studio installation not found."
}

$cmake = Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if (-not (Test-Path $cmake)) {
    $cmake = (Get-Command cmake -ErrorAction Stop).Source
}

$buildDir = Join-Path $PSScriptRoot "build\arm64-$($Config.ToLower())"

Write-Host "Configuring CMake (ARM64 $Config)..."
& $cmake -S $PSScriptRoot -B $buildDir -A ARM64
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "Building SLUControl ($Config)..."
& $cmake --build $buildDir --config $Config --parallel
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$exePath = Join-Path $buildDir "$Config\SLUControl.exe"
Write-Host "Build succeeded: $exePath"

if ($RunTests) {
    $testExe = Join-Path $buildDir "$Config\SLUControlTests.exe"
    Write-Host "Running unit tests..."
    & $testExe
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
