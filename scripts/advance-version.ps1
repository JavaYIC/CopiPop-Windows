[CmdletBinding()]
param([switch]$Minor)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$headerPath = Join-Path $root 'src/version.h'
$header = [IO.File]::ReadAllText($headerPath)
$pattern = [regex]'(?m)^(#define COPIPOP_VERSION_(MAJOR|MINOR|PATCH) )([0-9]+)(\r?)$'
$components = @{}
foreach ($entry in $pattern.Matches($header)) {
    $component = $entry.Groups[2].Value
    if ($components.ContainsKey($component)) { throw "Duplicate version component $component in src/version.h." }
    $components[$component] = [int]$entry.Groups[3].Value
}
if ($components.Count -ne 3) { throw 'Expected major, minor, and patch in src/version.h.' }

$previous = '{0}.{1}.{2}' -f $components.MAJOR, $components.MINOR, $components.PATCH
$increment = if ($Minor) { 'MINOR' } else { 'PATCH' }
$components[$increment]++
if ($Minor) { $components.PATCH = 0 }
if ($components.Values | Where-Object { $_ -gt 65535 }) {
    throw 'Version components must fit in Windows version resources.'
}

$updated = $pattern.Replace($header, { param($match)
    $match.Groups[1].Value + $components[$match.Groups[2].Value] + $match.Groups[4].Value
})
[IO.File]::WriteAllText($headerPath, $updated, [Text.UTF8Encoding]::new($false))
$next = '{0}.{1}.{2}' -f $components.MAJOR, $components.MINOR, $components.PATCH
Write-Output "CopiPop version $previous -> $next"
