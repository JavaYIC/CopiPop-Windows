$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
& (Join-Path $PSScriptRoot 'build.cmd')
if ($LASTEXITCODE -ne 0) {
    throw "CopiPop build failed with exit code $LASTEXITCODE."
}

$exe = Join-Path $root 'dist/CopiPop.exe'
$readme = Join-Path $root 'README.md'
$icon = Join-Path $root 'assets/copipop.svg'
$version = (Get-Item -LiteralPath $exe).VersionInfo
if ($version.ProductName -cne 'CopiPop' -or $version.ProductVersion -notmatch '^\d+\.\d+\.\d+$') {
    throw 'CopiPop.exe has invalid product version metadata.'
}
$label = "$($version.ProductMajorPart).$($version.ProductMinorPart)"
if ($version.ProductBuildPart -ne 0) {
    $label += ".$($version.ProductBuildPart)"
}
$archive = Join-Path $root "dist/CopiPop-$label-windows-x64.zip"

Add-Type -AssemblyName System.IO.Compression.FileSystem
$stream = [IO.File]::Open($archive, [IO.FileMode]::Create)
try {
    $zip = [IO.Compression.ZipArchive]::new($stream, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($entry in @(
            @{ Source = $exe; Name = 'CopiPop.exe' }
            @{ Source = $readme; Name = 'README.md' }
            @{ Source = $icon; Name = 'assets/copipop.svg' }
        )) {
            [IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $zip, $entry.Source, $entry.Name, [IO.Compression.CompressionLevel]::Optimal
            ) | Out-Null
        }
    } finally {
        $zip.Dispose()
    }
} finally {
    $stream.Dispose()
}

Get-Item -LiteralPath $exe, $archive | Select-Object Name, Length
foreach ($path in @($archive, $exe)) {
    $digest = Get-FileHash -LiteralPath $path -Algorithm SHA256
    Write-Output ('SHA256 ' + $digest.Hash + ' ' + (Split-Path -Leaf $path))
}
