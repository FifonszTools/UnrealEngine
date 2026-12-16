# IoStoreDependencyViewer publish guard: refuse a binary that cannot read this branch's containers.
#
# The viewer reads only TOC versions up to the EIoStoreTocVersion::Latest it was compiled with. A copy built
# from older source than the branch it is published from ships unable to read that branch's builds, and
# reports the rejected containers only in its log. PackageForDistribution.ps1 runs this before packaging;
# it can also be run on its own:
#   powershell -ExecutionPolicy Bypass -File CheckTocVersion.ps1 [-ExePath <IoStoreDependencyViewer.exe>]
# Exit 0: the binary reads this branch's TOC version. Exit 1: it does not, or either version could not be read.

param(
    [string]$ExePath,
    [int]$TimeoutSeconds = 120
)

$ErrorActionPreference = "Stop"

$EngineRoot = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
if (-not $ExePath) {
    $ExePath = Join-Path $EngineRoot "Binaries\Win64\IoStoreDependencyViewer.exe"
}
$TocHeaderPath = Join-Path $EngineRoot "Source\Runtime\Core\Internal\IO\IoStore.h"

function Fail([string]$Message) {
    Write-Host "TOC VERSION CHECK FAILED: $Message" -ForegroundColor Red
    exit 1
}

# The branch's TOC version: EIoStoreTocVersion::Latest, the version this branch's tools write containers with.
function Get-BranchTocVersion([string]$HeaderPath) {
    if (-not (Test-Path $HeaderPath)) { Fail "cannot find $HeaderPath to read this branch's TOC version." }
    $Text = Get-Content -Raw $HeaderPath
    $Match = [regex]::Match($Text, 'enum\s+class\s+EIoStoreTocVersion\s*:\s*uint8\s*\{(?<body>[^}]*)\}')
    if (-not $Match.Success) { Fail "cannot find enum class EIoStoreTocVersion in $HeaderPath." }
    $Body = [regex]::Replace($Match.Groups['body'].Value, '//[^\r\n]*|/\*.*?\*/', '', 'Singleline')
    $Value = -1
    $Values = @{}
    foreach ($Entry in ($Body -split ',')) {
        $Entry = $Entry.Trim()
        if (-not $Entry) { continue }
        if ($Entry -match '^(\w+)$') {
            $Value++
        } elseif ($Entry -match '^(\w+)\s*=\s*(\d+)$') {
            $Value = [int]$Matches[2]
        } elseif ($Entry -match '^Latest\s*=\s*LatestPlusOne\s*-\s*1$') {
            continue
        } else {
            Fail "cannot parse EIoStoreTocVersion entry '$Entry' in $HeaderPath; update this script."
        }
        $Values[$Matches[1]] = $Value
    }
    if (-not $Values.ContainsKey('LatestPlusOne')) { Fail "EIoStoreTocVersion has no LatestPlusOne in $HeaderPath; update this script." }
    return $Values['LatestPlusOne'] - 1
}

# The binary's TOC version: the ceiling it states on startup ("Supports TOC versions <min>-<max>"). -help prints
# that line and exits without opening a window. A binary that predates the line cannot show it can read this
# branch, so it fails too.
function Get-ToolTocVersion([string]$Exe) {
    if (-not (Test-Path $Exe)) { Fail "IoStoreDependencyViewer.exe not found at $Exe." }
    $OutFile = [IO.Path]::GetTempFileName()
    try {
        $Process = Start-Process -FilePath $Exe -ArgumentList '-help', '-stdout', '-unattended' -RedirectStandardOutput $OutFile `
            -WorkingDirectory (Split-Path -Parent $Exe) -WindowStyle Hidden -PassThru
        if (-not $Process.WaitForExit($TimeoutSeconds * 1000)) {
            Stop-Process -Id $Process.Id -Force -ErrorAction SilentlyContinue
            Fail "$Exe -help did not exit within $TimeoutSeconds s."
        }
        $Output = Get-Content -Raw $OutFile
    } finally {
        Remove-Item $OutFile -Force -ErrorAction SilentlyContinue
    }
    $Match = [regex]::Match("$Output", 'Supports TOC versions (\d+)-(\d+)')
    if (-not $Match.Success) {
        Fail "$Exe does not state its supported TOC versions (no 'Supports TOC versions' line from -help). Rebuild it from this branch."
    }
    return [int]$Match.Groups[2].Value
}

$BranchVersion = Get-BranchTocVersion $TocHeaderPath
$ToolVersion = Get-ToolTocVersion $ExePath

Write-Host "TOC version: binary reads up to $ToolVersion, this branch writes $BranchVersion" -ForegroundColor Cyan
Write-Host "  Binary: $ExePath"
Write-Host "  Branch: $TocHeaderPath (EIoStoreTocVersion::Latest)"

if ($ToolVersion -lt $BranchVersion) {
    Fail ("the binary reads TOC versions up to $ToolVersion, but this branch writes containers at version $BranchVersion. " +
        "It would reject every container of this branch's builds. Rebuild it from this branch " +
        "(Build.bat IoStoreDependencyViewer Win64 Development) before publishing.")
}

Write-Host "TOC version check passed" -ForegroundColor Green
exit 0
