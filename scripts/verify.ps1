# One offline gate for developers, CI and release preparation.
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
& (Join-Path $PSScriptRoot 'check.cmd')
if ($LASTEXITCODE -ne 0) { throw "Regression tests failed ($LASTEXITCODE)." }
& (Join-Path $PSScriptRoot 'package.ps1') -CheckedBuild
$exe = Join-Path $root 'build/package/CopiPop.exe'
$version = (Get-Item -LiteralPath $exe).VersionInfo.ProductVersion
$zip = Join-Path $root "build/package/CopiPop-$version-windows-x64.zip"
if (!(Test-Path -LiteralPath $zip -PathType Leaf)) { throw 'Portable archive missing.' }
Write-Host "PASS CopiPop $version offline verification and portable package"
