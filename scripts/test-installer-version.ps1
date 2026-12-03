$ErrorActionPreference = 'Stop'
$canonical = & (Join-Path $PSScriptRoot 'get-sonect-version.ps1')
$temp = Join-Path ([IO.Path]::GetTempPath()) ('sonect-version-test-' + [guid]::NewGuid())
function Reject([scriptblock]$action, [string]$message) {
    try { & $action; throw 'Expected version mismatch was accepted' }
    catch { if ($_.Exception.Message -notlike "*$message*") { throw } }
}
try {
    New-Item -ItemType Directory -Force "$temp/scripts","$temp/cef/sonect" | Out-Null
    Copy-Item (Join-Path $PSScriptRoot 'get-sonect-version.ps1') "$temp/scripts/"
    foreach ($version in @('1.0.87', '2.3.456', '3.0.0')) {
        Set-Content "$temp/cef/sonect/VERSION" $version
        if ((& "$temp/scripts/get-sonect-version.ps1") -cne $version) {
            throw 'Version resolver uses a stale hardcoded version'
        }
    }
    foreach ($version in @('1.156.0.30.85', '1.0.87-preview', '1.00.87')) {
        Set-Content "$temp/cef/sonect/VERSION" $version
        Reject { & "$temp/scripts/get-sonect-version.ps1" } 'Sonect version must use'
    }
    Reject { & (Join-Path $PSScriptRoot 'build-connect-installer.ps1') -PayloadPath 'unused-fixture' -Version '0.0.0' -OutFile 'unused-fixture.exe' } 'Installer version must match'
    Write-Host "PASS: canonical version $canonical; three-component versions resolve and stale overrides are rejected"
} finally {
    Remove-Item -LiteralPath $temp -Recurse -Force -ErrorAction SilentlyContinue
}
