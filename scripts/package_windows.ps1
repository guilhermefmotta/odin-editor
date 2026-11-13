# dist\custom_editor.exe (the whole program: ui/ is compiled in, the runtime is
# static) and dist\custom_editor-windows-x64.zip holding it.
# At run time the Vulkan loader installed with the GPU driver (vulkan-1.dll) is used.
#
#   scripts\package_windows.ps1 [-Build build] [-Out dist] [-Config Release]
param(
	[string]$Build = "build",
	[string]$Out = "dist",
	[string]$Config = "Release"
)
$ErrorActionPreference = "Stop"

$Exe = Join-Path $Build "$Config\custom_editor.exe"
if (-not (Test-Path $Exe)) { $Exe = Join-Path $Build "custom_editor.exe" }
if (-not (Test-Path $Exe)) { throw "no custom_editor.exe in $Build" }

New-Item -ItemType Directory -Force -Path $Out | Out-Null
Copy-Item -Force $Exe (Join-Path $Out "custom_editor.exe")

$Zip = Join-Path $Out "custom_editor-windows-x64.zip"
if (Test-Path $Zip) { Remove-Item -Force $Zip }
Compress-Archive -Path (Join-Path $Out "custom_editor.exe") -DestinationPath $Zip
Write-Output $Zip
