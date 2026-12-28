# Detached ECDSA-P256 signatures over the exact bytes shipped. Verification
# requires only the public key compiled into CopiPop, including on CI.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string[]]$Path,
    [switch]$Sign
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
function ConvertFrom-SignatureHex([string]$Hex, [int]$Length) {
    if ($Hex.Length -ne 2*$Length -or $Hex -notmatch '^[0-9a-fA-F]+$') { throw 'Invalid signature encoding.' }
    $bytes = [byte[]]::new($Length)
    for ($i=0; $i -lt $Length; $i++) { $bytes[$i]=[Convert]::ToByte($Hex.Substring(2*$i,2),16) }
    return ,$bytes
}
$source = [IO.File]::ReadAllText((Join-Path $root 'src/release_key.h'))
if ($source -cnotmatch 'signingKey\[\] = L"([0-9A-F]{144})";') { throw 'Missing release public key.' }
$blob = ConvertFrom-SignatureHex $Matches[1] 72
$format = [Security.Cryptography.CngKeyBlobFormat]::EccPublicBlob
$key = [Security.Cryptography.CngKey]::Import($blob,$format)
$verifier = [Security.Cryptography.ECDsaCng]::new($key)
$signer = $null
try {
    if ($Sign) {
        foreach ($cert in (Get-ChildItem Cert:\CurrentUser\My | Where-Object {
            $_.Subject -eq 'CN=CopiPop Release Signing' -and $_.HasPrivateKey
        })) {
            $candidate = [Security.Cryptography.X509Certificates.ECDsaCertificateExtensions]::GetECDsaPrivateKey($cert)
            if (!$candidate) { continue }
            if ([Convert]::ToBase64String($candidate.Key.Export($format)) -ceq [Convert]::ToBase64String($blob)) {
                $signer = $candidate
                break
            }
            $candidate.Dispose()
        }
        if (!$signer) { throw 'Matching CopiPop release certificate unavailable. Do not generate a replacement key.' }
    }
    foreach ($item in $Path) {
        $file = Get-Item -LiteralPath $item
        $hash = ConvertFrom-SignatureHex (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash 32
        $sidecar = $file.FullName + '.sig'
        if ($Sign) {
            $sig = $signer.SignHash($hash)
            if (!$verifier.VerifyHash($hash,$sig)) { throw 'Signing key mismatch.' }
            $hex = [BitConverter]::ToString($sig).Replace('-','')
            $stream = [IO.File]::Open($sidecar,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None)
            try { $stream.Write([Text.Encoding]::ASCII.GetBytes($hex),0,$hex.Length) } finally { $stream.Dispose() }
        }
        if ((Get-Item -LiteralPath $sidecar).Length -ne 128) { throw 'Unexpected signature length.' }
        $sig = ConvertFrom-SignatureHex ([IO.File]::ReadAllText($sidecar)) 64
        if (!$verifier.VerifyHash($hash,$sig)) { throw "Signature verification failed for $($file.Name)." }
        Write-Host "Verified detached signature for $($file.Name)"
    }
} finally {
    if ($signer) { $signer.Dispose() }
    $verifier.Dispose()
    $key.Dispose()
}
