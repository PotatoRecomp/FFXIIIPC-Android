param(
    [string]$OptLevel = "-O1",
    [string]$Target = "ff13_host",
    [int]$LiftedJobs = 3,
    [switch]$PgoGenerate,
    [string]$PgoProfile = "",
    [switch]$ThinLto,
    [switch]$Clean,
    [int]$Jobs = 0
)

$ErrorActionPreference = "Stop"

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$BuildDir = Join-Path $RepoRoot "build\win"

if ($Clean -and (Test-Path $BuildDir)) {
    Write-Host "[build_win] Cleaning $BuildDir..."
    Remove-Item -Recurse -Force $BuildDir
}

# Locate VS 2022 Build Tools / Community vcvars64.bat.
$VcVarsCandidates = @(
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat",
    "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat",
    "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat",
    "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
)
$VcVars = $VcVarsCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $VcVars) {
    throw "vcvars64.bat not found. Install Visual Studio 2022 Build Tools with Clang/LLVM."
}

$JobsArg = ""
if ($Jobs -gt 0) {
    $JobsArg = "-j $Jobs"
}

$PgoGenVal = if ($PgoGenerate) { "ON" } else { "OFF" }
$ThinLtoVal = if ($ThinLto) { "ON" } else { "OFF" }
$PgoProfArg = if ($PgoProfile -ne "") { "-DFF13_PGO_PROFILE=`"$PgoProfile`"" } else { "-DFF13_PGO_PROFILE=" }

$Cmd = @"
call "$VcVars" >nul && cmake -S "$RepoRoot" -B "$BuildDir" -G Ninja -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_LINKER=lld-link -DCMAKE_BUILD_TYPE=Release -DFF13_LIFTED_OPT=$OptLevel -DFF13_LIFTED_JOBS=$LiftedJobs -DFF13_PGO_GENERATE=$PgoGenVal $PgoProfArg -DFF13_THINLTO=$ThinLtoVal && cmake --build "$BuildDir" --target $Target $JobsArg
"@

Write-Host "[build_win] Configuring and building $Target (Opt=$OptLevel, PGO_GEN=$PgoGenVal, ThinLTO=$ThinLtoVal, lifted_pool=$LiftedJobs)..."
cmd /c $Cmd
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

if ($Target -eq "ff13_host") {
    $OutExe = Join-Path $BuildDir "ff13_host.exe"
    if (-not (Test-Path $OutExe)) {
        throw "Expected output binary missing: $OutExe"
    }
    Write-Host "[build_win] Build succeeded: $OutExe"
}
