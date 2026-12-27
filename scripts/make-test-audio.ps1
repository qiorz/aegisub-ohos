# Aegisub on OHOS -- generate test WAV files for the audio checks.
#
# Why hand-written instead of a library: no ffmpeg/sox is installed, and a RIFF/WAVE
# file is a 44-byte header followed by samples.  Writing it here has a real
# advantage -- the test signals are known exactly, so an assertion can say "the
# sample at 100 ms must be 16384" rather than "the decode did not crash".
#
# The set covers the shapes the provider stack has to normalise, because that is
# where an audio port goes wrong:
#
#   tone-16-stereo.wav   16-bit stereo, the common case
#   tone-16-mono.wav     16-bit mono, must decode identically to the stereo mixdown
#   tone-8-mono.wav      8-bit unsigned, exercises the bit-depth converter
#   tone-24-mono.wav     24-bit, exercises a 3-byte sample width
#   tone-32f-mono.wav    32-bit float, exercises the float path
#   odd-16-mono.wav      16-bit mono, a length that is not a round number of ms
#   silence-16-mono.wav  all zeroes, so "flat line" can be told from "no audio"
#   truncated.wav        valid header, data chunk shorter than the header claims
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File scripts/make-test-audio.ps1
#   powershell -ExecutionPolicy Bypass -File scripts/make-test-audio.ps1 -Push

[CmdletBinding()]
param(
    [string]$OutDir = '',
    # Also copy the files to the device, where the checks read them.
    [switch]$Push,
    [string]$DeviceDir = '/data/local/tmp/aegisub-audio'
)

$ErrorActionPreference = 'Stop'

# Strict mode so that a generator reading a variable that is not in scope fails
# loudly instead of quietly producing zeroes.  Without it, a misspelt or
# out-of-scope name is $null, and "$null" arithmetic yields a constant signal
# rather than an error -- which is exactly how the constant-fixture bug survived.
Set-StrictMode -Version Latest

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $scriptDir
if (-not $OutDir) { $OutDir = Join-Path $root 'native\build\test-audio' }

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$SampleRate = 48000

# --- helpers ----------------------------------------------------------------
function Write-Ascii([System.IO.BinaryWriter]$w, [string]$s) {
    $w.Write([System.Text.Encoding]::ASCII.GetBytes($s))
}

function Write-Wav {
    param(
        [string]$Path,
        [int]$Channels,
        [int]$BitsPerSample,
        # 'pcm' or 'float'
        [string]$Format = 'pcm',
        # Returns the sample value for (channel, index, sampleRate) in [-1, 1].
        #
        # The sample rate is passed IN rather than read from a script-scope
        # variable: a scriptblock invoked from inside another function does not
        # reliably see $script:-scoped variables, and when it does not, the sine
        # argument becomes 0 and the "signal" is written out as a constant.  That
        # happened here, and because a constant-amplitude file is still a valid WAV
        # it went unnoticed until the decoder was blamed for it.
        [scriptblock]$Generator,
        [int]$Frames,
        # When set, the data chunk header claims this many bytes but fewer follow.
        [int]$ClaimedDataBytes = -1,
        # Skip the "is this file informative" guard, for fixtures that are meant to
        # be constant (silence, a square wave's half, a truncated body).
        [switch]$AllowConstant
    )

    $bytesPerSample = [int]($BitsPerSample / 8)
    $blockAlign = $Channels * $bytesPerSample
    $dataBytes = $Frames * $blockAlign
    $claimed = if ($ClaimedDataBytes -ge 0) { $ClaimedDataBytes } else { $dataBytes }

    $formatTag = if ($Format -eq 'float') { 3 } else { 1 }

    $ms = New-Object System.IO.MemoryStream
    $w = New-Object System.IO.BinaryWriter($ms)

    Write-Ascii $w 'RIFF'
    $w.Write([int](36 + $claimed))
    Write-Ascii $w 'WAVE'
    Write-Ascii $w 'fmt '
    $w.Write([int]16)
    $w.Write([int16]$formatTag)
    $w.Write([int16]$Channels)
    $w.Write([int]$SampleRate)
    $w.Write([int]($SampleRate * $blockAlign))
    $w.Write([int16]$blockAlign)
    $w.Write([int16]$BitsPerSample)
    Write-Ascii $w 'data'
    $w.Write([int]$claimed)

    for ($i = 0; $i -lt $Frames; $i++) {
        for ($c = 0; $c -lt $Channels; $c++) {
            $v = & $Generator $c $i $SampleRate
            # Clamp so a generator mistake produces a full-scale sample rather
            # than a wrapped one, which would silently corrupt the test.
            if ($v -gt 1.0) { $v = 1.0 }
            if ($v -lt -1.0) { $v = -1.0 }

            switch ($BitsPerSample) {
                8 {
                    # 8-bit WAV is UNSIGNED, offset by 128.  Getting this wrong is
                    # the classic 8-bit bug: the waveform appears half-wave rectified.
                    $w.Write([byte][math]::Round(($v + 1.0) * 127.5))
                }
                16 {
                    $w.Write([int16][math]::Round($v * 32767))
                }
                24 {
                    $n = [int][math]::Round($v * 8388607)
                    if ($n -lt 0) { $n += 16777216 }
                    $w.Write([byte]($n -band 0xFF))
                    $w.Write([byte](($n -shr 8) -band 0xFF))
                    $w.Write([byte](($n -shr 16) -band 0xFF))
                }
                32 {
                    if ($Format -eq 'float') {
                        $w.Write([single]$v)
                    }
                    else {
                        $w.Write([int][math]::Round($v * 2147483647))
                    }
                }
                default { throw "unsupported bit depth: $BitsPerSample" }
            }
        }
    }

    $w.Flush()
    $bytes = $ms.ToArray()
    $w.Dispose()
    $ms.Dispose()

    # Guard against a fixture that is a valid WAV containing no information.
    #
    # This exists because it already happened: a generator read the sample rate
    # from a $script:-scoped variable that a scriptblock invoked from inside this
    # function could not see, so the sine argument was 0 and the whole file came
    # out as one constant byte.  A constant file is still a *valid* WAV, so nothing
    # complained -- and the failure surfaced later as "the decoder returns
    # silence", which sent the investigation to the wrong place entirely.
    if (-not $AllowConstant) {
        $data = $bytes[44..($bytes.Length - 1)]
        # @() around the pipeline: with one distinct value, Select-Object -Unique
        # returns a bare scalar which has no .Count under strict mode.
        $distinct = @($data | Select-Object -Unique).Count
        if ($distinct -le 1) {
            $name = [System.IO.Path]::GetFileName($Path)
            throw "$name has no signal: every data byte is $($data[0]). Either the generator is wrong, or the fixture should be written with -AllowConstant."
        }
    }

    [System.IO.File]::WriteAllBytes($Path, $bytes)
}

# A 440 Hz sine at a chosen amplitude.  Using a sine rather than noise means every
# sample is predictable, so a test can assert an exact expected value.
#
# The returned scriptblock takes the sample rate as its third argument, which is
# how Write-Wav supplies it -- see the comment on $Generator for why relying on
# scope instead produced constant-valued fixtures.
function Sine([double]$amplitude, [int]$hz = 440) {
    # GetNewClosure() is what makes $amplitude and $hz survive until the generator
    # is actually invoked.  A bare scriptblock captures only the *scope*, and this
    # function's scope is gone by then, so the names resolved to $null inside
    # Write-Wav -- and $null in the sine arithmetic produced a constant-valued
    # file rather than an error.  Set-StrictMode now turns that into a hard failure
    # instead of silent zeroes.
    return {
        param($c, $i, $sampleRate)
        return $amplitude * [math]::Sin(2.0 * [math]::PI * $hz * $i / $sampleRate)
    }.GetNewClosure()
}

$written = @()

# --- 16-bit stereo: the common case ------------------------------------------
# Left channel is a quiet sine, right channel is silence, so a test can prove the
# downmix and the channel selection are both correct rather than just "some
# samples came out".
$path = Join-Path $OutDir 'tone-16-stereo.wav'
Write-Wav -Path $path -Channels 2 -BitsPerSample 16 -Frames $SampleRate -Generator {
    param($c, $i, $sampleRate)
    if ($c -eq 0) { return 0.5 * [math]::Sin(2.0 * [math]::PI * 440 * $i / $sampleRate) }
    return 0.0
}
$written += $path

# --- identical mono file, for comparing against the stereo downmix -----------
$path = Join-Path $OutDir 'tone-16-mono.wav'
Write-Wav -Path $path -Channels 1 -BitsPerSample 16 -Frames $SampleRate -Generator {
    param($c, $i, $sampleRate)
    return 0.5 * [math]::Sin(2.0 * [math]::PI * 440 * $i / $sampleRate)
}
$written += $path

# --- 8-bit unsigned ---------------------------------------------------------
$path = Join-Path $OutDir 'tone-8-mono.wav'
Write-Wav -Path $path -Channels 1 -BitsPerSample 8 -Frames $SampleRate -Generator (Sine 0.75)
$written += $path

# --- 24-bit -----------------------------------------------------------------
$path = Join-Path $OutDir 'tone-24-mono.wav'
Write-Wav -Path $path -Channels 1 -BitsPerSample 24 -Frames $SampleRate -Generator (Sine 0.75)
$written += $path

# --- 32-bit float -----------------------------------------------------------
$path = Join-Path $OutDir 'tone-32f-mono.wav'
Write-Wav -Path $path -Channels 1 -BitsPerSample 32 -Format float -Frames $SampleRate -Generator (Sine 0.75)
$written += $path

# --- a length that is not a whole number of milliseconds --------------------
# 12345 samples at 48 kHz is 257.1875 ms; a duration calculation that truncates
# wrongly is visible here and nowhere else.
$path = Join-Path $OutDir 'odd-16-mono.wav'
Write-Wav -Path $path -Channels 1 -BitsPerSample 16 -Frames 12345 -Generator (Sine 0.25)
$written += $path

# --- digital silence --------------------------------------------------------
# -AllowConstant: a constant file is the entire point here, and it is what lets a
# test tell "flat line" apart from "no audio loaded".
$path = Join-Path $OutDir 'silence-16-mono.wav'
Write-Wav -Path $path -Channels 1 -BitsPerSample 16 -Frames 4800 -AllowConstant -Generator { param($c, $i, $sampleRate) return 0.0 }
$written += $path

# --- a full-scale square wave, for the peak assertions ----------------------
# The first half is +1.0 and the second half is -1.0, so the peak of column 0 must
# be exactly full scale positive and a later column exactly full scale negative.
$path = Join-Path $OutDir 'square-16-mono.wav'
Write-Wav -Path $path -Channels 1 -BitsPerSample 16 -Frames 4800 -AllowConstant -Generator {
    param($c, $i, $sampleRate)
    if ($i -lt 2400) { return 1.0 }
    return -1.0
}
$written += $path

# --- truncated data chunk ---------------------------------------------------
# The header claims one second but only a tenth of it is present.  A reader that
# trusts the header will read past the end of the file.
$path = Join-Path $OutDir 'truncated.wav'
Write-Wav -Path $path -Channels 1 -BitsPerSample 16 -Frames 4800 -ClaimedDataBytes (48000 * 2) -Generator (Sine 0.5)
$written += $path

Write-Host "wrote $($written.Count) file(s) to $OutDir"
foreach ($f in $written) {
    $item = Get-Item $f
    Write-Host ("  {0,-24} {1,8:N0} bytes" -f $item.Name, $item.Length)
}

if ($Push) {
    $native = 'C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony\native'
    $hdc = Join-Path (Split-Path -Parent $native) 'toolchains\hdc.exe'
    if (-not (Test-Path $hdc)) { throw "hdc not found: $hdc" }

    & $hdc shell "mkdir -p $DeviceDir" | Out-Null
    foreach ($f in $written) {
        & $hdc file send $f "$DeviceDir/" | Out-Null
    }
    # The checks read the files as the shell user, so they must be readable.
    & $hdc shell "chmod 644 $DeviceDir/*.wav" | Out-Null
    Write-Host "pushed to $DeviceDir"
}
