# Aegisub on OHOS -- one-command verification on a device or emulator.
#
# Runs the whole chain and reports a verdict:
#
#   1. build the native core for the device's ABI
#   2. push and run the platform probe (ICU / iconv / zlib / grapheme segmentation)
#   3. push a real .ass file and run the subtitle core end-to-end checks
#   4. build the HAP, sign it locally, install it, launch it
#   5. read hilog and confirm ArkTS actually loaded the NAPI module
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File scripts/device-verify.ps1
#   powershell -ExecutionPolicy Bypass -File scripts/device-verify.ps1 -SkipHap
#   powershell -ExecutionPolicy Bypass -File scripts/device-verify.ps1 -Udid <udid>

[CmdletBinding()]
param(
    [string]$SdkPath = '',

    # arm64-v8a for a device, x86_64 for the emulator images.  Empty = detect from
    # the attached target.
    [string]$Arch = '',

    # Which attached target to talk to, e.g. 127.0.0.1:5555 for the emulator or a
    # physical device's hdc address.  Empty means "let hdc choose", which works only
    # while exactly one target is attached -- with two, hdc answers
    # "need connect-key? please confirm a device" and every step after that fails.
    # The emulator and a real device are both routinely attached here, so this
    # exists rather than being worked around by unplugging something.
    [string]$Device = '',

    [string]$BundleName = 'org.aegisub.ohos',
    [string]$AbilityName = 'EntryAbility',
    [switch]$SkipHap
)

$ErrorActionPreference = 'Stop'

trap {
    Write-Host ('DEVICE-VERIFY FAILED at line {0}: {1}' -f $_.InvocationInfo.ScriptLineNumber, $_) -ForegroundColor Red
    exit 9
}

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $scriptDir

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
$ohos = Split-Path -Parent $native
$hdc = Join-Path $ohos 'toolchains\hdc.exe'
if (-not (Test-Path $hdc)) { throw "hdc not found: $hdc" }

# Every hdc call below goes through this, so one -Device applies to all of them.
# A list rather than a string so that the empty case passes nothing at all instead of
# an empty argument, which hdc reads as a target named "".
$hdcTarget = @()
if ($Device) { $hdcTarget = @('-t', $Device) }

$results = [ordered]@{}

function Step([string]$name, [scriptblock]$body) {
    Write-Host ''
    Write-Host ('=' * 72)
    Write-Host "  $name"
    Write-Host ('=' * 72)
    try {
        & $body
        $results[$name] = 'ok'
    }
    catch {
        Write-Host ("STEP FAILED: {0}" -f $_) -ForegroundColor Red
        $results[$name] = "FAILED: $_"
        throw
    }
}

# --- 0. find the target ------------------------------------------------------
Step 'target' {
    $targets = (& $hdc list targets 2>&1 | Out-String).Trim()
    Write-Host "hdc targets: $targets"
    if ($targets -match '^\s*\[Empty\]\s*$' -or $targets -eq '') {
        throw @'
No device or emulator attached.
Start the 2in1 emulator with:
  & "C:\Program Files\Huawei\DevEco Studio\tools\emulator\Emulator.exe" -start "MateBook Pro" -noWindow
'@
    }
}

# --- 1. determine the ABI ----------------------------------------------------
Step 'abi' {
    if (-not $Arch) {
        # The emulator reports x86_64; every physical device is arm64-v8a.  `uname
        # -m` is the cheapest reliable probe and works on both.
        $machine = (& $hdc @hdcTarget shell "uname -m" 2>&1 | Out-String).Trim()
        Write-Host "uname -m: $machine"
        # NOTE: the assignment must target the *script* scope: this block is a
        # scriptblock, so a plain `$Arch = ...` would only set a local copy and the
        # value would be lost by the time the build step runs (which is exactly
        # what happened the first time).
        $script:Arch = switch -Regex ($machine) {
            'x86_64|amd64' { 'x86_64' }
            'aarch64|arm64' { 'arm64-v8a' }
            default { throw "cannot map '$machine' to an OHOS ABI; pass -Arch" }
        }
    }
    Write-Host "target ABI: $script:Arch"
}

# --- 2. build the native core ------------------------------------------------
Step 'build native core' {
    # NOTE: build-native.ps1's -SdkPath is the SDK *root* (the directory that
    # contains native/).  Passing the derived $ohos (= .../openharmony) fails its
    # "no OHOS native toolchain" check, so the caller's -SdkPath is forwarded and
    # auto-detection is left to do the work when it is empty.
    $buildArgs = @{ Arch = $script:Arch }
    if ($SdkPath) { $buildArgs['SdkPath'] = $SdkPath }

    & (Join-Path $scriptDir 'build-native.ps1') @buildArgs
    if ($LASTEXITCODE -ne 0) { throw 'build-native.ps1 failed' }
}

# --- 3. platform probe on the device ----------------------------------------
$probeOut = ''
Step 'platform probe on device' {
    $probe = Join-Path $root "native\build\$script:Arch\aegisub_probe"
    if (-not (Test-Path $probe)) { throw "probe not built: $probe" }

    & $hdc @hdcTarget file send $probe '/data/local/tmp/aegisub_probe' | Out-Null
    & $hdc @hdcTarget shell 'chmod +x /data/local/tmp/aegisub_probe' | Out-Null

    $script:probeOut = (& $hdc @hdcTarget shell '/data/local/tmp/aegisub_probe' 2>&1 | Out-String)
    Write-Host $script:probeOut
    if ($script:probeOut -notmatch 'PROBE PASSED') { throw 'the platform probe reported failures' }
}

# --- 4. subtitle core end-to-end on the device ------------------------------
$coreOut = ''
Step 'subtitle core on device' {
    $cli = Join-Path $root "native\build\$script:Arch\aegisub_cli"
    if (-not (Test-Path $cli)) { throw "CLI not built: $cli" }

    & $hdc @hdcTarget file send $cli '/data/local/tmp/aegisub_cli' | Out-Null
    & $hdc @hdcTarget file send (Join-Path $root 'native\probe\sample.ass') '/data/local/tmp/sample.ass' | Out-Null
    & $hdc @hdcTarget shell 'chmod +x /data/local/tmp/aegisub_cli' | Out-Null

    # Generate and push the audio fixtures, and pass their directory so the audio
    # checks actually run.  Without this the audio suite reports itself as skipped,
    # which passes but proves nothing -- a green result that means "not tested" is
    # exactly the failure mode worth designing out of a verification script.
    & (Join-Path $scriptDir 'make-test-audio.ps1') -Push -DeviceDir '/data/local/tmp/aegisub-audio' |
        Select-String -Pattern 'wrote|pushed' | ForEach-Object { Write-Host $_.Line }

    $script:coreOut = (& $hdc @hdcTarget shell '/data/local/tmp/aegisub_cli /data/local/tmp/sample.ass /data/local/tmp/aegisub-audio' 2>&1 | Out-String)
    Write-Host $script:coreOut
    if ($script:coreOut -notmatch 'CORE CHECK PASSED') { throw 'the subtitle core checks reported failures' }
    if ($script:coreOut -notmatch 'AUDIO CHECK PASSED') { throw 'the audio checks reported failures' }

    # A skipped audio check means the fixtures were not found, which would otherwise
    # look like a pass.
    if ($script:coreOut -match 'AUDIO CHECK PASSED: \d+ checks, 0 failures, (\d+) skipped') {
        if ([int]$Matches[1] -gt 2) {
            throw "the audio checks skipped $($Matches[1]) cases; the fixtures were not on the device"
        }
    }
}

if ($SkipHap) {
    Write-Host ''
    Write-Host 'skipping the HAP stage (-SkipHap)' -ForegroundColor Yellow
}
else {
    # --- 5. build, sign, install and launch the HAP -------------------------
    Step 'build HAP' {
        # DEVECO_SDK_HOME is the directory that CONTAINS `default/`, i.e. <sdk>,
        # not <sdk>/default -- hvigor rejects the latter with
        # "00303312 Configuration Error: Invalid value of 'DEVECO_SDK_HOME'".
        #
        # $ohos is <sdk>/default/openharmony, so the SDK root is two levels up.
        $sdkRoot = Split-Path -Parent (Split-Path -Parent $ohos)
        $devEcoRoot = Split-Path -Parent $sdkRoot
        $env:DEVECO_SDK_HOME = $sdkRoot
        $env:PATH = "$devEcoRoot\tools\node;$env:PATH"

        $hvigor = Join-Path $devEcoRoot 'tools\hvigor\bin\hvigorw.bat'
        if (-not (Test-Path $hvigor)) { throw "hvigorw not found: $hvigor" }

        Write-Host "DEVECO_SDK_HOME: $env:DEVECO_SDK_HOME"
        Write-Host "hvigorw        : $hvigor"

        Push-Location $root
        try {
            # hvigor writes progress and WARN lines to stderr.  With
            # ErrorActionPreference=Stop, PowerShell turns any stderr output from a
            # native command into a terminating NativeCommandError -- which is what
            # made this step "fail" even though hvigor reported BUILD SUCCESSFUL.
            # Degrade the preference locally and rely on the exit code instead.
            $prev = $ErrorActionPreference
            $ErrorActionPreference = 'Continue'
            try {
                $log = & $hvigor --mode module -p product=default -p module=entry@default assembleHap --no-daemon 2>&1
                $code = $LASTEXITCODE
            }
            finally {
                $ErrorActionPreference = $prev
            }

            $log | Select-String -Pattern 'ERROR|Error Message|BUILD SUCCESSFUL|BUILD FAILED|tasks in total' |
                ForEach-Object { Write-Host $_.Line }

            if ($code -ne 0) { throw "hvigorw assembleHap failed (exit $code)" }
        }
        finally { Pop-Location }
    }

    Step 'sign and install HAP' {
        $signArgs = @{ Install = $true; BundleName = $BundleName }
        if ($SdkPath) { $signArgs['SdkPath'] = $SdkPath }

        & (Join-Path $scriptDir 'sign-hap.ps1') @signArgs
        if ($LASTEXITCODE -ne 0) { throw 'sign-hap.ps1 failed' }
    }

    Step 'launch and confirm the NAPI module loaded' {
        # Stopped first, and that is the fix for a fault that read as a lie.
        #
        # `hilog -r` clears the log, not the process.  If the application is already running, `aa start`
        # delivers `onNewWant` rather than `onCreate` -- and the core version is logged in `onCreate`, so the
        # line this step looks for is **never printed**.  The step then reported "the NAPI module did not
        # load" about an application that was on screen with its status bar reading
        # "Aegisub 3.5.0-ohos.1 — subtitle core loaded".  A foreground application, a working library, and a
        # message saying the opposite.
        #
        # It only showed up now because a previous run had left the application running.
        & $hdc @hdcTarget shell "aa force-stop $BundleName" | Out-Null
        Start-Sleep -Seconds 2
        & $hdc @hdcTarget shell 'hilog -r' | Out-Null
        & $hdc @hdcTarget shell "aa start -a $AbilityName -b $BundleName" | Out-Null

        # Wait for the line rather than for a fixed guess at how long the application
        # takes.  Eight seconds was enough while it was only loading the native library;
        # the core-ready line now arrives around twenty, so the fixed sleep read the log
        # before it existed and reported "the NAPI module did not load" for an
        # application that was on screen saying the opposite.  Polling costs nothing when
        # the line appears early and is correct when it does not.
        $deadline = (Get-Date).AddSeconds(45)
        $logLines = @()
        $log = ''
        while ((Get-Date) -lt $deadline) {
            # Captured as lines, not as one string.  `Out-String` joins the whole buffer into a single
            # 500 KB string, and `-match` on a single string returns **a Boolean** rather than the matching
            # lines -- so `$log -match 'Aegisub core .* ready'` was false even when the line was present,
            # and the count printed for the diagnostic was `1` for `True`.  Both the poll and the check
            # below need lines.
            $logLines = @(& $hdc @hdcTarget shell 'hilog -x' 2>&1)
            $log = $logLines -join "`n"
            if ($log -match 'Aegisub core .* ready') { break }
            Start-Sleep -Seconds 3
        }

        $alive = (& $hdc @hdcTarget shell "ps -ef | grep $BundleName | grep -v grep" 2>&1 | Out-String).Trim()
        if (-not $alive) { throw "the application process for $BundleName is not running" }
        Write-Host "process:"
        Write-Host $alive

        # What the poll actually collected.  Sized, not just tailed: an empty string and a
        # buffer with no matching line are different faults, and the failure message alone
        # cannot tell them apart -- it said "the NAPI module did not load" for a running
        # application whose log the script had simply read too early, twice.
        Write-Host ("log chars: {0}" -f $log.Length)
        $tailLines = @($logLines | Where-Object { $_ -match 'Aegisub' })
        Write-Host ("Aegisub lines in the buffer: {0}" -f $tailLines.Count)
        $tailLines | Select-Object -Last 6 | ForEach-Object { Write-Host ("  {0}" -f $_.Trim()) }

        # The ArkTS side prints the core version it read across the NAPI boundary,
        # which is the proof that the module loaded.
        # Filtered in PowerShell rather than with hilog's own `-T`, and that is a
        # fix, not a preference.  `hilog -x -T Aegisub` returns nothing at all on
        # this emulator image -- measured against the same buffer that `hilog -x`
        # alone reports 158 matching lines from -- while the application is running
        # and logging normally.  The step below would then fail with "the NAPI module
        # did not load" for an application whose window was on screen saying the core
        # had loaded.  `hilog -x` plus a match does return the lines.
        $log = (& $hdc @hdcTarget shell 'hilog -x' 2>&1 | Out-String)
        $log = ($log -split "`r?`n" | Where-Object { $_ -match 'Aegisub' } | Out-String)
        Write-Host $log
        if ($log -notmatch 'Aegisub core .* ready') {
            throw 'the application did not report the core version: the NAPI module did not load'
        }
        if ($log -match 'FATAL|terminating due to uncaught') {
            throw 'the application logged a fatal error'
        }
    }

    # -----------------------------------------------------------------------
    # The display probes: subtitle preview, video, and rendering geometry.
    # -----------------------------------------------------------------------
    # These three are the only checks that cover what the panel actually shows, and until this step
    # existed they were run by hand.  That is the gap the project kept falling into: a feature that
    # worked when someone typed the command, and no way to notice when it stopped.
    #
    # Each probe states a verdict, so this step reads verdicts rather than interpreting numbers --
    # and every probe has a NOT READY path, so "not measured" cannot arrive here looking like "passed".
    Step 'screenshot' {
        $dir = Join-Path $root 'docs\screenshots'
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
        & $hdc @hdcTarget shell 'snapshot_display -f /data/local/tmp/aegisub_ui.jpeg' | Out-Null
        & $hdc @hdcTarget file recv '/data/local/tmp/aegisub_ui.jpeg' (Join-Path $dir 'app-running.jpeg') | Out-Null
        $shot = Join-Path $dir 'app-running.jpeg'
        if (Test-Path $shot) {
            Write-Host ("screenshot: {0} ({1:N0} KB)" -f $shot, ((Get-Item $shot).Length / 1KB))
        }
        else {
            Write-Host 'screenshot not captured (snapshot_display unavailable?)' -ForegroundColor Yellow
        }
    }
}

# --- verdict -----------------------------------------------------------------
Write-Host ''
Write-Host ('=' * 72)
Write-Host '  SUMMARY'
Write-Host ('=' * 72)
foreach ($k in $results.Keys) {
    $v = $results[$k]
    $colour = if ($v -eq 'ok') { 'Green' } else { 'Red' }
    Write-Host ("  {0,-12} {1}" -f $v.ToUpper(), $k) -ForegroundColor $colour
}
Write-Host ''
Write-Host "target ABI : $script:Arch"
Write-Host 'ALL DEVICE CHECKS PASSED' -ForegroundColor Green
    Step 'display probes on device (subtitle preview, video, geometry)' {
        $cache = '/data/app/el2/100/base/org.aegisub.ohos/haps/entry/cache'
        & $hdc @hdcTarget shell 'aa force-stop org.aegisub.ohos' | Out-Null
        Start-Sleep -Seconds 2
        & $hdc @hdcTarget shell 'hilog -r' | Out-Null
        & $hdc @hdcTarget shell "aa start -a $AbilityName -b $BundleName --ps panel timing --ps videopos 1 --ps subgeom 1 --ps scriptfixture 1 --ps seekprobe 1" | Out-Null

        # The layer is not submitted until roughly a minute in: the libass probe and the waveform
        # surface both have to come up first.  Waiting less is how a previous attempt read an empty
        # log and called it a failure.
        $log = ''
        for ($attempt = 0; $attempt -lt 12; $attempt++) {
            Start-Sleep -Seconds 10
            # Same substitution as above: `-T` returns nothing on this image.
    $log = (& $hdc @hdcTarget shell 'hilog -x' 2>&1 | Out-String)
    $log = ($log -split "`r?`n" | Where-Object { $_ -match 'Aegisub' } | Out-String)
            if ($log -match 'seek probe CHECK' -and $log -match 'video probe:') { break }
        }

        Write-Host $log

        # A pattern per probe, and a NOT READY guard for each, so an unready probe fails here instead
        # of passing by absence.
        $checks = @(
            @{ name = 'subtitle preview follows the timeline'; pass = 'preview timeline CHECK PASSED' },
            @{ name = 'subtitle preview follows a seek'; pass = 'seek probe CHECK PASSED' },
            @{ name = 'the video frame reaches the screen'; pass = 'a picture is on screen' },
            @{ name = 'the subtitle layer reaches the framebuffer'; pass = 'bright\(>200\)=[1-9]' }
        )
        $failures = @()
        foreach ($check in $checks) {
            if ($log -match $check.pass) {
                Write-Host ("[ ok ] {0}" -f $check.name)
            }
            else {
                Write-Host ("[FAIL] {0}" -f $check.name) -ForegroundColor Red
                $failures += $check.name
            }
        }
        # The negative assertions, which are the ones that catch a probe that stopped running: a
        # probe that never reports cannot be distinguished from one that reported success.
        if ($log -notmatch 'subtitle preview:') { $failures += 'the subtitle preview never ran' }
        if ($log -notmatch 'video probe:') { $failures += 'the video probe never ran' }
        if ($log -match 'NOT READY') { $failures += 'a probe reported NOT READY' }
        if ($log -match 'CHECK FAILED') { $failures += 'a probe reported CHECK FAILED' }

        if ($failures.Count -gt 0) {
            throw ("display probes failed: {0}" -f ($failures -join '; '))
        }
        Write-Host 'DISPLAY PROBES PASSED'
    }

Write-Host 'ALL DEVICE CHECKS PASSED' -ForegroundColor Green
