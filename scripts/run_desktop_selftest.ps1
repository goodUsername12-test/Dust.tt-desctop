param(
    [Parameter(Mandatory=$true)][string]$BinaryDir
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
Write-Host "Verifying standalone single-file exe: $exe ($($found[0].Length) bytes)"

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
