param(
    [ValidateSet("Release", "Debug")]
    [string]$Config = "Release",
    [switch]$ConfigureOnly,
    [switch]$BuildOnly,
    [switch]$RunTests,
    [string[]]$Targets = @()
)

$ErrorActionPreference = "Stop"

$vswhere = "C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) {
    throw "Visual Studio with C++ x64 tools not found."
}

$vcvars = Join-Path $vsPath "VC\Auxiliary\Build\vcvars64.bat"
$cmake  = Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
$ninja  = Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"

$buildDir = Join-Path $PSScriptRoot "build"
New-Item -ItemType Directory -Force -Path $buildDir | Out-Null

$lines = @(
    "@echo off",
    "set VSLANG=1033",
    # ninja reads header dependencies from cl output: without UTF-8 a localized MSVC records none
    "chcp 65001 >nul",
    "call `"$vcvars`" >nul || exit /b 1"
)
if (-not $BuildOnly) {
    $lines += "`"$cmake`" -S `"$PSScriptRoot`" -B `"$buildDir`" -G Ninja -DCMAKE_MAKE_PROGRAM=`"$ninja`" -DCMAKE_BUILD_TYPE=$Config || exit /b 1"
}
if (-not $ConfigureOnly) {
    $tArg = if ($Targets.Count -gt 0) { " --target " + ($Targets -join " ") } else { "" }
    $lines += "`"$cmake`" --build `"$buildDir`"$tArg --parallel || exit /b 1"
}
if ($RunTests) {
    $lines += "`"$buildDir\aoni_tests.exe`" || exit /b 1"
}

$tmpBat = Join-Path $buildDir "_aoni_build.cmd"
Set-Content -Path $tmpBat -Value $lines -Encoding ASCII
& cmd.exe /C $tmpBat
$code = $LASTEXITCODE
Remove-Item -Force $tmpBat -ErrorAction SilentlyContinue
if ($code -ne 0) { exit $code }
