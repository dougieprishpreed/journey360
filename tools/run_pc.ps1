<#
  Runs the PC reference build unattended: hidden, muted, no keyboard, never taking focus (the user works on this PC).
  Output: work\run\<Name>\stdout.log, stderr.log, frames\ (BMP dumps when -DumpEvery is set).

    powershell -ExecutionPolicy Bypass -File tools\run_pc.ps1 -Name boot1 -Seconds 120 [-DumpEvery 60]
                [-PadScript "20:0x0008,25:0x4000"] [-Env "NAME=value;NAME2=value"] [-NoTrap]

  -PadScript is ps3recomp's PAD_SCRIPT: "<seconds>:<button mask>,...", START 0x0008, CROSS 0x4000.
  F360_TRAP_TEXT=1 is on unless -NoTrap (pc\main.cpp, the .text data-access trap).
#>
param(
    [Parameter(Mandatory = $true)][string]$Name,
    [int]$Seconds = 120,
    [int]$DumpEvery = 0,
    [string]$PadScript = "",
    [string]$Env = "",   # "NAME=value;NAME2=value"
    [switch]$NoTrap,
    [switch]$Trace,  # the F360_ENTRY_CHECK build in pc\build-trace (tools\build_pc.cmd trace)
    [switch]$Prof    # Release with debug info in pc\build-prof (tools\build_pc.cmd prof), for tools\thread_sample.py
)
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$exe = Join-Path $root $(if ($Trace) { "pc\build-trace\forever360_pc.exe" } elseif ($Prof) { "pc\build-prof\forever360_pc.exe" } else { "pc\build\forever360_pc.exe" })
$elf = Join-Path $root "work\elf\EBOOT.elf"
$game = Join-Path $root "Katamari Forever [BLUS30336]"
$out = Join-Path $root "work\run\$Name"
New-Item -ItemType Directory -Force $out | Out-Null

$vars = @{
    PS3RECOMP_HIDDEN_WINDOW = "1"   # off-screen, never activated (tools/ps3recomp/patches)
    PS3_MUTE                = "1"   # the game's audio path runs; the output is silent
    PAD_NO_KEYBOARD         = "1"
    PS3_VFS_ROOT            = $game
    # SPURS_QUEUE_PUSH, SPURS_NO_CHAIN_EVENTS and SPURS_JC_SYNC are on in every build (console/rehost/f360_defaults.h).
}
if (-not $NoTrap) { $vars.F360_TRAP_TEXT = "1" }
if ($PadScript) { $vars.PAD_SCRIPT = $PadScript }
if ($DumpEvery -gt 0) {
    $vars.CELLMARK_DUMP = "100000"
    $vars.CELLMARK_DUMP_EVERY = "$DumpEvery"
    $vars.CELLMARK_DUMP_DIR = (Join-Path $out "frames")
    New-Item -ItemType Directory -Force $vars.CELLMARK_DUMP_DIR | Out-Null
}
foreach ($pair in ($Env -split ";")) {
    if ($pair -match "^\s*([^=]+?)\s*=(.*)$") { $vars[$Matches[1]] = $Matches[2] }
}
$saved = @{}
foreach ($k in $vars.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $vars[$k]) }
try {
    $p = Start-Process -FilePath $exe -ArgumentList "`"$elf`"" -WorkingDirectory $out -WindowStyle Hidden -PassThru `
        -RedirectStandardOutput (Join-Path $out "stdout.log") -RedirectStandardError (Join-Path $out "stderr.log")
} finally {
    foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k]) }
}
$exited = $p.WaitForExit($Seconds * 1000)
if (-not $exited) { Stop-Process -Id $p.Id -Force; $p.WaitForExit() }
$status = if ($exited) { "exited $($p.ExitCode)" } else { "stopped after $Seconds s" }
"$Name`: $status" | Tee-Object -FilePath (Join-Path $out "result.txt")
