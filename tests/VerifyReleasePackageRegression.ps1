[CmdletBinding()]
param(
    [Parameter(Mandatory)][string] $ArchivePath,
    [Parameter(Mandatory)][string] $ExpectedExecutable,
    [Parameter(Mandatory)][string] $ExpectedCorrespondingSourceArchive,
    [Parameter(Mandatory)][string] $Version,
    [Parameter(Mandatory)][string] $OutputDirectory,
    [string] $BuildManifestPath = '',
    # Requires the local versioned dist tree and pinned JUCE licence inputs.
    [switch] $TestPackageEntryPoint
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$archiveFile = (Resolve-Path -LiteralPath $ArchivePath).Path
$expectedExe = (Resolve-Path -LiteralPath $ExpectedExecutable).Path
$expectedSource = (Resolve-Path -LiteralPath $ExpectedCorrespondingSourceArchive).Path
$output = [IO.Path]::GetFullPath($OutputDirectory)
if (Test-Path -LiteralPath $output) { throw 'Regression output directory must be new.' }
New-Item -ItemType Directory -Path $output | Out-Null
$verifier = Join-Path $PSScriptRoot 'VerifyReleasePackage.ps1'
$utf8 = [Text.UTF8Encoding]::new($false)
$coreVersion = ($Version -split '-', 2)[0]

function Find-Entry($zip, [string] $name) {
    @($zip.Entries | Where-Object { $_.FullName.Replace('\', '/') -ceq $name }) | Select-Object -First 1
}
function Write-Entry($zip, [string] $name, [byte[]] $contents) {
    $old = Find-Entry $zip $name
    if ($null -ne $old) { $old.Delete() }
    $entry = $zip.CreateEntry($name)
    $stream = $entry.Open()
    try { $stream.Write($contents, 0, $contents.Length) } finally { $stream.Dispose() }
}
function Read-Entry($entry) {
    $memory = [IO.MemoryStream]::new()
    $stream = $entry.Open()
    try { $stream.CopyTo($memory); return ,$memory.ToArray() }
    finally { $stream.Dispose(); $memory.Dispose() }
}
function Repair-Manifest($zip) {
    $lines = @()
    foreach ($entry in @($zip.Entries)) {
        $name = $entry.FullName.Replace('\', '/')
        if ($name.EndsWith('/') -or $name -ceq 'SHA256SUMS.txt') { continue }
        $stream = $entry.Open(); $sha = [Security.Cryptography.SHA256]::Create()
        try { $hash = -join ($sha.ComputeHash($stream) | ForEach-Object { $_.ToString('x2') }) }
        finally { $stream.Dispose(); $sha.Dispose() }
        $lines += "$hash  $name"
    }
    Write-Entry $zip 'SHA256SUMS.txt' $utf8.GetBytes(($lines -join "`n") + "`n")
}
function Change-Source($zip, [scriptblock] $mutate) {
    $memory = [IO.MemoryStream]::new()
    $bytes = Read-Entry (Find-Entry $zip 'source/application-source.zip')
    $memory.Write($bytes, 0, $bytes.Length); $memory.Position = 0
    $inner = [IO.Compression.ZipArchive]::new($memory, [IO.Compression.ZipArchiveMode]::Update, $true)
    try { & $mutate $inner } finally { $inner.Dispose() }
    try { Write-Entry $zip 'source/application-source.zip' $memory.ToArray() }
    finally { $memory.Dispose() }
}
function Assert-Rejected([string] $name, [scriptblock] $mutate, [string] $message,
        [switch] $SelectMutatedSource) {
    $case = Join-Path $output $name
    New-Item -ItemType Directory -Path $case | Out-Null
    $copy = Join-Path $case ([IO.Path]::GetFileName($archiveFile))
    Copy-Item -LiteralPath $archiveFile -Destination $copy
    $zip = [IO.Compression.ZipFile]::Open($copy, [IO.Compression.ZipArchiveMode]::Update)
    $sourceForCase = $expectedSource
    try {
        & $mutate $zip
        Repair-Manifest $zip
        if ($SelectMutatedSource) {
            # Reproduce selecting the wrong same-version source as the expected
            # archive itself. Comparing only with that ZIP must not accept it.
            $sourceForCase = Join-Path $case 'selected-source.zip'
            [IO.File]::WriteAllBytes($sourceForCase, (Read-Entry (Find-Entry $zip 'source/application-source.zip')))
        }
    }
    finally { $zip.Dispose() }
    # Recompute the outer checksum as well, so rejection exercises the intended
    # content/source gate rather than failing at the outer integrity precheck.
    $outerHash = (Get-FileHash -LiteralPath $copy -Algorithm SHA256).Hash.ToLowerInvariant()
    [IO.File]::WriteAllText($copy + '.sha256', "$outerHash  $([IO.Path]::GetFileName($copy))`n", $utf8)
    $failure = ''
    try {
        & $verifier -ArchivePath $copy -ExpectedExecutable $expectedExe -Language en -Version $Version `
            -ExpectedCorrespondingSourceArchive $sourceForCase -BuildManifestPath $BuildManifestPath
    }
    catch { $failure = $_.Exception.Message }
    if ($failure -notmatch $message) { throw "Negative case '$name' was not rejected as expected: $failure" }
    Write-Output "PASS $name : $failure"
}

& $verifier -ArchivePath $archiveFile -ExpectedExecutable $expectedExe -Language en -Version $Version `
    -ExpectedCorrespondingSourceArchive $expectedSource -BuildManifestPath $BuildManifestPath
Assert-Rejected 'missing-agpl' { param($z) (Find-Entry $z 'licenses/AGPL-3.0.txt').Delete() } 'Required package file is missing'
Assert-Rejected 'missing-source' { param($z) (Find-Entry $z 'source/application-source.zip').Delete() } 'Required package file is missing'
Assert-Rejected 'changed-executable' { param($z) Write-Entry $z 'Mic FX Bridge.exe' $utf8.GetBytes('changed executable') } 'Packaged executable does not match'
Assert-Rejected 'source-traversal' {
    param($z)
    Change-Source $z { param($s) Write-Entry $s '../escaped.cpp' $utf8.GetBytes('unsafe') }
} 'Non-canonical archive path'
Assert-Rejected 'source-wrong-version' {
    param($z)
    Change-Source $z {
        param($s)
        $text = $utf8.GetString((Read-Entry (Find-Entry $s 'CMakeLists.txt')))
        $projectLine = "project(MicVstBridge VERSION $coreVersion LANGUAGES CXX)"
        if (-not $text.Contains($projectLine)) { throw 'Version mutation fixture did not find the numeric project version.' }
        $text = $text.Replace($projectLine, 'project(MicVstBridge VERSION 99.0.0 LANGUAGES CXX)')
        Write-Entry $s 'CMakeLists.txt' $utf8.GetBytes($text)
    }
} 'Application source version does not match'
Assert-Rejected 'source-changed-bytes' {
    param($z)
    Change-Source $z {
        param($s)
        $text = $utf8.GetString((Read-Entry (Find-Entry $s 'src/MainComponent.cpp')))
        Write-Entry $s 'src/MainComponent.cpp' $utf8.GetBytes($text + "`n// Changed after review.`n")
    }
} 'Application source differs from executable build input'
Assert-Rejected 'wrong-source-selected' {
    param($z)
    Change-Source $z {
        param($s)
        $text = $utf8.GetString((Read-Entry (Find-Entry $s 'src/MainComponent.cpp')))
        $original = 'presetModified = engine.getPluginChangeRevision() != capturedRevision;'
        if (-not $text.Contains($original)) { throw 'Behavior mutation fixture did not find the save revision assignment.' }
        $text = $text.Replace($original, 'presetModified = false;')
        Write-Entry $s 'src/MainComponent.cpp' $utf8.GetBytes($text)
    }
} 'Application source differs from executable build input' -SelectMutatedSource
Assert-Rejected 'missing-build-input-selected' {
    param($z)
    Change-Source $z { param($s) (Find-Entry $s 'src/EndpointGain.h').Delete() }
} 'Built application source is missing' -SelectMutatedSource
Assert-Rejected 'extra-build-input-selected' {
    param($z)
    Change-Source $z { param($s) Write-Entry $s 'src/Unrecorded.cpp' $utf8.GetBytes('// unrecorded source') }
} 'Application source contains an unrecorded build input' -SelectMutatedSource
Assert-Rejected 'changed-build-script-selected' {
    param($z)
    Change-Source $z {
        param($s)
        $text = $utf8.GetString((Read-Entry (Find-Entry $s 'scripts/build.ps1')))
        Write-Entry $s 'scripts/build.ps1' $utf8.GetBytes($text + "`n# unrecorded build change`n")
    }
} 'Application source differs from executable build input' -SelectMutatedSource
Assert-Rejected 'release-tool-archive-mismatch' {
    param($z)
    Change-Source $z {
        param($s)
        $text = $utf8.GetString((Read-Entry (Find-Entry $s 'scripts/package-release.ps1')))
        Write-Entry $s 'scripts/package-release.ps1' $utf8.GetBytes($text + "`n# release-only change`n")
    }
} 'Packaged application source ZIP does not match'

function Assert-ManifestRejected([string] $name, [scriptblock] $mutate, [string] $message) {
    $manifestFile = $BuildManifestPath
    if ([string]::IsNullOrWhiteSpace($manifestFile)) {
        $manifestFile = Join-Path (Split-Path -Parent (Split-Path -Parent $expectedExe)) 'build-manifest.json'
    }
    $manifest = Get-Content -LiteralPath $manifestFile -Raw | ConvertFrom-Json
    & $mutate $manifest
    $caseManifest = Join-Path $output "$name.json"
    [IO.File]::WriteAllText($caseManifest, ($manifest | ConvertTo-Json -Depth 12), $utf8)
    $failure = ''
    try {
        & $verifier -ArchivePath $archiveFile -ExpectedExecutable $expectedExe -Language en -Version $Version `
            -ExpectedCorrespondingSourceArchive $expectedSource -BuildManifestPath $caseManifest
    }
    catch { $failure = $_.Exception.Message }
    if ($failure -notmatch $message) { throw "Manifest case '$name' was not rejected as expected: $failure" }
    Write-Output "PASS $name : $failure"
}
Assert-ManifestRejected 'manifest-wrong-executable' {
    param($m) $m.editions[0].sha256 = '0' * 64
} 'Trusted build manifest does not match the expected executable'
Assert-ManifestRejected 'manifest-missing-input' {
    param($m) $m.sourceInputs = @($m.sourceInputs | Where-Object path -ne 'src/MainComponent.cpp')
} 'Trusted build input is missing'

$failure = ''
try {
    & $verifier -ArchivePath $archiveFile -ExpectedExecutable $expectedExe -Language en -Version $Version `
        -ExpectedCorrespondingSourceArchive $expectedSource -BuildManifestPath (Join-Path $output 'missing-manifest.json')
}
catch { $failure = $_.Exception.Message }
if ($failure -notmatch 'Trusted executable build manifest is required') {
    throw "Missing manifest was not rejected: $failure"
}
Write-Output "PASS manifest-missing : $failure"

if ($TestPackageEntryPoint) {
    # Exercise the real release entry point, including refusal to publish a ZIP.
    $packageScript = Join-Path (Split-Path -Parent $PSScriptRoot) 'scripts/package-release.ps1'
    $rejectedOutput = Join-Path $output 'package-entry-point'
    $failure = ''
    try {
        & $packageScript -Version "$coreVersion-provenance.1" -OutputDirectory $rejectedOutput `
            -CorrespondingSourceArchive (Join-Path $output 'wrong-source-selected/selected-source.zip')
    }
    catch { $failure = $_.Exception.Message }
    if ($failure -notmatch 'Application source differs from executable build input' -or
        @(Get-ChildItem -LiteralPath $rejectedOutput -Filter '*.zip' -File -ErrorAction SilentlyContinue).Count -ne 0) {
        throw "Real package entry point did not reject wrong source before publication: $failure"
    }
    Write-Output "PASS package-entry-point : $failure (no archive published)"
}
Write-Output 'Package regression PASS: valid archive, 11 rejected mutations and 3 rejected manifest inputs.'
