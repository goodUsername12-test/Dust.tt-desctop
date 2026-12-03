param(
    [Parameter(Mandatory=$true)][string]$BinaryDir,
    [string]$SourceDir = ""
)

$ErrorActionPreference = "Stop"

$found = @(Get-ChildItem -Path $BinaryDir -Recurse -Filter "dustcode.exe")
if ($found.Count -eq 0) {
    throw "No dustcode.exe found under $BinaryDir"
}
if ($found.Count -gt 1) {
    $list = ($found | ForEach-Object { $_.FullName }) -join ", "
    throw "Expected exactly one dustcode.exe under $BinaryDir, found $($found.Count): $list"
}

$exe = $found[0].FullName
$exeBytesLen = $found[0].Length
Write-Host "Verifying standalone single-file exe: $exe ($exeBytesLen bytes)"

# Verify PE32+ x64 header and IMAGE_SUBSYSTEM_WINDOWS_GUI (2) so double-clicking never pops a CMD window
$fs = [System.IO.File]::OpenRead($exe)
try {
    $br = New-Object System.IO.BinaryReader($fs)
    $mz = $br.ReadUInt16()
    if ($mz -ne 0x5A4D) { throw "Invalid PE header (missing MZ signature)" }
    $fs.Seek(0x3C, [System.IO.SeekOrigin]::Begin) | Out-Null
    $peOffset = $br.ReadInt32()
    $fs.Seek($peOffset, [System.IO.SeekOrigin]::Begin) | Out-Null
    $peSig = $br.ReadUInt32()
    if ($peSig -ne 0x00004550) { throw "Invalid PE signature at offset $peOffset" }
    $machine = $br.ReadUInt16()
    if ($machine -ne 0x8664) { throw "Expected x64 PE machine (0x8664), got 0x$($machine.ToString('X4'))" }
    # OptionalHeader starts at peOffset + 24; Magic is +0 (0x020B for PE32+), Subsystem is +68
    $fs.Seek($peOffset + 24, [System.IO.SeekOrigin]::Begin) | Out-Null
    $optMagic = $br.ReadUInt16()
    if ($optMagic -ne 0x020B) { throw "Expected PE32+ optional header (0x020B), got 0x$($optMagic.ToString('X4'))" }
    $fs.Seek($peOffset + 24 + 68, [System.IO.SeekOrigin]::Begin) | Out-Null
    $subsystem = $br.ReadUInt16()
    if ($subsystem -ne 2) { throw "Expected IMAGE_SUBSYSTEM_WINDOWS_GUI (2), got $subsystem" }
    Write-Host "PE verification PASSED: x64 PE32+, Subsystem=WINDOWS_GUI (2, zero CMD popup)"
}
finally {
    $fs.Dispose()
}

# Copy ONLY dustcode.exe into an isolated empty temp directory (zero neighboring DLLs)
$isoDir = Join-Path ([System.IO.Path]::GetTempPath()) ("dustcode_isolated_" + [Guid]::NewGuid().ToString("N").Substring(0, 8))
New-Item -ItemType Directory -Force -Path $isoDir | Out-Null
$isoExe = Join-Path $isoDir "dustcode.exe"
Copy-Item -Path $exe -Destination $isoExe -Force

try {
    Write-Host "--- Checking --version ---"
    $verOut = & $isoExe --version 2>&1 | Out-String
    Write-Host $verOut.Trim()
    if ($LASTEXITCODE -ne 0) { throw "--version exited with $LASTEXITCODE" }
    if ($verOut -notmatch "DustCode Desktop 2\.0\.0") { throw "Unexpected --version output: $verOut" }
    if ($verOut -notmatch "Native C\+\+20 Core 2\.0\.0") { throw "Native C++20 core not loaded in --version: $verOut" }

    Write-Host "--- Checking --help ---"
    $helpOut = & $isoExe --help 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0) { throw "--help exited with $LASTEXITCODE" }
    if ($helpOut -notmatch "DustCode Desktop 2\.0\.0") { throw "Unexpected --help output: $helpOut" }

    Write-Host "--- Running standalone --self-test ---"
    $selfOut = & $isoExe --self-test 2>&1 | Out-String
    Write-Host $selfOut
    if ($LASTEXITCODE -ne 0) { throw "--self-test failed with exit code $LASTEXITCODE" }
    if ($selfOut -notmatch "0 failed") { throw "--self-test did not report 0 failed" }
    Write-Host "Standalone single-file desktop self-test PASSED."
}
finally {
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $isoDir
}

# Stage standalone dist/dustcode.exe, release zip, SHA256SUMS.txt, and GITHUB_ENV metadata
if (-not [string]::IsNullOrWhiteSpace($SourceDir) -and (Test-Path $SourceDir)) {
    $distDir = Join-Path $SourceDir "dist"
    New-Item -ItemType Directory -Force -Path $distDir | Out-Null
    $distExe = Join-Path $distDir "dustcode.exe"
    $distReadme = Join-Path $distDir "README.md"
    $zipPath = Join-Path $SourceDir "dustcode-windows-x64.zip"
    $sumsPath = Join-Path $SourceDir "SHA256SUMS.txt"

    Copy-Item -Path $exe -Destination $distExe -Force
    $srcReadme = Join-Path $SourceDir "README.md"
    if (Test-Path $srcReadme) {
        Copy-Item -Path $srcReadme -Destination $distReadme -Force
        Compress-Archive -Path $distExe, $distReadme -DestinationPath $zipPath -Force
    } else {
        Compress-Archive -Path $distExe -DestinationPath $zipPath -Force
    }

    $exeSize = (Get-Item $distExe).Length
    $exeHash = (Get-FileHash -Algorithm SHA256 $distExe).Hash.ToLowerInvariant()
    $zipHash = (Get-FileHash -Algorithm SHA256 $zipPath).Hash.ToLowerInvariant()
    @(
        "$exeHash  dustcode.exe"
        "$zipHash  dustcode-windows-x64.zip"
    ) | Out-File -Encoding ascii $sumsPath

    if ($env:GITHUB_ENV) {
        Add-Content -Path $env:GITHUB_ENV -Value "DUSTCODE_EXE_BYTES=$exeSize"
        Add-Content -Path $env:GITHUB_ENV -Value "DUSTCODE_EXE_SHA256=$exeHash"
    }
    Write-Host "Staged standalone artifact: $distExe ($exeSize bytes, sha256=$exeHash)"
}
