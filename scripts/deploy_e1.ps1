<#
.SYNOPSIS
    Safe Dual-Mode Route A deployer and rollback tool for Sogou AI Recorder E1.
.DESCRIPTION
    Deploys the verified static aarch64 dual-mode binaries:
      - SogouE1-sensevoice.bin (SenseVoice.cpp mmap + FlashAttn + JA/KO mask)
      - SogouE1-stream.bin     (sherpa-ncnn OpenMP streaming bilingual zipformer)
    alongside the POSIX /bin/sh takeover wrapper (scripts/SogouE1), /mnt/sdcard/models/mode.conf,
    the SenseVoice GGUF model (default sense-voice-small-q4_k-ctc_q80.gguf), and the
    sherpa-ncnn bilingual zipformer model (chunk=64 + chunk=96).
    Never modifies /usr/bin/SogouE1, /oem, or system_a/system_b partitions.
    Supports -Rollback to disable /userdata/system/SogouE1 and restore the factory app.
#>
[CmdletBinding(SupportsShouldProcess = $true)]
param(
    [ValidateSet("sensevoice", "stream")]
    [string]$Mode = "sensevoice",
    [string]$SenseVoiceBinaryPath = "",
    [string]$StreamBinaryPath = "",
    [string]$SvModelDir = "",
    [string]$SvModelFile = "sense-voice-small-q4_k-ctc_q80.gguf",
    [string]$StreamModelDir = "",
    [string]$WrapperPath = "",
    [string]$AdbPath = "",
    [string]$Serial = "",
    [switch]$CleanBench,
    [switch]$NoRestart,
    [switch]$Rollback,
    [switch]$PurgeCustom
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$ProjectRoot = Split-Path -Parent $PSScriptRoot

function Resolve-NormalizedPath {
    param([Parameter(Mandatory = $true)][string]$PathValue)
    return $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($PathValue)
}

if ([string]::IsNullOrWhiteSpace($AdbPath)) {
    $LocalAdb = Join-Path $ProjectRoot "tools\platform-tools\adb.exe"
    if (Test-Path -LiteralPath $LocalAdb) {
        $AdbPath = $LocalAdb
    } else {
        $CmdAdb = Get-Command "adb" -ErrorAction SilentlyContinue
        if ($CmdAdb) {
            $AdbPath = $CmdAdb.Source
        } else {
            throw "adb.exe not found at '$LocalAdb' or in PATH."
        }
    }
}
$AdbPath = Resolve-NormalizedPath $AdbPath
if (-not (Test-Path -LiteralPath $AdbPath)) {
    throw "Specified AdbPath does not exist: $AdbPath"
}

$AdbBaseArgs = @()
if (-not [string]::IsNullOrWhiteSpace($Serial)) {
    $AdbBaseArgs += @("-s", $Serial)
}

function Invoke-AdbCapture {
    param(
        [Parameter(Mandatory = $true)][string[]]$Arguments,
        [switch]$AllowNonZero
    )
    $allArgs = $AdbBaseArgs + $Arguments
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $output = & $AdbPath @allArgs 2>&1
        $exitCode = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prevEap
    }
    if (-not $AllowNonZero -and $exitCode -ne 0) {
        $joined = $allArgs -join " "
        throw "adb command failed (exit $exitCode): adb $joined`n$($output -join "`n")"
    }
    return ,$output
}

function Test-IsAarch64Elf {
    param([Parameter(Mandatory = $true)][string]$FilePath)
    $fs = [System.IO.File]::OpenRead($FilePath)
    try {
        $hdr = New-Object byte[] 20
        $read = $fs.Read($hdr, 0, 20)
        if ($read -lt 20) { return $false }
        # ELF magic 0x7F 'E' 'L' 'F', EI_CLASS=2 (64-bit), EI_DATA=1 (LSB), e_machine=0x00B7 (EM_AARCH64=183)
        if ($hdr[0] -ne 0x7F -or $hdr[1] -ne 0x45 -or $hdr[2] -ne 0x4C -or $hdr[3] -ne 0x46) { return $false }
        if ($hdr[4] -ne 2 -or $hdr[5] -ne 1) { return $false }
        $eMachine = [BitConverter]::ToUInt16($hdr, 18)
        return ($eMachine -eq 183)
    } finally {
        $fs.Dispose()
    }
}

function Push-FileVerified {
    param(
        [Parameter(Mandatory = $true)][string]$LocalFile,
        [Parameter(Mandatory = $true)][string]$RemoteFile,
        [string]$ChmodMode = ""
    )
    $localMd5 = (Get-FileHash -LiteralPath $LocalFile -Algorithm MD5).Hash.ToLowerInvariant()
    $existingMd5Raw = (Invoke-AdbCapture -Arguments @("shell", "md5sum $RemoteFile 2>/dev/null") -AllowNonZero) -join "`n"
    if ($existingMd5Raw -match "([0-9a-fA-F]{32})" -and $matches[1].ToLowerInvariant() -eq $localMd5) {
        if (-not [string]::IsNullOrWhiteSpace($ChmodMode)) {
            Invoke-AdbCapture -Arguments @("shell", "chmod $ChmodMode $RemoteFile") | Out-Null
        }
        $sizeKB = [math]::Round((Get-Item -LiteralPath $LocalFile).Length / 1KB, 1)
        Write-Host "    Up-to-date $RemoteFile ($sizeKB KB, md5=$localMd5)"
        return
    }

    $remoteTmp = "${RemoteFile}.tmp"
    Invoke-AdbCapture -Arguments @("push", $LocalFile, $remoteTmp) | Out-Null
    if (-not [string]::IsNullOrWhiteSpace($ChmodMode)) {
        Invoke-AdbCapture -Arguments @("shell", "chmod $ChmodMode $remoteTmp") | Out-Null
    }
    Invoke-AdbCapture -Arguments @("shell", "mv $remoteTmp $RemoteFile") | Out-Null
    $remoteMd5Raw = (Invoke-AdbCapture -Arguments @("shell", "md5sum $RemoteFile")) -join "`n"
    if ($remoteMd5Raw -notmatch "([0-9a-fA-F]{32})") {
        throw "Failed to verify md5sum on device for $RemoteFile`: $remoteMd5Raw"
    }
    $remoteMd5 = $matches[1].ToLowerInvariant()
    if ($remoteMd5 -ne $localMd5) {
        throw "MD5 mismatch pushing $LocalFile -> $RemoteFile (local=$localMd5 remote=$remoteMd5)"
    }
    $sizeKB = [math]::Round((Get-Item -LiteralPath $LocalFile).Length / 1KB, 1)
    Write-Host "    Verified $RemoteFile ($sizeKB KB, md5=$localMd5)"
}

function Restart-E1AppAndVerify {
    param([Parameter(Mandatory = $true)][string]$ExpectedProcPattern)
    Write-Host "[*] Restarting E1 app via inittab respawn (SogouLunchProbe.sh)..."
    Invoke-AdbCapture -Arguments @("shell", "killall SogouE1-sensevoice.bin SogouE1-stream.bin SogouE1.bin SogouE1 2>/dev/null || true") -AllowNonZero | Out-Null
    Start-Sleep -Seconds 3

    $matchedLine = ""
    for ($attempt = 1; $attempt -le 8; $attempt++) {
        $psOut = Invoke-AdbCapture -Arguments @("shell", "ps | grep -E 'SogouE1' | grep -v grep") -AllowNonZero
        $lines = @($psOut | ForEach-Object { "$_".Trim() } | Where-Object { $_ -match $ExpectedProcPattern })
        if ($lines.Count -gt 0) {
            $matchedLine = $lines[0]
            break
        }
        Start-Sleep -Seconds 2
    }

    if ([string]::IsNullOrWhiteSpace($matchedLine)) {
        $allPs = (Invoke-AdbCapture -Arguments @("shell", "ps | grep -E 'Sogou' | grep -v grep") -AllowNonZero) -join "`n"
        throw "Expected process matching '$ExpectedProcPattern' did not start after restart. Current Sogou processes:`n$allPs"
    }

    Write-Host "    Running: $matchedLine"
    if ($matchedLine -match "^\s*(\d+)\s+") {
        $appPid = $matches[1]
        Start-Sleep -Seconds 2
        $diagCmd = 'echo ---proc_status---; grep -e Name -e State -e VmRSS -e VmHWM -e Threads /proc/' + $appPid + '/status 2>/dev/null; echo ---MemAvailable---; grep MemAvailable /proc/meminfo 2>/dev/null; echo ---cpufreq---; echo cur=$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq 2>/dev/null) max=$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq 2>/dev/null); echo ---thermal---; cat /sys/class/thermal/thermal_zone0/temp 2>/dev/null; echo ---mode_conf---; cat /mnt/sdcard/models/mode.conf 2>/dev/null; echo ---disable_flags---; ls -la /userdata/system/SogouE1.disable /mnt/sdcard/DISABLE_CUSTOM_ASR /tmp/sogou_e1_crashes 2>/dev/null || echo NONE'
        $diagOut = Invoke-AdbCapture -Arguments @("shell", $diagCmd) -AllowNonZero
        $diagOut | ForEach-Object { Write-Host "    $($_)" }
    }
}

# Validate local artifacts upfront (even under -WhatIf or before touching ADB)
if (-not $Rollback) {
    if ([string]::IsNullOrWhiteSpace($SenseVoiceBinaryPath)) {
        $svCandidates = @(
            (Join-Path $ProjectRoot "build-aarch64-sensevoice\SogouE1-sensevoice.bin"),
            (Join-Path $ProjectRoot "build-sensevoice\SogouE1-sensevoice.bin")
        )
        foreach ($c in $svCandidates) {
            if (Test-Path -LiteralPath $c) { $SenseVoiceBinaryPath = $c; break }
        }
    }
    if ([string]::IsNullOrWhiteSpace($SenseVoiceBinaryPath)) {
        throw "Could not auto-locate SogouE1-sensevoice.bin; pass -SenseVoiceBinaryPath <path>."
    }
    $SenseVoiceBinaryPath = Resolve-NormalizedPath $SenseVoiceBinaryPath
    if (-not (Test-Path -LiteralPath $SenseVoiceBinaryPath) -or -not (Test-IsAarch64Elf -FilePath $SenseVoiceBinaryPath)) {
        throw "Invalid or non-aarch64 ELF SenseVoiceBinaryPath: $SenseVoiceBinaryPath"
    }

    if ([string]::IsNullOrWhiteSpace($StreamBinaryPath)) {
        $stCandidates = @(
            (Join-Path $ProjectRoot "build-aarch64-ncnn\SogouE1-stream.bin"),
            (Join-Path $ProjectRoot "build-aarch64-ncnn\SogouE1.bin"),
            (Join-Path $ProjectRoot "build-aarch64\SogouE1-stream.bin")
        )
        foreach ($c in $stCandidates) {
            if (Test-Path -LiteralPath $c) { $StreamBinaryPath = $c; break }
        }
    }
    if ([string]::IsNullOrWhiteSpace($StreamBinaryPath)) {
        throw "Could not auto-locate SogouE1-stream.bin; pass -StreamBinaryPath <path>."
    }
    $StreamBinaryPath = Resolve-NormalizedPath $StreamBinaryPath
    if (-not (Test-Path -LiteralPath $StreamBinaryPath) -or -not (Test-IsAarch64Elf -FilePath $StreamBinaryPath)) {
        throw "Invalid or non-aarch64 ELF StreamBinaryPath: $StreamBinaryPath"
    }

    if ([string]::IsNullOrWhiteSpace($WrapperPath)) {
        $WrapperPath = Join-Path $ProjectRoot "scripts\SogouE1"
    }
    $WrapperPath = Resolve-NormalizedPath $WrapperPath
    if (-not (Test-Path -LiteralPath $WrapperPath)) {
        throw "WrapperPath not found: $WrapperPath"
    }

    if ([string]::IsNullOrWhiteSpace($SvModelDir)) {
        $SvModelDir = Join-Path $ProjectRoot "assets\models\sensevoice-gguf"
    }
    $SvModelDir = Resolve-NormalizedPath $SvModelDir
    $SvGgufPath = Join-Path $SvModelDir $SvModelFile
    if (-not (Test-Path -LiteralPath $SvGgufPath)) {
        throw "Missing SenseVoice GGUF model file: $SvGgufPath"
    }

    if ([string]::IsNullOrWhiteSpace($StreamModelDir)) {
        $StreamModelDir = Join-Path $ProjectRoot "assets\models\sherpa-ncnn-streaming-zipformer-small-bilingual-zh-en-2023-02-16"
    }
    $StreamModelDir = Resolve-NormalizedPath $StreamModelDir
    if (-not (Test-Path -LiteralPath $StreamModelDir)) {
        throw "StreamModelDir not found: $StreamModelDir"
    }

    $requiredStreamRelPaths = @(
        "tokens.txt",
        "decoder_jit_trace-pnnx.ncnn.param",
        "decoder_jit_trace-pnnx.ncnn.bin",
        "joiner_jit_trace-pnnx.ncnn.param",
        "joiner_jit_trace-pnnx.ncnn.bin",
        "96\encoder_jit_trace-pnnx.ncnn.param",
        "96\encoder_jit_trace-pnnx.ncnn.bin",
        "64\encoder_jit_trace-pnnx.ncnn.param",
        "64\encoder_jit_trace-pnnx.ncnn.bin"
    )
    foreach ($rel in $requiredStreamRelPaths) {
        $full = Join-Path $StreamModelDir $rel
        if (-not (Test-Path -LiteralPath $full)) {
            throw "Missing required sherpa-ncnn model file: $full"
        }
    }

    Write-Host "[*] Dual-Mode Route A Deploy Plan (mode=$Mode):"
    Write-Host "    SenseVoice Bin : $SenseVoiceBinaryPath"
    Write-Host "    Stream Bin     : $StreamBinaryPath"
    Write-Host "    Wrapper        : $WrapperPath"
    Write-Host "    SenseVoice GGUF: $SvGgufPath"
    Write-Host "    Stream Model   : $StreamModelDir"
}

Write-Host "[*] Using ADB: $AdbPath"
if ($WhatIfPreference) {
    if ($Rollback) {
        [void]$PSCmdlet.ShouldProcess("/userdata/system/SogouE1", "Disable Route A and restore factory SogouE1")
    } else {
        [void]$PSCmdlet.ShouldProcess("E1 (/userdata/system + /mnt/sdcard/models)", "Deploy dual-mode Route A (mode=$Mode, $SvModelFile + sherpa-ncnn)")
    }
    exit 0
}

$prevEap = $ErrorActionPreference
$ErrorActionPreference = "Continue"
try {
    $stateLines = @(& $AdbPath @AdbBaseArgs get-state 2>&1)
    $stateExit = $LASTEXITCODE
} finally {
    $ErrorActionPreference = $prevEap
}
if ($stateExit -ne 0 -or ($stateLines -join "") -notmatch "device") {
    throw "No authorized ADB device in 'device' state."
}

$uidOut = (Invoke-AdbCapture -Arguments @("shell", "id")) -join "`n"
if ($uidOut -notmatch "uid=0\(root\)") {
    throw "Expected root ADB shell (uid=0(root)), got: $uidOut"
}
Write-Host "[*] Connected E1 root shell: $uidOut"

if ($Rollback) {
    Write-Host "[*] Rollback mode: disabling custom Route A app and restoring factory /usr/bin/SogouE1..."
    if ($PSCmdlet.ShouldProcess("/userdata/system/SogouE1", "Disable Route A and restore factory SogouE1")) {
        Invoke-AdbCapture -Arguments @("shell", "mkdir -p /userdata/system; touch /userdata/system/SogouE1.disable; rm -f /tmp/sogou_e1_crashes") | Out-Null
        if ($PurgeCustom) {
            Invoke-AdbCapture -Arguments @("shell", "rm -f /userdata/system/SogouE1 /userdata/system/SogouE1.bin /userdata/system/SogouE1-sensevoice.bin /userdata/system/SogouE1-stream.bin /userdata/system/SogouE1.disable") | Out-Null
            Write-Host "    Removed /userdata/system/SogouE1* files."
        } else {
            Write-Host "    Created /userdata/system/SogouE1.disable flag."
        }
        if (-not $NoRestart) {
            Restart-E1AppAndVerify -ExpectedProcPattern "/usr/bin/SogouE1"
        }
    }
    Write-Host "[+] Rollback complete."
    exit 0
}

if ($PSCmdlet.ShouldProcess("E1 (/userdata/system + /mnt/sdcard/models)", "Deploy dual-mode Route A (mode=$Mode)")) {
    $preCheck = Invoke-AdbCapture -Arguments @("shell", "ls -la /usr/bin/SogouE1; df -h /userdata /mnt/sdcard")
    $preCheck | ForEach-Object { Write-Host "    $_" }

    if ($CleanBench) {
        Write-Host "[*] Cleaning temporary /mnt/sdcard/bench/ directory..."
        Invoke-AdbCapture -Arguments @("shell", "rm -rf /mnt/sdcard/bench") | Out-Null
    }

    $remoteSvModelRoot = "/mnt/sdcard/models/sensevoice-gguf"
    $remoteStreamModelRoot = "/mnt/sdcard/models/sherpa-ncnn-streaming-zipformer-small-bilingual-zh-en-2023-02-16"
    Write-Host "[*] Creating target directories on E1..."
    Invoke-AdbCapture -Arguments @("shell", "mkdir -p /userdata/system /userdata/system/lib /mnt/sdcard/notes $remoteSvModelRoot $remoteStreamModelRoot/96 $remoteStreamModelRoot/64") | Out-Null

    Write-Host "[*] Deploying SenseVoice GGUF model ($SvModelFile)..."
    Push-FileVerified -LocalFile $SvGgufPath -RemoteFile "$remoteSvModelRoot/$SvModelFile"

    Write-Host "[*] Deploying sherpa-ncnn bilingual zipformer model (chunk=64 + chunk=96)..."
    foreach ($rel in $requiredStreamRelPaths) {
        $localFile = Join-Path $StreamModelDir $rel
        $remoteFile = "$remoteStreamModelRoot/" + ($rel -replace "\\", "/")
        Push-FileVerified -LocalFile $localFile -RemoteFile $remoteFile
    }

    Write-Host "[*] Deploying dual-mode binaries and wrapper to /userdata/system/..."
    Push-FileVerified -LocalFile $SenseVoiceBinaryPath -RemoteFile "/userdata/system/SogouE1-sensevoice.bin" -ChmodMode "755"
    Push-FileVerified -LocalFile $StreamBinaryPath -RemoteFile "/userdata/system/SogouE1-stream.bin" -ChmodMode "755"

    # Guarantee pure LF line endings for BusyBox /bin/sh wrapper
    $tmpWrapper = [System.IO.Path]::GetTempFileName()
    $tmpModeConf = [System.IO.Path]::GetTempFileName()
    try {
        $wrapperText = [System.IO.File]::ReadAllText($WrapperPath, [System.Text.Encoding]::UTF8) -replace "`r`n", "`n"
        [System.IO.File]::WriteAllText($tmpWrapper, $wrapperText, (New-Object System.Text.UTF8Encoding($false)))
        Push-FileVerified -LocalFile $tmpWrapper -RemoteFile "/userdata/system/SogouE1" -ChmodMode "755"

        [System.IO.File]::WriteAllText($tmpModeConf, "$Mode`n", (New-Object System.Text.UTF8Encoding($false)))
        Push-FileVerified -LocalFile $tmpModeConf -RemoteFile "/mnt/sdcard/models/mode.conf"
    } finally {
        Remove-Item -LiteralPath $tmpWrapper, $tmpModeConf -ErrorAction SilentlyContinue
    }

    # Remove legacy single-mode binary and any prior disable flags/crash logs
    Invoke-AdbCapture -Arguments @("shell", "rm -f /userdata/system/SogouE1.bin /userdata/system/SogouE1.disable /mnt/sdcard/DISABLE_CUSTOM_ASR /tmp/sogou_e1_crashes") | Out-Null

    if (-not $NoRestart) {
        $expectedPattern = if ($Mode -eq "stream") { "/userdata/system/SogouE1-stream\.bin" } else { "/userdata/system/SogouE1-sensevoice\.bin" }
        Restart-E1AppAndVerify -ExpectedProcPattern $expectedPattern
    }
}

Write-Host "[+] Sogou E1 dual-mode Route A deployment complete (active mode=$Mode)."
