<#
Packs a release: dist\EU4Perf-<version>.zip with version.dll (build it first with build.bat), the release
EU4Perf.ini (packaging\), grant_lock_pages.ps1, README.md, LICENSE and THIRD_PARTY_NOTICES.txt; prints SHA-256 of the
zip and of version.dll for the release notes.

  powershell -ExecutionPolicy Bypass -File tools\package.ps1 -Version 1.0.2
#>
param([Parameter(Mandatory)][string]$Version)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
$stage = "dist\EU4Perf-$Version"
$zip = "dist\EU4Perf-$Version.zip"
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
if (Test-Path $zip) { Remove-Item -Force $zip }
New-Item -ItemType Directory -Force $stage | Out-Null
Copy-Item build\version.dll, packaging\EU4Perf.ini, tools\grant_lock_pages.ps1, README.md, LICENSE, THIRD_PARTY_NOTICES.txt $stage
Compress-Archive -Path "$stage\*" -DestinationPath $zip
Get-FileHash -Algorithm SHA256 $zip, "$stage\version.dll" | Format-Table Hash, Path -AutoSize
