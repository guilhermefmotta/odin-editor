# dist\odin-editor.exe: the whole program (ui/ and the Fira Code font are
# compiled in, the runtime is static). It writes editor.toml beside itself on first run.
# At run time the Vulkan loader installed with the GPU driver (vulkan-1.dll) is used.
#
#   scripts\package_windows.ps1 [-Build build] [-Out dist] [-Config Release]
param(
	[string]$Build = "build",
	[string]$Out = "dist",
	[string]$Config = "Release"
)
$ErrorActionPreference = "Stop"

$Exe = Join-Path $Build "$Config\odin-editor.exe"
if (-not (Test-Path $Exe)) { $Exe = Join-Path $Build "odin-editor.exe" }
if (-not (Test-Path $Exe)) { throw "no odin-editor.exe in $Build" }

New-Item -ItemType Directory -Force -Path $Out | Out-Null
Copy-Item -Force $Exe (Join-Path $Out "odin-editor.exe")

Write-Output (Join-Path $Out "odin-editor.exe")
