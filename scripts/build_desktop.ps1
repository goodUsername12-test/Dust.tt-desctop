param(
    [Parameter(Mandatory=$true)][string]$SourceDir,
    [Parameter(Mandatory=$true)][string]$BinaryDir,
    [Parameter(Mandatory=$true)][string]$NativeDll,
    [string]$Config = "Release"
)

$ErrorActionPreference = "Stop"

Write-Host "=== Building DustCode Desktop (C# WPF + Embedded C++20 Core) ==="
Write-Host "SourceDir : $SourceDir"
Write-Host "BinaryDir : $BinaryDir"
Write-Host "NativeDll : $NativeDll"
Write-Host "Config    : $Config"

if (-not (Test-Path $NativeDll)) {
    throw "Native C++20 DLL not found at: $NativeDll"
}

$dotnet = Get-Command dotnet -ErrorAction SilentlyContinue
if (-not $dotnet) {
    throw "dotnet SDK not found in PATH. Install .NET 8.0 SDK (Windows Desktop)."
}

& dotnet --info | Select-Object -First 8

$csproj = Join-Path $SourceDir "desktop\DustCode.Desktop\DustCode.Desktop.csproj"
if (-not (Test-Path $csproj)) {
    throw "Desktop csproj not found: $csproj"
}

# Stage intermediate obj/bin/publish OUTSIDE CMake build/ so Get-ChildItem build -Filter dustcode.exe finds ONLY the final single-file exe
$stageRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("dustcode_cs_stage_" + [Guid]::NewGuid().ToString("N").Substring(0, 8))
$objDir = Join-Path $stageRoot "obj"
$binDir = Join-Path $stageRoot "bin"
$pubDir = Join-Path $stageRoot "publish"
New-Item -ItemType Directory -Force -Path $objDir, $binDir, $pubDir | Out-Null

try {
    $publishArgs = @(
        "publish", $csproj,
        "-c", "Release",
        "-r", "win-x64",
        "--self-contained", "true",
        "-p:PublishSingleFile=true",
        "-p:IncludeNativeLibrariesForSelfExtract=true",
        "-p:IncludeAllContentForSelfExtract=true",
        "-p:EnableCompressionInSingleFile=true",
        "-p:DebugType=None",
        "-p:DebugSymbols=false",
        "-p:NativeDllPath=$NativeDll",
        "-p:BaseIntermediateOutputPath=$objDir\",
        "-p:BaseOutputPath=$binDir\",
        "-o", $pubDir
    )

    Write-Host "Running: dotnet $($publishArgs -join ' ')"
    & dotnet @publishArgs
    if ($LASTEXITCODE -ne 0) {
        throw "dotnet publish failed with exit code $LASTEXITCODE"
    }

    $builtExe = Join-Path $pubDir "dustcode.exe"
    if (-not (Test-Path $builtExe)) {
        throw "Published single-file dustcode.exe was not found at $builtExe"
    }

    $outDir = Join-Path $BinaryDir "Release"
    New-Item -ItemType Directory -Force -Path $outDir | Out-Null
    $finalExe = Join-Path $outDir "dustcode.exe"
    Copy-Item -Path $builtExe -Destination $finalExe -Force

    $size = (Get-Item $finalExe).Length
    Write-Host "Published standalone single-file DustCode Desktop: $finalExe ($size bytes)"
}
finally {
    if (Test-Path $stageRoot) {
        Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $stageRoot
    }
}
