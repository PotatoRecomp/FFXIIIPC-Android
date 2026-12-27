# Creates the release key once (RULES.md, section 7). Run it yourself in a normal PowerShell window: it asks for a
# password that only you know. The key stays outside the repository.
param([string]$Path = "")

$ErrorActionPreference = "Stop"
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if ($Path -eq "") { $Path = Join-Path $env:USERPROFILE ".ff13-release\ff13-release.keystore" }
$Path = [System.IO.Path]::GetFullPath($Path)
if ($Path.StartsWith($Root + "\", [System.StringComparison]::OrdinalIgnoreCase)) { throw "The release key must stay outside the repository." }
if (Test-Path $Path) { throw "There is a key already: $Path. It must never be replaced, or players cannot update." }

function Read-Secret([string]$Prompt) {
    $ptr = [Runtime.InteropServices.Marshal]::SecureStringToBSTR((Read-Host $Prompt -AsSecureString))
    try { [Runtime.InteropServices.Marshal]::PtrToStringBSTR($ptr) } finally { [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($ptr) }
}

Write-Host "Release key for FF13 Recomp"
Write-Host "Choose a password of at least 12 characters and keep it in a password manager."
Write-Host "Without the key AND the password nobody can publish an update, not even you.`n"
$first = Read-Secret "Password"
if ($first.Length -lt 12) { throw "The password needs at least 12 characters. Nothing was created." }
if ((Read-Secret "Password again") -cne $first) { throw "The passwords differ. Nothing was created." }

New-Item -ItemType Directory -Force -Path (Split-Path $Path) | Out-Null
$env:FF13_RELEASE_PASSWORD = $first
try {
    keytool -genkeypair -keystore $Path -storetype PKCS12 -alias ff13-release -keyalg RSA -keysize 4096 -sigalg SHA256withRSA `
        -validity 18250 -dname "CN=FF13 Recomp" -storepass:env FF13_RELEASE_PASSWORD
    if ($LASTEXITCODE -ne 0) { throw "keytool failed." }
    $list = keytool -list -v -keystore $Path -alias ff13-release -storepass:env FF13_RELEASE_PASSWORD
} finally {
    Remove-Item Env:FF13_RELEASE_PASSWORD
}
$sha = (($list | Select-String "SHA256:\s*([0-9A-F:]+)").Matches[0].Groups[1].Value).Replace(":", "").ToLowerInvariant()

Write-Host "`nDone: $Path"
Write-Host "Certificate SHA-256 (public, may be shared): $sha"
Write-Host "`nNow copy this file to at least two other places, for example a USB stick and a private cloud folder."
