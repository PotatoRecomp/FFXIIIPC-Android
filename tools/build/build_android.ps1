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
    [switch]$ArmV80,
    [switch]$Beta,
    [int]$BetaNumber = 1,
    [string]$BetaLabel = "",
    [string]$BetaTrack = "",
    [string]$VersionName = "1.0",
    [int]$VersionCode = 1,
    [switch]$NativeOnly,
    [switch]$Clean
)

$ErrorActionPreference = "Stop"

# Validate Beta / Release channel identity (matching re4wii-android convention)
$TrackLower = $BetaTrack.Trim().ToLowerInvariant()
if ($TrackLower -ne "") {
    if (-not $Beta) { throw "-BetaTrack requires -Beta" }
    if ($TrackLower -notmatch '^[a-z][a-z0-9]*$') { throw "-BetaTrack must start with a letter and contain only letters/digits" }
}
$TrackCap = if ($TrackLower -ne "") { $TrackLower.Substring(0,1).ToUpperInvariant() + $TrackLower.Substring(1) } else { "" }
$CleanBetaLabel = $BetaLabel.Replace('"', '')

$AppIdBase = if ($Beta) {
    if ($TrackLower -ne "") { "com.shiinobu.ff13.beta.$TrackLower" } else { "com.shiinobu.ff13.beta" }
} else {
    "com.shiinobu.ff13"
}
$AppId = if ($PgoGenerate) { "$AppIdBase.pgorec" } else { $AppIdBase }
$AppLabelBase = if ($Beta) {
    if ($TrackCap -ne "") { "FF13 $TrackCap" } else { "FF13 Beta" }
} else {
    "Final Fantasy XIII"
}
$AppLabel = if ($PgoGenerate) { "$AppLabelBase PGO" } else { $AppLabelBase }
$EffVerCode = if ($Beta) { $BetaNumber } else { $VersionCode }
$EffVerName = if ($Beta) {
    if ($CleanBetaLabel -ne "") { $CleanBetaLabel } else { "Beta $BetaNumber" }
} else {
    $VersionName
}
# ARMv8.0 phones get their own APK: same app id and data, slower code (android/jni/CMakeLists.txt, FF13_MARCH).
$March = if ($ArmV80) { "armv8-a" } else { "armv8.2-a" }
$ArmSuffix = if ($ArmV80) { "-armv80" } else { "" }
if ($ArmV80) { $EffVerName = "$EffVerName ARMv8.0" }
$IsPgoBuild = ($PgoProfile -ne "" -and $ThinLto)
$PgoSuffix = if ($PgoGenerate) { "-pgorec" } else { "" }
$ApkFileName = if ($Beta) {
    if ($TrackLower -ne "") { "ff13-$TrackLower-beta$BetaNumber$PgoSuffix$ArmSuffix-android-arm64.apk" } else { "ff13-beta$BetaNumber$PgoSuffix$ArmSuffix-android-arm64.apk" }
} else {
    "ff13-recomp-$VersionName$PgoSuffix$ArmSuffix-android-arm64.apk"
}

$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path

# A Release APK is signed with the release key only (RULES.md, section 7). Without it the build stops here.
# The key is made once with new_release_key.ps1. The password comes from FF13_RELEASE_PASSWORD or from a prompt.
$IsRelease = -not $Beta -and -not $PgoGenerate -and -not $NativeOnly
$ReleaseCertSha256 = "25320ad2582aa4a40104082a20f2aa69b5807b2ffb0954529014241bd54ef419" # public, the same value as in RULES.md
if ($IsRelease) {
    $ReleaseKey = if ($env:FF13_RELEASE_KEYSTORE) { $env:FF13_RELEASE_KEYSTORE } else { Join-Path $env:USERPROFILE ".ff13-release\ff13-release.keystore" }
    if (-not (Test-Path $ReleaseKey)) { throw "No release key at $ReleaseKey. Create it with tools\build\new_release_key.ps1, or use -Beta." }
    $ReleaseKey = (Resolve-Path $ReleaseKey).Path
    if ($ReleaseKey.StartsWith($Root + "\", [System.StringComparison]::OrdinalIgnoreCase)) { throw "The release key must stay outside the repository." }
    if (-not $env:FF13_RELEASE_PASSWORD) {
        $ptr = [Runtime.InteropServices.Marshal]::SecureStringToBSTR((Read-Host "Password of the release key" -AsSecureString))
        try { $env:FF13_RELEASE_PASSWORD = [Runtime.InteropServices.Marshal]::PtrToStringBSTR($ptr) } finally { [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($ptr) }
    }
    $ReleasePassword = $env:FF13_RELEASE_PASSWORD
    keytool -list -keystore $ReleaseKey -alias ff13-release -storepass:env FF13_RELEASE_PASSWORD | Out-Null
    $KeyOpens = $LASTEXITCODE -eq 0
    Remove-Item Env:FF13_RELEASE_PASSWORD # not for the compilers
    if (-not $KeyOpens) { throw "The release key cannot be opened: wrong password, or no key named ff13-release in it." }
}
$SdkRoot = if ($env:ANDROID_HOME) { $env:ANDROID_HOME } else { Join-Path $env:LOCALAPPDATA "Android\Sdk" }
$NdkDir = Join-Path $SdkRoot "ndk\$NdkVersion"
if (-not (Test-Path $NdkDir)) {
    $avail = Get-ChildItem (Join-Path $SdkRoot "ndk") -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending
    if ($avail) { $NdkDir = $avail[0].FullName } else { throw "Android NDK not found under $SdkRoot\ndk" }
}
$Toolchain = Join-Path $NdkDir "build\cmake\android.toolchain.cmake"
if (-not (Test-Path $Toolchain)) { throw "Missing NDK CMake toolchain: $Toolchain" }

$NativeBuildDir = Join-Path $Root "build\android-native\arm64-v8a$ArmSuffix"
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
    "-DFF13_MARCH=$March" `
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

Write-Host "[build_android] Channel: AppId=$AppId Label='$AppLabel' Ver=$EffVerName (code $EffVerCode) Beta=$($Beta.IsPresent) PGO=$IsPgoBuild"
Write-Host "[build_android] Compiling resources via aapt2..."
& $Aapt2 compile --dir (Join-Path $Root "android\app\src\main\res") -o (Join-Path $ResFlat "res.zip")
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

# Stage manifest with channel-specific package id, label, and LogShareProvider authority
$SrcManifest = Join-Path $Root "android\app\src\main\AndroidManifest.xml"
$StagedManifest = Join-Path $StageRoot "AndroidManifest.xml"
$mText = [System.IO.File]::ReadAllText($SrcManifest, [System.Text.UTF8Encoding]::new($false))
$mText = $mText.Replace('package="com.shiinobu.ff13"', "package=`"$AppId`"")
$mText = $mText.Replace('android:versionCode="1"', "android:versionCode=`"$EffVerCode`"")
$mText = $mText.Replace('android:versionName="1.0.0"', "android:versionName=`"$EffVerName`"")
$mText = $mText.Replace('android:authorities="com.shiinobu.ff13.logs"', "android:authorities=`"$AppId.logs`"")
$mText = $mText.Replace('android:label="@string/app_name"', "android:label=`"$AppLabel`"")
[System.IO.File]::WriteAllText($StagedManifest, $mText, [System.Text.UTF8Encoding]::new($false))

# Generate com.shiinobu.ff13.BuildConfig
$BcDir = Join-Path $GenJava "com\shiinobu\ff13"
New-Item -ItemType Directory -Force -Path $BcDir | Out-Null
$BetaBool   = if ($Beta) { "true" } else { "false" }
$OnlineBool = if ($Beta) { "false" } else { "true" }
$PgoBool    = if ($IsPgoBuild) { "true" } else { "false" }
$PgoGenBool = if ($PgoGenerate) { "true" } else { "false" }
$BcSrc = @"
package com.shiinobu.ff13;

public final class BuildConfig {
    public static final String APPLICATION_ID = "$AppId";
    public static final String VERSION_NAME   = "$EffVerName";
    public static final int    VERSION_CODE   = $EffVerCode;
    public static final boolean BETA          = $BetaBool;
    public static final String BETA_TRACK     = "$TrackCap";
    public static final String BETA_LABEL     = "$CleanBetaLabel";
    public static final boolean ONLINE_UPDATES = $OnlineBool;
    public static final String CPU_BASELINE   = "$March";
    public static final boolean PGO_BUILD     = $PgoBool;
    public static final boolean PGO_RECORDER  = $PgoGenBool;
}
"@
[System.IO.File]::WriteAllText((Join-Path $BcDir "BuildConfig.java"), $BcSrc, [System.Text.UTF8Encoding]::new($false))

$BaseApk = Join-Path $StageRoot "base_unaligned.apk"
if (Test-Path $BaseApk) { Remove-Item -Force $BaseApk }
$AssetsDir = Join-Path $Root "android\app\src\main\assets"
$AaptArgs = @(
    "link", "-o", $BaseApk,
    "-I", $AndroidJar,
    "--manifest", $StagedManifest,
    "--java", $GenJava,
    "--min-sdk-version", "28",
    "--target-sdk-version", "29",
    "--version-code", "$EffVerCode",
    "--version-name", "$EffVerName"
)
if (Test-Path $AssetsDir) {
    $AaptArgs += @("-A", $AssetsDir)
}
# The licenses ask for their text in every binary distribution: assets/licenses/ in the APK.
$LicenseAssets = Join-Path $StageRoot "license-assets"
$LicenseDir = Join-Path $LicenseAssets "licenses"
if (Test-Path $LicenseAssets) { Remove-Item -Recurse -Force $LicenseAssets }
New-Item -ItemType Directory -Force -Path $LicenseDir | Out-Null
Copy-Item -Force (Join-Path $Root "LICENSE") (Join-Path $LicenseDir "GPL-3.0.txt")
Copy-Item -Force (Join-Path $Root "LICENSES\*") $LicenseDir
$AaptArgs += @("-A", $LicenseAssets)
$AaptArgs += (Join-Path $ResFlat "res.zip")
& $Aapt2 @AaptArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "[build_android] Compiling Java sources (FF13Activity, LauncherActivity, SDL2)..."
$JavaFiles = @()
$JavaFiles += (Get-ChildItem (Join-Path $Root "android\app\src\main\java") -Recurse -Filter "*.java").FullName
$JavaFiles += (Get-ChildItem (Join-Path $Root "refs\SDL2\android-project\app\src\main\java\org\libsdl\app") -Recurse -Filter "*.java").FullName
$JavaFiles += (Get-ChildItem $GenJava -Recurse -Filter "*.java").FullName

$ArgFile = Join-Path $StageRoot "javac_sources.txt"
$JavaFiles | ForEach-Object { "`"$($_.Replace('\', '/'))`"" } | Set-Content -Encoding ASCII $ArgFile
javac -encoding UTF-8 --release 11 -classpath $AndroidJar -d $Classes "@$ArgFile"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "[build_android] Converting bytecode to DEX via d8..."
$ClassesJar = Join-Path $StageRoot "classes.jar"
if (Test-Path $ClassesJar) { Remove-Item -Force $ClassesJar }
jar cf $ClassesJar -C $Classes .
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $D8 --min-api 28 --lib $AndroidJar --output $DexDir $ClassesJar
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

# Beta and PGO recorder builds keep the local debug key, so testers can update.
$Keystore = Join-Path $ApkOutDir "debug.keystore"
if (-not $IsRelease -and -not (Test-Path $Keystore)) {
    keytool -genkeypair -v -keystore $Keystore -storepass android -keypass android `
        -alias androiddebugkey -keyalg RSA -keysize 2048 -validity 10000 `
        -dname "CN=FF13Recomp Debug,O=FF13Recomp,C=US"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

$FinalApk = Join-Path $ApkOutDir $ApkFileName
if ($IsRelease) {
    if (Test-Path $FinalApk) { Remove-Item -Force $FinalApk }
    $env:FF13_RELEASE_PASSWORD = $ReleasePassword
    & $ApkSigner sign --ks $ReleaseKey --ks-pass env:FF13_RELEASE_PASSWORD --key-pass env:FF13_RELEASE_PASSWORD `
        --ks-key-alias ff13-release --out $FinalApk $AlignedApk
    $SignResult = $LASTEXITCODE
    Remove-Item Env:FF13_RELEASE_PASSWORD
    if ($SignResult -ne 0) { exit $SignResult }
} else {
    & $ApkSigner sign --ks $Keystore --ks-pass pass:android --key-pass pass:android `
        --ks-key-alias androiddebugkey --out $FinalApk $AlignedApk
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

& $ApkSigner verify --verbose $FinalApk
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
if ($IsRelease) {
    $Certs = & $ApkSigner verify --print-certs $FinalApk
    $Sha = ($Certs | Select-String "certificate SHA-256 digest: ([0-9a-f]{64})").Matches[0].Groups[1].Value
    Write-Host "[build_android] Release certificate SHA-256: $Sha"
    if ($Sha -ne $ReleaseCertSha256) {
        Remove-Item -Force $FinalApk
        throw "Signed with another key than the published one. The APK was deleted."
    }
}

$SzMB = [math]::Round((Get-Item $FinalApk).Length / 1MB, 2)
Write-Host "[build_android] APK build & signature verified: $FinalApk ($SzMB MB)"
