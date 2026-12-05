<#
.SYNOPSIS
    Read-only hardware & firmware probe for Sogou AI Recorder E1 over ADB.
.DESCRIPTION
    Collects read-only diagnostics from a connected Sogou E1 device without modifying
    any files or system state. Runs clean single-line `adb shell` commands to avoid
    Windows adb.exe quoting/character-splitting bugs with Buildroot BusyBox ash.
#>
[CmdletBinding()]
param(
    [string]$OutFile = "",
    [string]$AdbPath = "",
    [string]$Serial = ""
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

if ([string]::IsNullOrWhiteSpace($OutFile)) {
    $Timestamp = Get-Date -Format "yyyyMMdd_HHmmss"
    $OutFile = Join-Path $ProjectRoot "backups\probe_$Timestamp.txt"
}
$OutFile = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutFile)

$AdbBaseArgs = @()
if (-not [string]::IsNullOrWhiteSpace($Serial)) {
    $AdbBaseArgs += @("-s", $Serial)
}

Write-Host "[*] Using ADB: $AdbPath"
$devicesOut = & $AdbPath devices -l
$prevEap = $ErrorActionPreference
$ErrorActionPreference = "Continue"
try {
    $stateOut = @(& $AdbPath @AdbBaseArgs get-state 2>&1)
    $stateExit = $LASTEXITCODE
} finally {
    $ErrorActionPreference = $prevEap
}
if ($stateExit -ne 0 -or ($stateOut -join "") -notmatch "device") {
    throw "No authorized ADB device in 'device' state. Devices output:`n$($devicesOut -join "`n")"
}

$reportLines = New-Object System.Collections.Generic.List[string]
$reportLines.Add("Sogou E1 Read-Only Probe Report")
$reportLines.Add("Timestamp: $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss zzz')")
$reportLines.Add("ADB Devices:")
foreach ($d in $devicesOut) { $reportLines.Add("  $d") }

function Invoke-ProbeSection {
    param(
        [Parameter(Mandatory = $true)][string]$Title,
        [Parameter(Mandatory = $true)][string]$RemoteCmd
    )
    $reportLines.Add("")
    $reportLines.Add("=== $Title ===")
    Write-Host ""
    Write-Host "=== $Title ==="

    $allArgs = $AdbBaseArgs + @("shell", $RemoteCmd)
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $out = & $AdbPath @allArgs 2>&1
    } finally {
        $ErrorActionPreference = $prevEap
    }
    foreach ($line in $out) {
        $s = "$line".Replace("`0", "").TrimEnd("`r")
        $reportLines.Add($s)
        Write-Host $s
    }
}

Invoke-ProbeSection -Title "1. IDENTITY AND KERNEL" -RemoteCmd 'id; uname -a; echo ---model---; cat /proc/device-tree/model 2>/dev/null; echo; echo ---cmdline---; cat /proc/cmdline 2>/dev/null; echo ---version---; cat /proc/version 2>/dev/null; echo ---cpuinfo---; grep -e processor -e BogoMIPS -e Features -e CPU /proc/cpuinfo 2>/dev/null'

Invoke-ProbeSection -Title "2. BOOT AND TAKEOVER CHAIN" -RemoteCmd 'echo ---inittab---; cat /etc/inittab 2>/dev/null; echo ---init.d---; ls -la /etc/init.d/ 2>/dev/null; echo ---SogouLunchProbe.sh---; cat /usr/bin/SogouLunchProbe.sh 2>/dev/null; echo ---SogouLunch.sh---; cat /usr/bin/SogouLunch.sh 2>/dev/null; echo ---oem_SogouLunch.sh---; cat /oem/SogouLunch.sh 2>/dev/null; echo ---userdata_system---; ls -la /userdata/system/ 2>/dev/null; echo ---SogouE1---; ls -la /usr/bin/SogouE1 2>/dev/null; sha256sum /usr/bin/SogouE1 2>/dev/null'

Invoke-ProbeSection -Title "3. DISPLAY FB0 AND DRM" -RemoteCmd 'ls -la /dev/fb* 2>/dev/null; cat /proc/fb 2>/dev/null; for a in virtual_size bits_per_pixel stride modes; do echo fb0_${a}=$(cat /sys/class/graphics/fb0/$a 2>/dev/null); done; echo ---drm---; ls -la /sys/class/drm/ 2>/dev/null; for p in /sys/class/drm/card*-*; do [ -d $p ] && echo $p status=$(cat $p/status 2>/dev/null) modes=$(cat $p/modes 2>/dev/null); done; echo ---dmesg_drm---; dmesg 2>/dev/null | grep -i -e vop -e drm -e panel -e st77 -e fb | head -n 40'

Invoke-ProbeSection -Title "4. INPUT TOUCH AND I2C" -RemoteCmd 'cat /proc/bus/input/devices 2>/dev/null; echo ---dev_input---; ls -la /dev/input/ 2>/dev/null; echo ---i2c---; ls -la /sys/bus/i2c/devices/ 2>/dev/null'

Invoke-ProbeSection -Title "5. AUDIO ALSA" -RemoteCmd 'arecord -l 2>/dev/null; echo ---aplay---; aplay -l 2>/dev/null; echo ---cards---; cat /proc/asound/cards 2>/dev/null; echo ---pcm---; cat /proc/asound/pcm 2>/dev/null'

Invoke-ProbeSection -Title "6. THERMAL CPUFREQ MEMORY STORAGE USB" -RemoteCmd 'echo thermal_type=$(cat /sys/class/thermal/thermal_zone0/type 2>/dev/null); echo thermal_temp=$(cat /sys/class/thermal/thermal_zone0/temp 2>/dev/null); echo cur_freq=$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq 2>/dev/null); echo avail_freq=$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_available_frequencies 2>/dev/null); free -m 2>/dev/null; df -h 2>/dev/null; echo ---by-name---; ls -la /dev/block/by-name/ 2>/dev/null; echo ---usb_gadget---; ls -la /sys/kernel/config/usb_gadget/ 2>/dev/null; if [ -r /proc/config.gz ]; then zcat /proc/config.gz | grep -E \"CONFIG_USB_CONFIGFS_F_UAC|CONFIG_DRM_ROCKCHIP|CONFIG_FB\"; else echo no_proc_config_gz; fi'

$OutDirParent = Split-Path -Parent $OutFile
New-Item -ItemType Directory -Force -Path $OutDirParent | Out-Null
[System.IO.File]::WriteAllLines($OutFile, $reportLines, (New-Object System.Text.UTF8Encoding($false)))

Write-Host ""
Write-Host "[+] Probe report saved to: $OutFile"
