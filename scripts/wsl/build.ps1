<#
.SYNOPSIS
Builds a StackChan firmware in WSL (scripts/wsl/build.sh) and flashes it from
Windows, where the board's COM port is.

.EXAMPLE
scripts\wsl\build.ps1                         # build the plain firmware and flash it to COM3
scripts\wsl\build.ps1 -Monitor                # then show the device's log (tools/stackchan.py)
scripts\wsl\build.ps1 -NoFlash                # build only
scripts\wsl\build.ps1 -Project examples/my-stackchan -Port COM5
scripts\wsl\build.ps1 -Menuconfig             # e.g. to set CONFIG_GADGET_SDK_TOKEN
scripts\wsl\build.ps1 -IdfArgs "-DSTACKCHAN_SDK_REF=e8d2c98b7a40d8298f7d69f2fe50160da38b2002" -Action reconfigure

.NOTES
Flashing uses esptool from Windows Python (python -m pip install esptool):
WSL can't see COM ports without usbipd.
#>
param(
    [string]$Project = ".",
    [string]$Build = "build",
    [string]$Action = "build",
    [string[]]$IdfArgs = @(),
    [string]$Port = "COM3",
    [string]$Distro = "Ubuntu",
    [switch]$NoFlash,
    [switch]$Menuconfig,
    [switch]$Monitor
)
$ErrorActionPreference = "Stop"

$script = (Join-Path $PSScriptRoot "build.sh") -replace '\\', '/'
$wslScript = (wsl -d $Distro --exec wslpath -a "$script").Trim()
if ($Menuconfig) { $Action = "menuconfig"; $NoFlash = $true }

$sw = [Diagnostics.Stopwatch]::StartNew()
$wslArgs = @("-d", $Distro, "--exec", "bash", $wslScript, "-p", $Project, "-B", $Build, $Action)
if ($IdfArgs.Count) { $wslArgs += @("--") + $IdfArgs }
if ($Action -eq "menuconfig") {
    wsl @wslArgs
    exit $LASTEXITCODE
}
wsl @wslArgs | Tee-Object -Variable lines
if ($LASTEXITCODE -ne 0) { throw "$Action failed" }
Write-Host ("{0}: {1:n1}s" -f $Action, $sw.Elapsed.TotalSeconds)

if ($NoFlash -or $Action -ne "build") { exit 0 }

$buildDir = ($lines | Select-Object -Last 1).Trim()
$winBuildDir = (wsl -d $Distro --exec wslpath -w "$buildDir").Trim()
Push-Location $winBuildDir
try {
    python -m esptool --chip esp32s3 --port $Port -b 460800 --before default-reset --after hard-reset write-flash "@flash_args"
    if ($LASTEXITCODE -ne 0) { throw "flash failed" }
} finally { Pop-Location }

if ($Monitor) {
    python (Join-Path $PSScriptRoot "..\..\tools\stackchan.py") --monitor --port $Port
}
