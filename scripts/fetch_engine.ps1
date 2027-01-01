param(
    [string]$Version = "0.20.0"
)

$PinnedHashes = @{
    "0.20.0" = "bba9061c3dce081701ab353ec8cb73a78be73b71a538aad560f2d1067602b7fe"
}

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$VendorBin = Join-Path $RepoRoot "vendor\bin"
$BuildDir = Join-Path $RepoRoot "build"

New-Item -ItemType Directory -Path $VendorBin -Force | Out-Null

$Headers = @{ "User-Agent" = "AoniBackup-Build" }
# A given version is downloaded from its release URL. The GitHub API, which refuses unauthenticated
# requests from shared addresses such as CI runners once they pass its rate limit, is only asked
# which version is the latest.
if ([string]::IsNullOrWhiteSpace($Version) -or $Version -eq "latest") {
    $Release = Invoke-RestMethod -Uri "https://api.github.com/repos/restic/restic/releases/latest" -Headers $Headers
    $Version = $Release.tag_name
}
$VerNum = $Version.TrimStart("v")
$ZipName = "restic_${VerNum}_windows_amd64.zip"
$ReleaseUrl = "https://github.com/restic/restic/releases/download/v$VerNum"

$TmpDir = Join-Path ([System.IO.Path]::GetTempPath()) ("aoni_fetch_engine_" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $TmpDir -Force | Out-Null

try {
    $ZipPath = Join-Path $TmpDir $ZipName
    $SumsPath = Join-Path $TmpDir "SHA256SUMS"

    Write-Host "Downloading $ZipName (v$VerNum)..."
    Invoke-WebRequest -Uri "$ReleaseUrl/$ZipName" -OutFile $ZipPath -Headers $Headers -UseBasicParsing
    Invoke-WebRequest -Uri "$ReleaseUrl/SHA256SUMS" -OutFile $SumsPath -Headers $Headers -UseBasicParsing

    $ExpectedLine = Get-Content $SumsPath | Where-Object { $_ -match ([regex]::Escape($ZipName) + "$") } | Select-Object -First 1
    if (-not $ExpectedLine) { throw "Could not find SHA-256 entry for $ZipName in SHA256SUMS" }
    $ExpectedHash = ($ExpectedLine -split '\s+')[0].ToLowerInvariant()
    $ActualHash = (Get-FileHash -Path $ZipPath -Algorithm SHA256).Hash.ToLowerInvariant()

    if ($ActualHash -ne $ExpectedHash) {
        throw "SHA-256 mismatch for $ZipName! expected=$ExpectedHash actual=$ActualHash"
    }
    if ($PinnedHashes.ContainsKey($VerNum) -and $ActualHash -ne $PinnedHashes[$VerNum].ToLowerInvariant()) {
        throw "Pinned SHA-256 mismatch for $ZipName ($VerNum)! pinned=$($PinnedHashes[$VerNum]) actual=$ActualHash"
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
