[CmdletBinding()]
param([switch]$CheckedBuild)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if ($CheckedBuild) {
    # Only stage a copy of the executable just tested. Never replace the running portable app.
    $output = Join-Path $root 'build/package'
    [IO.Directory]::CreateDirectory($output) | Out-Null
    $candidate = Join-Path $root 'build/CopiPop-check.exe'
    $exe = Join-Path $output 'CopiPop.exe'
    Copy-Item -LiteralPath $candidate -Destination $exe
    if ((Get-FileHash -LiteralPath $exe).Hash -ne (Get-FileHash -LiteralPath $candidate).Hash) {
        throw 'Tested executable changed during staging.'
    }
} else {
    & (Join-Path $PSScriptRoot 'build.cmd')
    if ($LASTEXITCODE -ne 0) { throw "CopiPop build failed with exit code $LASTEXITCODE." }
    $output = Join-Path $root 'dist'
    $exe = Join-Path $output 'CopiPop.exe'
}
$readme = Join-Path $root 'README.md'
$icon = Join-Path $root 'assets/copipop.svg'
$version = (Get-Item -LiteralPath $exe).VersionInfo
if ($version.ProductName -cne 'CopiPop' -or $version.ProductVersion -notmatch '^\d+\.\d+\.\d+$') {
    throw 'CopiPop.exe has invalid product version metadata.'
}
$header = [IO.File]::ReadAllText((Join-Path $root 'src/version.h'))
$expected = foreach ($component in 'MAJOR','MINOR','PATCH') {
    $values = [regex]::Matches($header, "(?m)^#define COPIPOP_VERSION_$component ([0-9]+)\r?$")
    if ($values.Count -ne 1) { throw "Invalid version field $component" }
    $values[0].Groups[1].Value
}
$label = $expected -join '.'
if ($label -cne $version.ProductVersion -or $label -cne $version.FileVersion) {
    throw 'Version resource disagrees with src/version.h.'
}
$archive = Join-Path $output "CopiPop-$label-windows-x64.zip"

# Build and verify beside the target. A failed write must not truncate the
# previous package or accidentally ship local user data.
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$files = @(
    @{ Source = $exe; Name = 'CopiPop.exe' }
    @{ Source = $readme; Name = 'README.md' }
    @{ Source = $icon; Name = 'assets/copipop.svg' }
)
$temp = $archive + '.' + [guid]::NewGuid().ToString('N') + '.tmp'
try {
    $zip = [IO.Compression.ZipFile]::Open($temp, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($file in $files) {
            [IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $zip, $file.Source, $file.Name, [IO.Compression.CompressionLevel]::Optimal
            ) | Out-Null
        }
    } finally {
        $zip.Dispose()
    }
    $zip = [IO.Compression.ZipFile]::OpenRead($temp)
    try {
        if ($zip.Entries.Count -ne $files.Count) { throw 'Unexpected entry count.' }
        foreach ($file in $files) {
            $entry = $zip.GetEntry($file.Name)
            if (!$entry -or $entry.Length -ne (Get-Item -LiteralPath $file.Source).Length) {
                throw "Invalid ZIP entry $($file.Name)."
            }
            $stream = $entry.Open()
            try {
                $actual = (Get-FileHash -InputStream $stream -Algorithm SHA256).Hash
            } finally {
                $stream.Dispose()
            }
            if ($actual -ne (Get-FileHash -LiteralPath $file.Source -Algorithm SHA256).Hash) {
                throw "ZIP contents differ from $($file.Name)."
            }
        }
    } finally {
        $zip.Dispose()
    }
    if ([IO.File]::Exists($archive)) {
        [IO.File]::Replace($temp, $archive, [NullString]::Value)
    } else {
        [IO.File]::Move($temp, $archive)
    }
} finally {
    if ([IO.File]::Exists($temp)) { [IO.File]::Delete($temp) }
}

Get-Item -LiteralPath $exe, $archive | Select-Object Name, Length
foreach ($path in @($archive, $exe)) {
    $digest = Get-FileHash -LiteralPath $path -Algorithm SHA256
    Write-Output ('SHA256 ' + $digest.Hash + ' ' + (Split-Path -Leaf $path))
}
