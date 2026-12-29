#requires -Version 7.2
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^(v[0-9]+\.[0-9]+\.[0-9]+|ci-[a-f0-9]{8})$')][string]$Tag,
    [string]$BuildDir = 'build',
    [string]$OutputDir = 'dist'
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = (Resolve-Path "$PSScriptRoot/..").Path
$dll = (Resolve-Path -LiteralPath (Join-Path $BuildDir 'WinPixEventRuntime.dll')).Path
$version = [regex]::Match([IO.File]::ReadAllText("$root/CMakeLists.txt"), 'project\(dirttown_fast_load VERSION (\d+\.\d+\.\d+) ').Groups[1].Value
if (!$version -or ($Tag.StartsWith('v') -and $Tag -cne "v$version")) { throw 'Release tag does not match the project version' }
if (![Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($dll)).Contains("Dirt Town: Fast Load v$version starting")) {
    throw 'Refusing to package a stale or unrelated DLL'
}
if ($Tag.StartsWith('v')) {
    $notes = [IO.File]::ReadAllText("$root/docs/RELEASE_$version.md")
    if (!$notes.Contains("DirtTownFastLoad-$Tag-win64.zip")) { throw 'Missing or stale release notes' }
}
$files = [ordered]@{
    'WinPixEventRuntime.dll' = $dll
    'LICENSE' = "$root/LICENSE"
    'README.md' = "$root/README.md"
    'MinHook.LICENSE.txt' = "$root/third_party/minhook/LICENSE.txt"
    'xxHash.LICENSE.txt' = "$root/third_party/xxhash/LICENSE"
}
$out = [IO.Directory]::CreateDirectory([IO.Path]::GetFullPath($OutputDir, $PWD.Path)).FullName
$name = "DirtTownFastLoad-$Tag-win64.zip"
$zipPath = Join-Path $out $name
$sumPath = Join-Path $out 'SHA256SUMS.txt'
if ((Test-Path -LiteralPath $zipPath) -or (Test-Path -LiteralPath $sumPath)) { throw 'Use an empty output directory' }
# A fixed order and timestamp make repeat runs on the same inputs comparable.
$archive = [IO.Compression.ZipFile]::Open($zipPath, 'Create')
try {
    foreach ($entry in $files.GetEnumerator()) {
        $file = $archive.CreateEntry($entry.Key, [IO.Compression.CompressionLevel]::Optimal)
        $file.LastWriteTime = [datetimeoffset]::new(2026, 1, 1, 0, 0, 0, [timespan]::Zero)
        $stream = $file.Open()
        try {
            $inputFile = [IO.File]::OpenRead($entry.Value)
            try { $inputFile.CopyTo($stream) } finally { $inputFile.Dispose() }
        } finally { $stream.Dispose() }
    }
} finally { $archive.Dispose() }
$archive = [IO.Compression.ZipFile]::OpenRead($zipPath)
try {
    if (($archive.Entries.FullName -join '|') -cne ($files.Keys -join '|')) { throw 'Unexpected ZIP layout' }
    foreach ($entry in $archive.Entries) {
        $stream = $entry.Open()
        try { $actual = (Get-FileHash -Algorithm SHA256 -InputStream $stream).Hash }
        finally { $stream.Dispose() }
        if (!$entry.Length -or $actual -ne (Get-FileHash -Algorithm SHA256 -LiteralPath $files[$entry.FullName]).Hash) {
            throw "ZIP verification failed for $($entry.FullName)"
        }
    }
} finally { $archive.Dispose() }
$dllHash = (Get-FileHash -LiteralPath $dll -Algorithm SHA256).Hash
$zipHash = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash
[IO.File]::WriteAllText($sumPath, "$dllHash  WinPixEventRuntime.dll`n$zipHash  $name`n")
Write-Output "Verified $name ($($files.Count) files) SHA-256 $zipHash"
