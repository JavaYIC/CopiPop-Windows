$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$headerPath = Join-Path $root 'src/version.h'
$header = [IO.File]::ReadAllText($headerPath)
$pattern = [regex]'(?m)^(#define COPIPOP_VERSION_MINOR )([0-9]+)(\r?)$'
$entries = $pattern.Matches($header)
if ($entries.Count -ne 1) { throw 'Expected one COPIPOP_VERSION_MINOR in src/version.h.' }
$minor = [int]$entries[0].Groups[2].Value
if ($minor -ge 65535) { throw 'Version components must fit in Windows version resources.' }
$updated = $pattern.Replace($header, { param($match)
    $match.Groups[1].Value + ($minor + 1) + $match.Groups[3].Value
})
[IO.File]::WriteAllText($headerPath, $updated, [Text.UTF8Encoding]::new($false))
Write-Output "CopiPop minor version $minor to $($minor + 1)"
