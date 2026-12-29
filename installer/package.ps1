#Requires -Version 7.2
[CmdletBinding()]
param([ValidateSet('x64','arm64')][string]$Arch = 'x64')

$ErrorActionPreference = 'Stop'
$Arch = $Arch.ToLowerInvariant()
$root = Split-Path -Parent $PSScriptRoot
$dist = Join-Path $root 'dist'
$app = Join-Path $dist 'TruongRadar.exe'
$license = Join-Path $root 'LICENSE'
$pe = [System.Reflection.PortableExecutable.PEReader]::new([IO.File]::OpenRead($app))
try {
    $machine = if ($Arch -eq 'arm64') { 'Arm64' } else { 'Amd64' }
    if ($pe.PEHeaders.CoffHeader.Machine -ne $machine) {
        throw "The binary is not $Arch. Build with build.ps1 -Arch $Arch first."
    }
} finally {
    $pe.Dispose()
}
$info = (Get-Item -LiteralPath $app).VersionInfo
$version = '{0}.{1}.{2}' -f $info.FileMajorPart, $info.FileMinorPart, $info.FileBuildPart
if ($version -eq '0.0.0' -or $info.FilePrivatePart -ne 0) {
    throw 'Expected a versioned TruongRadar.exe (major.minor.patch.0). Run build.ps1 before packaging.'
}
$product = $info.ProductVersion
if ($info.FileVersion -cne $version -or $product -cnotmatch ('^' + [regex]::Escape($version) + '(?:-rc\.[1-9][0-9]*)?\z')) {
    throw "Expected file version $version and matching product version with an optional -rc.N suffix."
}

function New-X64Installer {
    # The official Inno Setup release supports /PORTABLE=1. Verify its pinned
    # download on every build and extract privately, without installing the IDE.
    $cache = (New-Item -ItemType Directory -Path (Join-Path $root 'build/packaging') -Force).FullName
    $archive = Join-Path $cache 'innosetup-6.7.4.exe'
    $url = 'https://github.com/jrsoftware/issrc/releases/download/is-6_7_4/innosetup-6.7.4.exe'
    $expected = 'a549929319f9120716677c685535ca4671e4b937b5fdc87e2585f32d8eb30e8c'
    if (!(Test-Path -LiteralPath $archive) -or (Get-FileHash -LiteralPath $archive).Hash -ne $expected) {
        Invoke-WebRequest -Uri $url -OutFile $archive -MaximumRetryCount 2
    }
    if ((Get-FileHash -LiteralPath $archive).Hash -ne $expected) {
        throw 'Inno Setup SHA-256 mismatch. Refusing to execute this download.'
    }

    $compilerDir = Join-Path $cache ('inno-' + [guid]::NewGuid().ToString('N'))
    try {
        $arguments = @('/PORTABLE=1', '/CURRENTUSER', '/SP-', '/VERYSILENT', '/SUPPRESSMSGBOXES',
                       '/NORESTART', '/NOCLOSEAPPLICATIONS', '/NOTASKS', ('/DIR="{0}"' -f $compilerDir))
        $process = Start-Process -FilePath $archive -ArgumentList $arguments -WindowStyle Hidden -Wait -PassThru
        if ($process.ExitCode -ne 0) { throw "Inno Setup extraction failed with code $($process.ExitCode)." }
        & (Join-Path $compilerDir 'ISCC.exe') /Q "/DAppVersion=$version" "/DProductVersion=$product" (Join-Path $PSScriptRoot 'TruongRadar.iss')
        if ($LASTEXITCODE -ne 0) { throw "ISCC failed with code $LASTEXITCODE." }
    } finally {
        if (Test-Path -LiteralPath $compilerDir) {
            $cleanup = Get-Item -LiteralPath $compilerDir
            if ($cleanup.Parent.FullName -eq $cache -and $cleanup.Name -match '^inno-[a-f0-9]{32}$' -and !$cleanup.LinkType) {
                Remove-Item -LiteralPath $cleanup.FullName -Recurse -Force
            }
        }
    }
}

$zip = "TruongRadar-Windows-$Arch.zip"
$packages = @($zip)
if ($Arch -eq 'x64') {
    New-X64Installer
    $packages = @('TruongRadar-Windows-Setup.exe', $zip)
}
Compress-Archive -LiteralPath $app, $license -DestinationPath (Join-Path $dist $zip) -Force
$sums = foreach ($file in $packages) {
    $hash = (Get-FileHash -LiteralPath (Join-Path $dist $file) -Algorithm SHA256).Hash.ToLowerInvariant()
    "$hash  $file"
}
Set-Content -LiteralPath (Join-Path $dist 'SHA256SUMS') -Value (($sums -join [char]10) + [char]10) -Encoding ascii -NoNewline
Write-Host "Packaged TruongRadar $product for Windows $Arch"
$sums
