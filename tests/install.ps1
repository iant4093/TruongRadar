#Requires -Version 7.2
# Run after installer/package.ps1. Both architectures test the extracted ZIP.
# x64 also performs an isolated install, repair and uninstall.
[CmdletBinding()]
param([ValidateSet('x64','arm64')][string]$Arch = 'x64')

$ErrorActionPreference = 'Stop'
$Arch = $Arch.ToLowerInvariant()
$root = Split-Path -Parent $PSScriptRoot
$dist = Join-Path $root 'dist'
$setup = Join-Path $dist 'TruongRadar-Windows-Setup.exe'
$zip = Join-Path $dist "TruongRadar-Windows-$Arch.zip"
$packages = if ($Arch -eq 'x64') { @($setup, $zip) } else { @($zip) }
$sums = Get-Content -LiteralPath (Join-Path $dist 'SHA256SUMS')
foreach ($package in $packages) {
    $digest = (Get-FileHash -LiteralPath $package).Hash.ToLowerInvariant()
    if ($sums -cnotcontains "$digest  $(Split-Path $package -Leaf)") {
        throw "Missing or invalid checksum for $package"
    }
}

function Invoke-SetupProcess([string]$File, [string[]]$Options) {
    $process = Start-Process -FilePath $File -ArgumentList $Options -WindowStyle Hidden -Wait -PassThru
    if ($process.ExitCode -ne 0) { throw "$File exited with code $($process.ExitCode)." }
}

function Test-Payload([string]$Directory) {
    $files = @((Join-Path $dist 'TruongRadar.exe'), (Join-Path $root 'LICENSE'))
    foreach ($file in $files) {
        $copy = Join-Path $Directory (Split-Path $file -Leaf)
        if ((Get-FileHash -LiteralPath $file).Hash -ne (Get-FileHash -LiteralPath $copy).Hash) {
            throw "Payload differs from the original at $copy"
        }
    }
    $app = Join-Path $Directory 'TruongRadar.exe'
    $process = Start-Process -FilePath $app -WorkingDirectory $Directory -ArgumentList '--smoke-test' -WindowStyle Hidden -PassThru
    if (!$process.WaitForExit(30000)) {
        $process.Kill()
        $process.WaitForExit()
        throw "Startup test timed out for $app"
    }
    if ($process.ExitCode -ne 0) { throw "$app failed its startup test with code $($process.ExitCode)." }
}

$build = (Get-Item -LiteralPath (Join-Path $root 'build')).FullName
$sandbox = (New-Item -ItemType Directory -Path (Join-Path $build ('install-' + [guid]::NewGuid().ToString('N')))).FullName
$install = Join-Path $sandbox 'Test Install'
$portable = Join-Path $sandbox 'Extracted ZIP'
$uninstaller = Join-Path $install 'unins000.exe'
$previousTestDir = $env:TRUONGRADAR_TEST_DIR
$silent = @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART')
$options = $silent + @('/SP-', '/NOCLOSEAPPLICATIONS', '/NOTASKS', '/UNREGISTERED=1', ('/DIR="{0}"' -f $install))
try {
    $env:TRUONGRADAR_TEST_DIR = (New-Item -ItemType Directory -Path (Join-Path $sandbox 'data')).FullName
    Expand-Archive -LiteralPath $zip -DestinationPath $portable
    Test-Payload $portable
    if ($Arch -eq 'arm64') {
        Write-Host 'Verified ARM64 checksum, ZIP contents and startup.'
        return
    }
    try {
        Invoke-SetupProcess $setup $options
        Test-Payload $install
        Remove-Item -LiteralPath (Join-Path $install 'LICENSE')
        Invoke-SetupProcess $setup $options
        Test-Payload $install
        if (!(Test-Path -LiteralPath $uninstaller -PathType Leaf)) { throw 'Missing uninstaller.' }
    } finally {
        if (Test-Path -LiteralPath $uninstaller -PathType Leaf) {
            Invoke-SetupProcess $uninstaller $silent
        }
    }
    if (Test-Path -LiteralPath $install) { throw 'Uninstall left files behind.' }
    Write-Host 'Verified checksums, ZIP startup, isolated install, startup, repair and removal.'
} finally {
    $env:TRUONGRADAR_TEST_DIR = $previousTestDir
    $cleanup = Get-Item -LiteralPath $sandbox
    if ($cleanup.Parent.FullName -eq $build -and $cleanup.Name -match '^install-[a-f0-9]{32}$' -and !$cleanup.LinkType) {
        Remove-Item -LiteralPath $cleanup.FullName -Recurse -Force
    }
}
