# This is a local release gate, never run on push or in CI. Use a clean
# archive of the exact pushed commit so local notes and data cannot ship.
[CmdletBinding()]
param([switch]$Sign)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$head = git -C $root rev-parse --verify HEAD
if ($LASTEXITCODE -or $head -notmatch '^[0-9a-f]{40}$') { throw 'Cannot identify HEAD.' }
if ($Sign) {
    $remote = git -C $root ls-remote --exit-code https://github.com/JavaYIC/CopiPop-Windows.git refs/heads/main
    if ($LASTEXITCODE -or ($remote -split '\s+')[0] -cne $head) {
        throw 'Only the current published main commit may be signed.'
    }
}
$work = Join-Path $env:TEMP ('CopiPop-release-' + [guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($work) | Out-Null
$source = Join-Path $work 'source'
$archive = Join-Path $work 'source.zip'
git -C $root archive --format=zip "--output=$archive" $head -- src tests assets scripts README.md
if ($LASTEXITCODE) { throw 'Could not export the committed source.' }
Expand-Archive -LiteralPath $archive -DestinationPath $source
& (Join-Path $source 'scripts/verify.ps1')
$package = Join-Path $source 'build/package'
$exe = Join-Path $package 'CopiPop.exe'
$version = (Get-Item -LiteralPath $exe).VersionInfo.ProductVersion
$zip = Join-Path $package "CopiPop-$version-windows-x64.zip"
if ($Sign) {
    $verify = Join-Path $source 'scripts/release-signature.ps1'
    & $verify -Path @($exe,$zip) -Sign
    & $verify -Path @($exe,$zip)
}
Write-Host "Verified v$version at $head, signed=$Sign. No tag, upload or release was created."
Write-Host "Artifacts: $package"
