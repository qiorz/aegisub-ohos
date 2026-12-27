# Aegisub on OHOS -- sign the HAP with the SDK's debug signing material.
#
# HarmonyOS requires a signed HAP to install it, and DevEco's automatic signing
# runs in the IDE.  The SDK does ship everything needed for a *local* debug
# signature, which is what this script drives:
#
#   <sdk>/toolchains/lib/OpenHarmony.p12               debug key store (password 123456)
#   <sdk>/toolchains/lib/UnsgnedDebugProfileTemplate.json  profile template
#   <sdk>/toolchains/lib/OpenHarmonyProfileDebug.pem   profile signing certificate chain
#   <sdk>/toolchains/lib/hap-sign-tool.jar             the signer itself
#
# It produces a debug provisioning profile bound to this device's UDID and then
# signs the HAP, so the result can be installed with `hdc install`.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File scripts/sign-hap.ps1
#   powershell -ExecutionPolicy Bypass -File scripts/sign-hap.ps1 -Install

[CmdletBinding()]
param(
    [string]$SdkPath = '',
    [string]$InHap = '',
    [string]$OutDir = '',
    [string]$BundleName = 'org.aegisub.ohos',
    [string]$KeystorePassword = '123456',
    [switch]$Install
)

$ErrorActionPreference = 'Stop'

trap {
    Write-Host ('SIGN-HAP FAILED at line {0}: {1}' -f $_.InvocationInfo.ScriptLineNumber, $_) -ForegroundColor Red
    exit 9
}

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $scriptDir

# --- locate the SDK and its signing material --------------------------------
function Find-Sdk([string]$explicit) {
    $candidates = @()
    if ($explicit) { $candidates += (Join-Path $explicit 'native') }
    $candidates += @(
        'C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony\native',
        "$env:LOCALAPPDATA\Huawei\Sdk\openharmony\native"
    )
    foreach ($c in $candidates) {
        if (Test-Path (Join-Path $c 'build\cmake\ohos.toolchain.cmake')) { return $c }
    }
    throw 'OHOS native SDK not found; pass -SdkPath'
}

$native = Find-Sdk $SdkPath
# Directory layout:  <sdk>/default/openharmony/{native,toolchains}
# The signing material lives in <sdk>/default/openharmony/toolchains/lib, i.e.
# as a *sibling* of native/ rather than underneath it.
$ohos = Split-Path -Parent $native          # .../default/openharmony
$lib = Join-Path $ohos 'toolchains\lib'

$java = $env:JAVA_HOME
if ($java) { $java = Join-Path $java 'bin\java.exe' }
if (-not $java -or -not (Test-Path $java)) {
    $java = 'C:\Program Files\Huawei\DevEco Studio\jbr\bin\java.exe'
}
if (-not (Test-Path $java)) { throw "java.exe not found (looked at JAVA_HOME and DevEco's JBR)" }

$signTool = Join-Path $lib 'hap-sign-tool.jar'
$keystore = Join-Path $lib 'OpenHarmony.p12'
$profileCert = Join-Path $lib 'OpenHarmonyProfileDebug.pem'
$profileTemplate = Join-Path $lib 'UnsgnedDebugProfileTemplate.json'

foreach ($f in @($signTool, $keystore, $profileCert, $profileTemplate)) {
    if (-not (Test-Path $f)) { throw "missing signing material: $f" }
}

$hdc = Join-Path $ohos 'toolchains\hdc.exe'

if (-not $InHap) { $InHap = Join-Path $root 'entry\build\default\outputs\default\entry-default-unsigned.hap' }
if (-not (Test-Path $InHap)) { throw "unsigned HAP not found: $InHap. Run hvigorw assembleHap first." }

if (-not $OutDir) { $OutDir = Join-Path $root 'entry\build\default\outputs\signed' }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

Write-Host "sdk        : $native"
Write-Host "java       : $java"
Write-Host "sign tool  : $signTool"
Write-Host "input hap  : $InHap"
Write-Host "output dir : $OutDir"

# --- 1. the device UDID the debug profile must be bound to -------------------
# An OpenHarmony debug profile lists the device IDs it may be installed on; if the
# emulator's UDID is absent, installation is rejected at install time.
function Get-DeviceUdid([string]$hdcPath) {
    if (-not (Test-Path $hdcPath)) { return '' }
    $raw = (& $hdcPath shell "bm get --udid" 2>&1 | Out-String)
    foreach ($line in ($raw -split "`r?`n")) {
        $t = $line.Trim()
        if ($t -match '^[0-9A-Fa-f]{40,}$') { return $t.ToUpperInvariant() }
    }
    return ''
}

$udid = Get-DeviceUdid $hdc
if ($udid) {
    Write-Host "device udid: $udid"
}
else {
    Write-Warning 'no device UDID found (is a device attached?); the profile deletes the device-id list'
}

# --- 2. build the debug profile from the template ----------------------------
$profile = Get-Content $profileTemplate -Raw | ConvertFrom-Json
$profile.'bundle-info'.'bundle-name' = $BundleName

# The shipped template's validity window has expired, which makes the signature
# verification fail with a confusing message; widen it around "now".
$now = [int][double]::Parse((Get-Date -UFormat %s))
$profile.validity.'not-before' = $now - 86400
$profile.validity.'not-after' = $now + (86400 * 3650)

if ($udid) {
    $profile.'debug-info'.'device-ids' = @($udid)
    $profile.'debug-info'.'device-id-type' = 'udid'
}
else {
    # Without a UDID the profile cannot be device-bound; keep the template's
    # placeholder list so that the field remains syntactically present.
    $profile.'debug-info'.'device-ids' = @()
}

$profileJson = Join-Path $OutDir 'profile-debug.json'
$profile | ConvertTo-Json -Depth 12 | Set-Content -Path $profileJson -Encoding UTF8
Write-Host "profile    : $profileJson"

# --- 3. sign the profile -----------------------------------------------------
$signedProfile = Join-Path $OutDir 'profile-debug.p7b'
Write-Host ''
Write-Host '--- signing the provisioning profile ---'
& $java -jar $signTool sign-profile `
    -mode localSign `
    -keyAlias 'openharmony application profile debug' `
    -keyPwd $KeystorePassword `
    -profileCertFile $profileCert `
    -inFile $profileJson `
    -signAlg SHA256withECDSA `
    -keystoreFile $keystore `
    -keystorePwd $KeystorePassword `
    -outFile $signedProfile
if ($LASTEXITCODE -ne 0) { throw "sign-profile failed with exit code $LASTEXITCODE" }
if (-not (Test-Path $signedProfile)) { throw 'sign-profile produced no output' }
Write-Host ("profile signed: {0} bytes" -f (Get-Item $signedProfile).Length)

# --- 4. sign the HAP ---------------------------------------------------------
# hap-sign-tool's sign-app requires the application certificate chain whose leaf
# the provisioning profile names, and it verifies that chain.
#
# The keystore's own "openharmony application release" entry is SELF-SIGNED, so
# using it here fails with "verify certificate chain failed! Signature does not
# match" (measured).  The certificate the profile actually references is the one
# embedded in the profile template's `development-certificate`, and that one IS
# issued by "OpenHarmony Application CA".  So the chain is assembled as:
#
#     <template development-certificate>  (leaf, signed by the CA)
#     openharmony application ca          (intermediate)
#     openharmony application root ca     (root)
#
# The private key that pairs with that leaf is the keystore's release key, which
# is what -keyAlias selects.
$chainPem = Join-Path $OutDir 'app-cert-chain.pem'
$keytool = Join-Path (Split-Path -Parent $java) 'keytool.exe'
if (-not (Test-Path $keytool)) { throw "keytool.exe not found next to $java" }

Write-Host ''
Write-Host '--- assembling the application certificate chain ---'

function Export-Alias([string]$alias, [string]$outFile) {
    if (Test-Path $outFile) { Remove-Item $outFile -Force }
    # keytool writes its diagnostics to stderr; with ErrorActionPreference=Stop
    # PowerShell would treat that as a terminating error, so the native call is
    # degraded locally and the exit code is what matters.
    $prev = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        & $keytool -exportcert -rfc `
            -alias $alias `
            -keystore $keystore `
            -storetype PKCS12 `
            -storepass $KeystorePassword `
            -file $outFile 2>&1 | Out-Null
        $code = $LASTEXITCODE
    }
    finally {
        $ErrorActionPreference = $prev
    }
    return ($code -eq 0) -and (Test-Path $outFile)
}

# 1. the leaf, taken from the profile template so that it matches by construction.
$leafPem = Join-Path $OutDir 'cert-leaf.pem'
$leafText = $profile.'bundle-info'.'development-certificate'
if (-not $leafText) { throw 'the profile template has no development-certificate' }
# The JSON stores it as a single string with literal \n escapes.
$leafText = $leafText -replace '\\n', "`n"
[System.IO.File]::WriteAllText($leafPem, $leafText)
Write-Host "leaf cert  : from the profile template"

# 2. the intermediate and root, from the keystore.
$ca = Join-Path $OutDir 'cert-ca.pem'
$rootCa = Join-Path $OutDir 'cert-root.pem'
if (-not (Export-Alias 'openharmony application ca' $ca)) { throw 'cannot export the application CA' }
if (-not (Export-Alias 'openharmony application root ca' $rootCa)) { throw 'cannot export the application root CA' }

# 3. concatenate leaf, intermediate, root -- the order hap-sign-tool expects.
$chain = (Get-Content $leafPem -Raw).TrimEnd() + "`n" +
         (Get-Content $ca -Raw).TrimEnd() + "`n" +
         (Get-Content $rootCa -Raw).TrimEnd() + "`n"
[System.IO.File]::WriteAllText($chainPem, $chain)
Write-Host "cert chain : $chainPem"

$signedHap = Join-Path $OutDir ([System.IO.Path]::GetFileNameWithoutExtension($InHap) + '-signed.hap')
Write-Host ''
Write-Host '--- signing the HAP ---'
& $java -jar $signTool sign-app `
    -mode localSign `
    -keyAlias 'openharmony application release' `
    -keyPwd $KeystorePassword `
    -appCertFile $chainPem `
    -profileFile $signedProfile `
    -inFile $InHap `
    -signAlg SHA256withECDSA `
    -keystoreFile $keystore `
    -keystorePwd $KeystorePassword `
    -outFile $signedHap
if ($LASTEXITCODE -ne 0) { throw "sign-app failed with exit code $LASTEXITCODE" }
if (-not (Test-Path $signedHap)) { throw 'sign-app produced no output' }

$size = (Get-Item $signedHap).Length
Write-Host ''
Write-Host ("SIGNED HAP: {0} ({1:N2} MB)" -f $signedHap, ($size / 1MB)) -ForegroundColor Green

# --- 5. optionally install ---------------------------------------------------
if ($Install) {
    Write-Host ''
    Write-Host '--- installing with hdc ---'
    if (-not (Test-Path $hdc)) { throw "hdc not found: $hdc" }
    & $hdc install -r $signedHap
    if ($LASTEXITCODE -ne 0) { throw "hdc install failed with exit code $LASTEXITCODE" }
    Write-Host ("installed {0}" -f $BundleName) -ForegroundColor Green
    Write-Host ''
    Write-Host 'launch it with:'
    Write-Host ("  `"{0}`" shell aa start -a EntryAbility -b {1}" -f $hdc, $BundleName)
}
else {
    Write-Host ''
    Write-Host 'install it with:'
    Write-Host ("  `"{0}`" install -r `"{1}`"" -f $hdc, $signedHap)
}
