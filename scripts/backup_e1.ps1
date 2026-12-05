<#
.SYNOPSIS
    Stage 0 Rescue & Read-Only Partition Backup for Sogou AI Recorder E1.
.DESCRIPTION
    1. Rescues /userdata/databases/E1-DATA.db* and /mnt/sdcard/.
    2. Captures read-only device metadata (cmdline, version, model, SogouE1 sha256, partitions, mounts).
    3. Dumps all 9 partitions (uboot, trust, misc, boot_a, boot_b, system_a, system_b, oem, userdata)
       directly via `adb pull /dev/block/by-name/<part>` (0 bytes written to E1 eMMC) and verifies
       MD5 hashes against the live block device.
    4. Dumps the 1MB GPT/IDB header (/dev/mmcblk0 bs=1048576 count=1) via `adb exec-out` if supported,
       or via RAM-backed `/tmp/.e1_gpt_1m.img` (tmpfs, 0 eMMC writes), with MD5 verification.
#>
[CmdletBinding(SupportsShouldProcess = $true)]
param(
    [string]$OutDir = "",
    [string]$AdbPath = "",
    [string]$Serial = "",
    [switch]$SkipRescue,
    [switch]$SkipPartitions
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$ProjectRoot = Split-Path -Parent $PSScriptRoot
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

if (-not (Test-Path -LiteralPath $AdbPath)) {
    throw "Specified AdbPath does not exist: $AdbPath"
}

if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $Timestamp = Get-Date -Format "yyyyMMdd_HHmmss"
    $OutDir = Join-Path $ProjectRoot "backups\$Timestamp"
}
$OutDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutDir)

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

function Invoke-AdbExecOutToFile {
    param(
        [Parameter(Mandatory = $true)][string]$RemoteCmd,
        [Parameter(Mandatory = $true)][string]$DestinationFile
    )
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $AdbPath
    $argList = @()
    if (-not [string]::IsNullOrWhiteSpace($Serial)) {
        $argList += "-s"
        $argList += "`"$Serial`""
    }
    $argList += "exec-out"
    $escapedCmd = $RemoteCmd.Replace('"', '\"')
    $argList += "`"$escapedCmd`""
    $psi.Arguments = $argList -join " "
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true

    $proc = New-Object System.Diagnostics.Process
    $proc.StartInfo = $psi
    [void]$proc.Start()

    $errTask = $proc.StandardError.ReadToEndAsync()
    $fs = [System.IO.File]::Open($DestinationFile, [System.IO.FileMode]::Create, [System.IO.FileAccess]::Write, [System.IO.FileShare]::None)
    try {
        $proc.StandardOutput.BaseStream.CopyTo($fs)
    } finally {
        $fs.Dispose()
    }
    $proc.WaitForExit()
    $stderrText = $errTask.GetAwaiter().GetResult()
    if ($proc.ExitCode -ne 0) {
        throw "adb exec-out failed (exit $($proc.ExitCode)): $RemoteCmd`n$stderrText"
    }
}

function Test-AdbExecOutBinarySafe {
    $tmpProbe = [System.IO.Path]::GetTempFileName()
    try {
        Invoke-AdbExecOutToFile -RemoteCmd "printf 'BIN\000\nOK'" -DestinationFile $tmpProbe
        $bytes = [System.IO.File]::ReadAllBytes($tmpProbe)
        $expected = [byte[]]@(0x42, 0x49, 0x4E, 0x00, 0x0A, 0x4F, 0x4B)
        if ($bytes.Length -ne $expected.Length) {
            return $false
        }
        for ($i = 0; $i -lt $expected.Length; $i++) {
            if ($bytes[$i] -ne $expected[$i]) {
                return $false
            }
        }
        return $true
    } catch {
        return $false
    } finally {
        Remove-Item -LiteralPath $tmpProbe -ErrorAction SilentlyContinue
    }
}

Write-Host "[*] Using ADB: $AdbPath"
& $AdbPath version | ForEach-Object { Write-Host "    $_" }

$devicesRaw = & $AdbPath devices -l
Write-Host "[*] Connected ADB devices:"
$devicesRaw | ForEach-Object { Write-Host "    $_" }

$prevEap = $ErrorActionPreference
$ErrorActionPreference = "Continue"
try {
    $stateLines = @(& $AdbPath @AdbBaseArgs get-state 2>&1)
    $stateExit = $LASTEXITCODE
} finally {
    $ErrorActionPreference = $prevEap
}
if ($stateExit -ne 0 -or ($stateLines -join "") -notmatch "device") {
    throw "No authorized ADB device in 'device' state. On E1: Settings -> General -> About -> tap 'MAC Address' 7x -> Developer Mode -> enable ADB, and accept RSA prompt."
}

$uidOut = (Invoke-AdbCapture -Arguments @("shell", "id")) -join "`n"
Write-Host "[*] Device identity: $uidOut"
if ($uidOut -notmatch "uid=0\(root\)") {
    throw "Expected root ADB shell (uid=0(root)), got: $uidOut"
}

$RescueDir = Join-Path $OutDir "rescue"
$SdcardRescueDir = Join-Path $RescueDir "sdcard"
$BackupDir = Join-Path $OutDir "partitions"

if ($PSCmdlet.ShouldProcess($OutDir, "Create backup output directories")) {
    New-Item -ItemType Directory -Force -Path $OutDir, $RescueDir, $SdcardRescueDir, $BackupDir | Out-Null
}

# Capture read-only device metadata using clean single-line commands
$MetaFile = Join-Path $OutDir "device_info.txt"
Write-Host "[*] Capturing read-only device metadata -> $MetaFile"
if ($PSCmdlet.ShouldProcess($MetaFile, "Save device metadata")) {
    $metaCmd = "echo '=== DATE_UTC ==='; date -u; echo '=== ID ==='; id; echo '=== UNAME ==='; uname -a; echo '=== MODEL ==='; tr -d '\000' < /proc/device-tree/model 2>/dev/null; echo ''; echo '=== CMDLINE ==='; cat /proc/cmdline 2>/dev/null; echo '=== VERSION ==='; cat /proc/version 2>/dev/null; echo '=== SOGOU_E1_SHA256 ==='; sha256sum /usr/bin/SogouE1 2>/dev/null; echo '=== USERDATA_OVERRIDE ==='; ls -la /userdata/system 2>/dev/null; echo '=== OEM ==='; ls -la /oem 2>/dev/null; echo '=== BY_NAME ==='; ls -la /dev/block/by-name/ 2>/dev/null; echo '=== DF ==='; df -h 2>/dev/null; echo '=== MOUNTS ==='; cat /proc/mounts 2>/dev/null"
    $metaLines = Invoke-AdbCapture -Arguments @("shell", $metaCmd) | ForEach-Object { "$_".TrimEnd("`r") }
    [System.IO.File]::WriteAllLines($MetaFile, $metaLines, (New-Object System.Text.UTF8Encoding($false)))
}

# Stage 0: Rescue E1-DATA.db and /mnt/sdcard/
if (-not $SkipRescue) {
    Write-Host "[*] Stage 0: Rescuing /userdata/databases/E1-DATA.db*..."
    $dbFiles = Invoke-AdbCapture -Arguments @("shell", "ls -1 /userdata/databases/E1-DATA.db* 2>/dev/null") -AllowNonZero
    foreach ($remoteDb in $dbFiles) {
        $remoteDb = "$remoteDb".Trim()
        if ([string]::IsNullOrWhiteSpace($remoteDb) -or $remoteDb -match "No such file") { continue }
        $dbName = Split-Path -Leaf $remoteDb
        $localDb = Join-Path $RescueDir $dbName
        if ($PSCmdlet.ShouldProcess($localDb, "adb pull $remoteDb")) {
            Invoke-AdbCapture -Arguments @("pull", "-a", $remoteDb, $localDb) | Out-Null
            Write-Host "    Pulled $remoteDb -> $localDb"
        }
    }

    Write-Host "[*] Stage 0: Rescuing /mnt/sdcard/ (WAV + denoise MP3 + user data)..."
    if ($PSCmdlet.ShouldProcess($SdcardRescueDir, "adb pull /mnt/sdcard/.")) {
        Invoke-AdbCapture -Arguments @("pull", "-a", "/mnt/sdcard/.", $SdcardRescueDir) | Out-Null
        $pulledCount = (Get-ChildItem -LiteralPath $SdcardRescueDir -Recurse -File -ErrorAction SilentlyContinue | Measure-Object).Count
        Write-Host "    Rescued $pulledCount file(s) into $SdcardRescueDir"
    }
}

# Stage 1: Dump 9 partitions + 1MB GPT header with MD5 verification
if (-not $SkipPartitions) {
    $partitions = @("uboot", "trust", "misc", "boot_a", "boot_b", "system_a", "system_b", "oem", "userdata")
    $md5Lines = New-Object System.Collections.Generic.List[string]
    $warnings = New-Object System.Collections.Generic.List[string]

    foreach ($part in $partitions) {
        $remoteBlk = "/dev/block/by-name/$part"
        $localImg = Join-Path $BackupDir "$part.img"
        Write-Host "[*] Pulling read-only partition '$part' ($remoteBlk) -> $localImg"

        if (-not $PSCmdlet.ShouldProcess($localImg, "Read-only adb pull of $remoteBlk")) {
            continue
        }

        $remoteMd5Raw = (Invoke-AdbCapture -Arguments @("shell", "md5sum $remoteBlk")) -join "`n"
        if ($remoteMd5Raw -notmatch "([0-9a-fA-F]{32})") {
            throw "Failed to compute remote md5sum for ${remoteBlk}: $remoteMd5Raw"
        }
        $remoteMd5 = $matches[1].ToLowerInvariant()

        Invoke-AdbCapture -Arguments @("pull", $remoteBlk, $localImg) | Out-Null

        $localMd5 = (Get-FileHash -LiteralPath $localImg -Algorithm MD5).Hash.ToLowerInvariant()
        $sizeMB = [math]::Round((Get-Item -LiteralPath $localImg).Length / 1MB, 2)
        if ($localMd5 -ne $remoteMd5) {
            $msg = "MD5 mismatch for ${part}: device=$remoteMd5 local=$localMd5"
            if ($part -eq "userdata") {
                $warnings.Add("$msg (expected if userdata is mounted rw while live)")
                Write-Warning $msg
            } else {
                throw $msg
            }
        } else {
            Write-Host "    OK ($sizeMB MB, md5=$localMd5)"
        }
        $md5Lines.Add("$localMd5  $part.img")
    }

    # Dump 1MB GPT / IDB header (LBA 0..2047) using exec-out if supported, else RAM-backed /tmp tmpfs (0 eMMC writes)
    $gptImg = Join-Path $BackupDir "gpt.img"
    Write-Host "[*] Dumping 1MB GPT/IDB header (/dev/mmcblk0 bs=1048576 count=1) -> $gptImg"
    if ($PSCmdlet.ShouldProcess($gptImg, "Read-only dump of 1MB GPT header")) {
        $gptRemoteMd5Raw = (Invoke-AdbCapture -Arguments @("shell", "dd if=/dev/mmcblk0 bs=1048576 count=1 2>/dev/null | md5sum")) -join "`n"
        if ($gptRemoteMd5Raw -notmatch "([0-9a-fA-F]{32})") {
            throw "Failed to compute remote md5sum for GPT header: $gptRemoteMd5Raw"
        }
        $gptRemoteMd5 = $matches[1].ToLowerInvariant()

        $execOutOk = Test-AdbExecOutBinarySafe
        if ($execOutOk) {
            Invoke-AdbExecOutToFile -RemoteCmd "dd if=/dev/mmcblk0 bs=1048576 count=1 2>/dev/null" -DestinationFile $gptImg
        } else {
            # Use RAM-backed tmpfs (/tmp) so zero writes hit eMMC flash
            $tmpRemoteGpt = "/tmp/.e1_gpt_1m.img"
            $tmpFree = (Invoke-AdbCapture -Arguments @("shell", "df -m /tmp | tail -n 1")) -join " "
            Write-Host "    Using RAM tmpfs staging ($tmpRemoteGpt, 0 eMMC writes; df /tmp: $($tmpFree.Trim()))"
            Invoke-AdbCapture -Arguments @("shell", "dd if=/dev/mmcblk0 of=$tmpRemoteGpt bs=1048576 count=1") | Out-Null
            try {
                Invoke-AdbCapture -Arguments @("pull", $tmpRemoteGpt, $gptImg) | Out-Null
            } finally {
                Invoke-AdbCapture -Arguments @("shell", "rm -f $tmpRemoteGpt") -AllowNonZero | Out-Null
            }
        }

        $gptLocalMd5 = (Get-FileHash -LiteralPath $gptImg -Algorithm MD5).Hash.ToLowerInvariant()
        if ($gptLocalMd5 -ne $gptRemoteMd5) {
            throw "MD5 mismatch for gpt.img: device=$gptRemoteMd5 local=$gptLocalMd5"
        }
        Write-Host "    OK (1.00 MB, md5=$gptLocalMd5)"
        $md5Lines.Add("$gptLocalMd5  gpt.img")
    }

    $Md5File = Join-Path $BackupDir "md5.txt"
    if ($PSCmdlet.ShouldProcess($Md5File, "Write MD5 manifest")) {
        [System.IO.File]::WriteAllLines($Md5File, $md5Lines, (New-Object System.Text.UTF8Encoding($false)))
        Write-Host "[*] Wrote MD5 manifest: $Md5File"
    }

    if ($warnings.Count -gt 0) {
        Write-Warning "Backup completed with warnings:`n - $($warnings -join "`n - ")"
    }
}

Write-Host "[+] Sogou E1 Stage 0 backup complete: $OutDir"
Write-Host "    IMPORTANT: Store a second copy of '$OutDir' on an external drive; never share gpt.img (contains device IDB)."
