param(
    [string]$Version = ""
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$VendorBin = Join-Path $RepoRoot "vendor\bin"
$BuildDir = Join-Path $RepoRoot "build"

New-Item -ItemType Directory -Path $VendorBin -Force | Out-Null

$Headers = @{ "User-Agent" = "AoniBackup-Build" }
if ([string]::IsNullOrWhiteSpace($Version)) {
    $Release = Invoke-RestMethod -Uri "https://api.github.com/repos/restic/restic/releases/latest" -Headers $Headers
} else {
    $Tag = if ($Version.StartsWith("v")) { $Version } else { "v$Version" }
    $Release = Invoke-RestMethod -Uri "https://api.github.com/repos/restic/restic/releases/tags/$Tag" -Headers $Headers
}

$VerNum = $Release.tag_name.TrimStart("v")
$ZipName = "restic_${VerNum}_windows_amd64.zip"
$ZipAsset = $Release.assets | Where-Object { $_.name -eq $ZipName } | Select-Object -First 1
$SumsAsset = $Release.assets | Where-Object { $_.name -eq "SHA256SUMS" } | Select-Object -First 1

if (-not $ZipAsset) { throw "Asset not found: $ZipName in release $($Release.tag_name)" }
if (-not $SumsAsset) { throw "Asset not found: SHA256SUMS in release $($Release.tag_name)" }

$TmpDir = Join-Path ([System.IO.Path]::GetTempPath()) ("aoni_fetch_engine_" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $TmpDir -Force | Out-Null

try {
    $ZipPath = Join-Path $TmpDir $ZipName
    $SumsPath = Join-Path $TmpDir "SHA256SUMS"

    Write-Host "Downloading $ZipName ($($Release.tag_name))..."
    Invoke-WebRequest -Uri $ZipAsset.browser_download_url -OutFile $ZipPath -Headers $Headers -UseBasicParsing
    Invoke-WebRequest -Uri $SumsAsset.browser_download_url -OutFile $SumsPath -Headers $Headers -UseBasicParsing

    $ExpectedLine = Get-Content $SumsPath | Where-Object { $_ -match ([regex]::Escape($ZipName) + "$") } | Select-Object -First 1
    if (-not $ExpectedLine) { throw "Could not find SHA-256 entry for $ZipName in SHA256SUMS" }
    $ExpectedHash = ($ExpectedLine -split '\s+')[0].ToLowerInvariant()
    $ActualHash = (Get-FileHash -Path $ZipPath -Algorithm SHA256).Hash.ToLowerInvariant()

    if ($ActualHash -ne $ExpectedHash) {
        throw "SHA-256 mismatch for $ZipName! expected=$ExpectedHash actual=$ActualHash"
    }
    Write-Host "SHA-256 verified: $ActualHash"

    $ExtractDir = Join-Path $TmpDir "ext"
    Expand-Archive -Path $ZipPath -DestinationPath $ExtractDir -Force
    $ExeFile = Get-ChildItem -Path $ExtractDir -Filter "*.exe" -Recurse | Select-Object -First 1
    if (-not $ExeFile) { throw "No .exe found inside $ZipName" }

    $TargetExe = Join-Path $VendorBin "restic.exe"
    Copy-Item -Path $ExeFile.FullName -Destination $TargetExe -Force
    Write-Host "Installed: $TargetExe"

    if (Test-Path $BuildDir) {
        $BuildExe = Join-Path $BuildDir "restic.exe"
        Copy-Item -Path $TargetExe -Destination $BuildExe -Force
        Write-Host "Copied to: $BuildExe"
    }

    & $TargetExe version
} finally {
    Remove-Item -Path $TmpDir -Recurse -Force -ErrorAction SilentlyContinue
}
