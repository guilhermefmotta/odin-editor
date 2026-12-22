# dist\odin-editor.exe: the whole program (ui/ and the Fira Code font are
# compiled in, the runtime is static). It writes editor.toml beside itself on first run.
# At run time the Vulkan loader installed with the GPU driver (vulkan-1.dll) is used.
# Also dist\odin-editor-windows-x64.zip: odin-editor.exe, odin-server.exe and the remote servers
# of -Remote (default dist\remote: scripts/package_remote_server.sh) as remote\<os>-<arch>\odin-server,
# and ripgrep (Search in Files): -Rg <rg.exe> (scripts/fetch_ripgrep.sh windows-x86_64 <dir>) as rg.exe beside the
# program, its licenses in licenses\ripgrep\.
#
#   scripts\package_windows.ps1 [-Build build] [-Out dist] [-Config Release]
param(
	[string]$Build = "build",
	[string]$Out = "dist",
	[string]$Config = "Release",
	[string]$Remote = "dist/remote",
	[string]$Rg = ""
)
$ErrorActionPreference = "Stop"

$Exe = Join-Path $Build "$Config\odin-editor.exe"
if (-not (Test-Path $Exe)) { $Exe = Join-Path $Build "odin-editor.exe" }
if (-not (Test-Path $Exe)) { throw "no odin-editor.exe in $Build" }

New-Item -ItemType Directory -Force -Path $Out | Out-Null
Copy-Item -Force $Exe (Join-Path $Out "odin-editor.exe")

Write-Output (Join-Path $Out "odin-editor.exe")

$Stage = Join-Path $Out "odin-editor-windows-x64"
if (Test-Path $Stage) { Remove-Item -Recurse -Force $Stage }
New-Item -ItemType Directory -Force -Path $Stage | Out-Null
Copy-Item $Exe $Stage
$Server = Join-Path (Split-Path $Exe) "odin-server.exe"
if (Test-Path $Server) { Copy-Item $Server $Stage }
if (Test-Path $Remote) { Copy-Item -Recurse $Remote (Join-Path $Stage "remote") }
if ($Rg -and (Test-Path $Rg)) {
	Copy-Item $Rg (Join-Path $Stage "rg.exe")
	$Licenses = Join-Path $Stage "licenses\ripgrep"
	New-Item -ItemType Directory -Force -Path $Licenses | Out-Null
	Copy-Item (Join-Path $PSScriptRoot "..\third_party\ripgrep\*") $Licenses
} elseif ($env:REQUIRE_RG -eq "1") {
	Write-Error "no ripgrep to bundle (-Rg): the release carries it, users install nothing"
	exit 1
} else {
	Write-Warning "no ripgrep bundled (-Rg): Search in Files uses rg on PATH or its built-in engine"
}
$Zip = Join-Path $Out "odin-editor-windows-x64.zip"
if (Test-Path $Zip) { Remove-Item -Force $Zip }
Compress-Archive -Path (Join-Path $Stage "*") -DestinationPath $Zip
Write-Output $Zip
