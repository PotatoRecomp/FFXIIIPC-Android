param(
    [string]$NdkVersion = "28.2.13676358",
    [string]$Platform = "android-28",
    [string]$CompileSdk = "android-34",
    [string]$BuildTools = "34.0.0",
    [string]$LiftedOpt = "-O2",
    [int]$LiftedJobs = 3,
    [switch]$PgoGenerate,
    [string]$PgoProfile = "",
    [switch]$ThinLto,
    [switch]$NativeOnly,
    [switch]$Clean
)

$ErrorActionPreference = "Stop"

$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$SdkRoot = if ($env:ANDROID_HOME) { $env:ANDROID_HOME } else { Join-Path $env:LOCALAPPDATA "Android\Sdk" }
$NdkDir = Join-Path $SdkRoot "ndk\$NdkVersion"
if (-not (Test-Path $NdkDir)) {
    $avail = Get-ChildItem (Join-Path $SdkRoot "ndk") -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending
    if ($avail) { $NdkDir = $avail[0].FullName } else { throw "Android NDK not found under $SdkRoot\ndk" }
}
$Toolchain = Join-Path $NdkDir "build\cmake\android.toolchain.cmake"
if (-not (Test-Path $Toolchain)) { throw "Missing NDK CMake toolchain: $Toolchain" }

$NativeBuildDir = Join-Path $Root "build\android-native\arm64-v8a"
$ApkOutDir      = Join-Path $Root "build\android"
if ($Clean -and (Test-Path $NativeBuildDir)) {
    Remove-Item -Recurse -Force $NativeBuildDir
}
New-Item -ItemType Directory -Force -Path $NativeBuildDir, $ApkOutDir | Out-Null

$PgoGenVal = if ($PgoGenerate) { "ON" } else { "OFF" }
$ThinLtoVal = if ($ThinLto) { "ON" } else { "OFF" }
$PgoProfPath = ""
if ($PgoProfile -ne "") {
    $PgoProfPath = (Resolve-Path $PgoProfile).Path.Replace('\', '/')
}

Write-Host "[build_android] NDK: $NdkDir"
Write-Host "[build_android] Configuring arm64-v8a ($Platform, FF13_LIFTED_OPT=$LiftedOpt, PGO_GEN=$PgoGenVal, ThinLTO=$ThinLtoVal, jobs=$LiftedJobs)..."

cmake -S (Join-Path $Root "android\jni") -B $NativeBuildDir -G Ninja `
    "-DCMAKE_TOOLCHAIN_FILE=$Toolchain" `
    "-DANDROID_ABI=arm64-v8a" `
    "-DANDROID_PLATFORM=$Platform" `
    "-DANDROID_STL=c++_shared" `
    "-DCMAKE_BUILD_TYPE=Release" `
    "-DFF13_LIFTED_OPT=$LiftedOpt" `
    "-DFF13_LIFTED_JOBS=$LiftedJobs" `
    "-DFF13_PGO_GENERATE=$PgoGenVal" `
    "-DFF13_PGO_PROFILE=$PgoProfPath" `
    "-DFF13_THINLTO=$ThinLtoVal"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "[build_android] Building libSDL2.so, libdxvk_d3d9.so, libmain.so..."
cmake --build $NativeBuildDir
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

# Stage all arm64-v8a shared libraries
$LibStage = Join-Path $ApkOutDir "staging\lib\arm64-v8a"
New-Item -ItemType Directory -Force -Path $LibStage | Out-Null
$SoMap = @(
    (Join-Path $NativeBuildDir "libmain.so"),
    (Join-Path $NativeBuildDir "libff13_gpu_lsfg.so"),
    (Join-Path $NativeBuildDir "deps\SDL2\libSDL2.so"),
    (Join-Path $NativeBuildDir "deps\dxvk\libdxvk_d3d9.so"),
    (Join-Path $NativeBuildDir "deps\libadrenotools\src\hook\libmain_hook.so"),
    (Join-Path $NativeBuildDir "deps\libadrenotools\src\hook\libfile_redirect_hook.so"),
    (Join-Path $NativeBuildDir "deps\libadrenotools\src\hook\libgsl_alloc_hook.so"),
    (Join-Path $NativeBuildDir "deps\libadrenotools\src\hook\libhook_impl.so"),
    (Join-Path $NdkDir "toolchains\llvm\prebuilt\windows-x86_64\sysroot\usr\lib\aarch64-linux-android\libc++_shared.so")
)
foreach ($so in $SoMap) {
    if (-not (Test-Path $so)) { throw "Missing built shared library: $so" }
    Copy-Item -Force $so $LibStage
}
Write-Host "[build_android] Native arm64-v8a libraries ready in $LibStage"
Get-ChildItem $LibStage | Select-Object Name, Length | Format-Table -AutoSize

if ($NativeOnly) { exit 0 }

# ---- Package signed debug APK directly using Android SDK Build-Tools (zero network needed) ----
$AndroidJar = Join-Path $SdkRoot "platforms\$CompileSdk\android.jar"
$BtDir      = Join-Path $SdkRoot "build-tools\$BuildTools"
if (-not (Test-Path $BtDir)) {
    $availBt = Get-ChildItem (Join-Path $SdkRoot "build-tools") -Directory | Sort-Object Name -Descending
    $BtDir = $availBt[0].FullName
}
$Aapt2     = Join-Path $BtDir "aapt2.exe"
$D8        = Join-Path $BtDir "d8.bat"
$ZipAlign  = Join-Path $BtDir "zipalign.exe"
$ApkSigner = Join-Path $BtDir "apksigner.bat"

$StageRoot = Join-Path $ApkOutDir "staging"
$ResFlat   = Join-Path $StageRoot "res_flat"
$GenJava   = Join-Path $StageRoot "gen_java"
$Classes   = Join-Path $StageRoot "classes"
$DexDir    = Join-Path $StageRoot "dex"
foreach ($d in @($ResFlat, $GenJava, $Classes, $DexDir)) {
    if (Test-Path $d) { Remove-Item -Recurse -Force $d }
    New-Item -ItemType Directory -Force -Path $d | Out-Null
}

Write-Host "[build_android] Compiling resources via aapt2..."
& $Aapt2 compile --dir (Join-Path $Root "android\app\src\main\res") -o (Join-Path $ResFlat "res.zip")
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$BaseApk = Join-Path $StageRoot "base_unaligned.apk"
if (Test-Path $BaseApk) { Remove-Item -Force $BaseApk }
& $Aapt2 link -o $BaseApk `
    -I $AndroidJar `
    --manifest (Join-Path $Root "android\app\src\main\AndroidManifest.xml") `
    --java $GenJava `
    --min-sdk-version 28 `
    --target-sdk-version 29 `
    --version-code 3 `
    --version-name "0.6-m6" `
    (Join-Path $ResFlat "res.zip")
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "[build_android] Compiling Java sources (FF13Activity, LauncherActivity, SDL2)..."
$JavaFiles = @()
$JavaFiles += (Get-ChildItem (Join-Path $Root "android\app\src\main\java") -Recurse -Filter "*.java").FullName
$JavaFiles += (Get-ChildItem (Join-Path $Root "refs\Skyrim_Android\android\app\src\main\java\org\libsdl\app") -Recurse -Filter "*.java").FullName
$JavaFiles += (Get-ChildItem $GenJava -Recurse -Filter "*.java").FullName

$ArgFile = Join-Path $StageRoot "javac_sources.txt"
$JavaFiles | ForEach-Object { "`"$($_.Replace('\', '/'))`"" } | Set-Content -Encoding ASCII $ArgFile
javac -encoding UTF-8 --release 11 -classpath $AndroidJar -d $Classes "@$ArgFile"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "[build_android] Converting bytecode to DEX via d8..."
$ClassFiles = (Get-ChildItem $Classes -Recurse -Filter "*.class").FullName
& $D8 --min-api 28 --lib $AndroidJar --output $DexDir $ClassFiles
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "[build_android] Merging classes.dex and arm64-v8a .so libraries into APK..."
$UnalignedApk = Join-Path $StageRoot "ff13-recomp-unaligned.apk"
Copy-Item -Force $BaseApk $UnalignedApk
python -c "
import zipfile, os
apk = r'$UnalignedApk'
dex = r'$(Join-Path $DexDir "classes.dex")'
lib_dir = r'$LibStage'
with zipfile.ZipFile(apk, 'a') as z:
    z.write(dex, 'classes.dex', compress_type=zipfile.ZIP_DEFLATED)
    for fn in sorted(os.listdir(lib_dir)):
        if fn.endswith('.so'):
            # Store native libs uncompressed (required for extractNativeLibs=false & fast loading)
            z.write(os.path.join(lib_dir, fn), 'lib/arm64-v8a/' + fn, compress_type=zipfile.ZIP_STORED)
"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$AlignedApk = Join-Path $StageRoot "ff13-recomp-aligned.apk"
if (Test-Path $AlignedApk) { Remove-Item -Force $AlignedApk }
& $ZipAlign -f -p 4 $UnalignedApk $AlignedApk
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

# Create local debug keystore if absent
$Keystore = Join-Path $ApkOutDir "debug.keystore"
if (-not (Test-Path $Keystore)) {
    keytool -genkeypair -v -keystore $Keystore -storepass android -keypass android `
        -alias androiddebugkey -keyalg RSA -keysize 2048 -validity 10000 `
        -dname "CN=FF13Recomp Debug,O=FF13Recomp,C=US"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

$FinalApk = Join-Path $ApkOutDir "ff13-recomp-debug.apk"
& $ApkSigner sign --ks $Keystore --ks-pass pass:android --key-pass pass:android `
    --ks-key-alias androiddebugkey --out $FinalApk $AlignedApk
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& $ApkSigner verify --verbose $FinalApk
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$SzMB = [math]::Round((Get-Item $FinalApk).Length / 1MB, 2)
Write-Host "[build_android] APK build & signature verified: $FinalApk ($SzMB MB)"
