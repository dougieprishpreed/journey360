<#
  Lifts the user's decrypted EBOOT to C++ with ps3recomp (deps\ps3recomp): work\elf\EBOOT.elf -> work\lift.
  Game-derived output, never committed. About 3 minutes on a Ryzen 5 5500 with -Jobs 6.

    powershell -ExecutionPolicy Bypass -File tools\lift_ppu.ps1 [-Elf work\elf\EBOOT.elf] [-Jobs 6]

  --hle-stubs turns each firmware import stub into ps3_hle_call(nid); --code-end (the end of the import stub
  section, the last executable section) keeps read-only data from being lifted as code.
#>
param(
    [string]$Elf = "work\elf\EBOOT.elf",
    [string]$CodeEnd = "0x4b536c",
    [int]$Jobs = 6
)
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
Set-Location $root
$sdk = "deps\ps3recomp"
$loaderOut = "work\loader\EBOOT"
if (-not (Test-Path "$loaderOut\EBOOT.functions.json")) {
    python -I "$sdk\tools\ppu_loader.py" $Elf -o $loaderOut
    if ($LASTEXITCODE -ne 0) { throw "ppu_loader.py failed" }
}
$out = "work\lift_new"
if (Test-Path $out) { Remove-Item -Recurse -Force $out }
python -I "$sdk\tools\ppu_lifter.py" $Elf --functions "$loaderOut\EBOOT.functions.json" `
    --hle-stubs "$loaderOut\EBOOT.imports.json" --code-end $CodeEnd --jobs $Jobs --output $out
if ($LASTEXITCODE -ne 0) { throw "ppu_lifter.py failed" }
if (Test-Path "work\lift") { Remove-Item -Recurse -Force "work\lift" }
Rename-Item $out "lift"
Write-Host "lift in work\lift"
