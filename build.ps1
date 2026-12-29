[CmdletBinding()]
param([switch]$Test,[ValidateSet('x64','arm64')][string]$Arch = 'x64')
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    $locator = Join-Path -Path ([Environment]::GetFolderPath('ProgramFilesX86')) -ChildPath 'Microsoft Visual Studio\Installer\vswhere.exe'
    $component = if ($Arch -eq 'x64') { 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64' } else { 'Microsoft.VisualStudio.Component.VC.Tools.ARM64' }
    $vs = & $locator -latest -products '*' -requires $component -property installationPath
    if (!$vs) { throw "Install Visual Studio C++ tools for $Arch with a Windows SDK." }
    & (Join-Path $vs 'Common7\Tools\Launch-VsDevShell.ps1') -SkipAutomaticLocation -Arch $(if ($Arch -eq "x64") { "amd64" } else { "arm64" }) -HostArch amd64
    $obj = "build\$Arch"
    # Avoid inherited compiler options from previously configured toolchains.
    $env:CL = $null
    $env:_CL_ = $null
    $env:LINK = $null
    New-Item -ItemType Directory -Force -Path $obj,dist | Out-Null
    $flags = @('/nologo','/std:c++20','/permissive-','/EHsc','/O2','/utf-8','/W4','/DUNICODE','/D_UNICODE','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN','/MT','/Isrc','/guard:cf','/sdl','/Zc:__cplusplus',"/Fo$obj\")
    $link = @('/guard:cf','/DYNAMICBASE','/NXCOMPAT','/OPT:REF','/OPT:ICF','/INCREMENTAL:NO','user32.lib','gdi32.lib','shell32.lib','ole32.lib','uuid.lib','advapi32.lib','windowsapp.lib')
    & rc.exe /nologo "/fo$obj\app.res" assets\app.rc
    if ($LASTEXITCODE) { throw 'Resource compiler failed' }
    $sources = (Get-ChildItem -Path src\*.cpp).FullName
    & cl.exe @flags /MP /c @sources
    if ($LASTEXITCODE) { throw 'C++ compilation failed' }
    $objects = $sources | ForEach-Object { "$obj\$([IO.Path]::GetFileNameWithoutExtension($_)).obj" }
    & link.exe /nologo @objects "$obj\app.res" /SUBSYSTEM:WINDOWS /OUT:dist\TruongRadar.exe /MANIFEST:EMBED /MANIFESTINPUT:assets\app.manifest @link
    if ($LASTEXITCODE) { throw 'Link failed' }
    if ($Test) {
        $env:TRUONGRADAR_TEST_DIR = Join-Path $PWD "$obj\test-settings"
        New-Item -ItemType Directory -Path $env:TRUONGRADAR_TEST_DIR -Force | Out-Null
        $shared = $objects | Where-Object { $_ -notmatch '\\main\.obj$' }
        foreach ($testFile in Get-ChildItem -Path 'tests\*_tests.cpp') {
            $exe = Join-Path $obj ($testFile.BaseName + '.exe')
            & cl.exe @flags $testFile.FullName @shared "/Fe$exe" /link /MANIFEST:EMBED /MANIFESTINPUT:assets\app.manifest @link
            if ($LASTEXITCODE) { throw "Build failed for $exe" }
            & $exe
            if ($LASTEXITCODE) { throw "Test failed for $exe" }
        }
        $process = Start-Process -FilePath 'dist\TruongRadar.exe' -ArgumentList '--smoke-test' -PassThru -WindowStyle Hidden
        if (!$process.WaitForExit(30000)) { $process.Kill(); throw 'Smoke test timed out' }
        if ($process.ExitCode) { throw "Application smoke test failed ($($process.ExitCode))" }
        Write-Output 'Application smoke test passed.'
    }
} finally {
    Pop-Location
}
