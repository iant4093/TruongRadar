#Requires -Version 7.2
# Run after installer/package.ps1. Both architectures test the extracted ZIP.
# x64 also performs an isolated install, repair and uninstall.
[CmdletBinding()]
param(
    [ValidateSet('x64','arm64')][string]$Arch = 'x64',
    [switch]$TestUpgrade
)

$ErrorActionPreference = 'Stop'
$Arch = $Arch.ToLowerInvariant()
if ($TestUpgrade -and $Arch -ne 'x64') { throw 'Only x64 has a Windows installer.' }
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
    if ($env:RUNNER_ENVIRONMENT -eq 'github-hosted') {
        $uiData = (New-Item -ItemType Directory -Path (Join-Path $sandbox 'UI fixture')).FullName
        $program = Join-Path $portable 'TruongRadar.exe'
        $test = Join-Path $build "$Arch\packaged_ui.exe"
        $ui = Start-Process -FilePath $test -ArgumentList ('"{0}" "{1}"' -f $program,$uiData) -WindowStyle Hidden -PassThru -RedirectStandardOutput "$sandbox/ui-output.txt" -RedirectStandardError "$sandbox/ui-error.txt"
        try {
            if (!$ui.WaitForExit(120000)) { $ui.Kill($true); $ui.WaitForExit(); throw 'Packaged UI timed out' }
            $ui.WaitForExit()
            Get-Content -LiteralPath "$sandbox/ui-output.txt","$sandbox/ui-error.txt"
            if ($ui.ExitCode) { throw 'Packaged UI test failed' }
        } finally { $ui.Dispose() }
    }
    if ($Arch -eq 'arm64') {
        Write-Host 'Verified ARM64 checksum, ZIP contents and startup.'
        return
    }
    $version = (Get-Item -LiteralPath (Join-Path $portable 'TruongRadar.exe')).VersionInfo.ProductVersion
    # Inno Setup pads the version resource to a fixed width with spaces.
    if (!$version -or (Get-Item -LiteralPath $setup).VersionInfo.ProductVersion.TrimEnd(' ') -cne $version) {
        throw 'Installer and app product versions differ.'
    }
    # The installer must preserve preferences and any user-owned files.
    $settings = Join-Path $env:TRUONGRADAR_TEST_DIR 'settings.json'
    Set-Content -LiteralPath $settings -Value '{"version":1,"profiles":[{"name":"Keep this profile"}]}'
    $originalSettings = (Get-FileHash -LiteralPath $settings).Hash
    $personalFile = Join-Path $install 'keep.txt'
    try {
        if ($TestUpgrade) {
            # This known release supports /UNREGISTERED. Never run an
            # arbitrary historical installer on the developer's account.
            $previous = Join-Path $sandbox 'TruongRadar-0.3.0-rc.3.exe'
            $url = 'https://github.com/iant4093/TruongRadar/releases/download/v0.3.0-rc.3/TruongRadar-Windows-Setup.exe'
            Invoke-WebRequest -Uri $url -OutFile $previous -MaximumRetryCount 2
            if ((Get-FileHash -LiteralPath $previous).Hash -ne '26a72d2213f9a4a4d5ef6a8c937541105c48bfdd5219ac466d839fe91b313fc2') {
                throw 'Previous installer SHA-256 mismatch.'
            }
            Invoke-SetupProcess $previous $options
            $old = Get-Item -LiteralPath (Join-Path $install 'TruongRadar.exe')
            if ($old.VersionInfo.ProductVersion -cne '0.3.0-rc.3') { throw 'Unexpected starting version.' }
            Set-Content -LiteralPath $personalFile -Value 'Preserve this file'
        }
        Invoke-SetupProcess $setup $options
        Test-Payload $install
        Remove-Item -LiteralPath (Join-Path $install 'LICENSE')
        Invoke-SetupProcess $setup $options
        Test-Payload $install
        if (!(Test-Path -LiteralPath $uninstaller -PathType Leaf) -or
            @(Get-ChildItem -LiteralPath $install -Filter 'unins*.exe').Count -ne 1) {
            throw 'Expected exactly one uninstaller after repair.'
        }
    } finally {
        if (Test-Path -LiteralPath $uninstaller -PathType Leaf) {
            Invoke-SetupProcess $uninstaller $silent
        }
    }
    if ((Get-FileHash -LiteralPath $settings).Hash -ne $originalSettings) { throw 'Test preferences changed.' }
    if ($TestUpgrade) {
        if ((Get-Content -LiteralPath $personalFile) -ne 'Preserve this file' -or
            @(Get-ChildItem -LiteralPath $install -Force).Count -ne 1) {
            throw 'Expected only the user-owned file after uninstall.'
        }
        Write-Host 'Verified in-place upgrade from 0.3.0-rc.3 and preservation of user files.'
    } elseif (Test-Path -LiteralPath $install) { throw 'Uninstall left files behind.' }
    Write-Host 'Verified checksums, ZIP startup, isolated install, startup, repair and removal.'
} finally {
    $env:TRUONGRADAR_TEST_DIR = $previousTestDir
    $cleanup = Get-Item -LiteralPath $sandbox
    if ($cleanup.Parent.FullName -eq $build -and $cleanup.Name -match '^install-[a-f0-9]{32}$' -and !$cleanup.LinkType) {
        Remove-Item -LiteralPath $cleanup.FullName -Recurse -Force
    }
}
