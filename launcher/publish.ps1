[CmdletBinding()]
param(
    [string]$Configuration = "Release",
    [string]$Runtime = "win-x64",
    [switch]$FrameworkDependent,
    [switch]$BundleCoreDlls
)

$ErrorActionPreference = "Stop"

if (-not $env:ProgramFiles) { $env:ProgramFiles = "C:\Program Files" }
if (-not ${env:ProgramFiles(x86)}) { ${env:ProgramFiles(x86)} = "C:\Program Files (x86)" }

$LauncherDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot    = Split-Path -Parent $LauncherDir
$AppCsproj   = Join-Path $LauncherDir "src\Hoi4MpLauncher.App\Hoi4MpLauncher.App.csproj"
$OutDir      = Join-Path $LauncherDir "publish\$Runtime"

if (-not (Test-Path $AppCsproj)) {
    Write-Error "App project not found: $AppCsproj"
    exit 1
}

$selfContained = if ($FrameworkDependent) { "false" } else { "true" }

if (Test-Path $OutDir) {
    Remove-Item -Recurse -Force $OutDir
}

Write-Host "[1/2] Publishing Hoi4MpLauncher ($Configuration, $Runtime, SelfContained=$selfContained) ..."
& dotnet publish $AppCsproj `
    -c $Configuration `
    -r $Runtime `
    --self-contained $selfContained `
    -p:PublishSingleFile=true `
    -p:EnableCompressionInSingleFile=true `
    -p:IncludeNativeLibrariesForSelfExtract=true `
    -p:DebugType=None `
    -p:DebugSymbols=false `
    -o $OutDir

if ($LASTEXITCODE -ne 0) {
    Write-Error "dotnet publish failed with exit code $LASTEXITCODE"
    exit $LASTEXITCODE
}

if ($BundleCoreDlls) {
    $coreSrcDir = Join-Path $RepoRoot "src\build"
    $coreDstDir = Join-Path $OutDir "core"
    $verSrc  = Join-Path $coreSrcDir "version.dll"
    $plugSrc = Join-Path $coreSrcDir "hoi4_perf_accel.dll"
    if ((Test-Path $verSrc) -and (Test-Path $plugSrc)) {
        New-Item -ItemType Directory -Force -Path $coreDstDir | Out-Null
        Copy-Item -Force $verSrc  (Join-Path $coreDstDir "version.dll")
        Copy-Item -Force $plugSrc (Join-Path $coreDstDir "hoi4_perf_accel.dll")
        Write-Host "[2/2] Bundled core DLLs into $coreDstDir"
    } else {
        Write-Warning "Core DLLs not found in $coreSrcDir (skipped bundling)."
    }
} else {
    Write-Host "[2/2] Skipped core DLL bundling (pass -BundleCoreDlls to include src/build/*.dll)."
}

$exePath = Join-Path $OutDir "Hoi4MpLauncher.exe"
if (Test-Path $exePath) {
    $info = Get-Item $exePath
    $sizeMb = [Math]::Round($info.Length / 1MB, 2)
    $hash = (Get-FileHash -Algorithm SHA256 $exePath).Hash
    Write-Host "[DONE] Published: $exePath ($sizeMb MB, SHA-256: $hash)"
} else {
    Write-Error "Expected output executable not found: $exePath"
    exit 1
}
