[CmdletBinding()]
param([switch]$Test,[ValidateSet('x64','arm64')][string]$Arch = 'x64',[switch]$Benchmark,[switch]$OpenALTest,
      [switch]$HostedScheduler)
$ErrorActionPreference = 'Stop'
$Arch = $Arch.ToLowerInvariant()
$nativeArm = [Runtime.InteropServices.RuntimeInformation]::OSArchitecture -eq 'Arm64'
$previousTestDir = $env:TRUONGRADAR_TEST_DIR
Push-Location $PSScriptRoot
try {
    $locator = Join-Path -Path ([Environment]::GetFolderPath('ProgramFilesX86')) -ChildPath 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (!(Test-Path -LiteralPath $locator)) {
        $locator = (Get-Command vswhere.exe -CommandType Application -ErrorAction Stop).Source
    }
    $component = if ($Arch -eq 'x64') { 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64' } else { 'Microsoft.VisualStudio.Component.VC.Tools.ARM64' }
    $vs = & $locator -latest -products '*' -requires $component -property installationPath
    if (!$vs) { throw "Install Visual Studio C++ tools for $Arch with a Windows SDK." }
    $shell = Join-Path $vs 'Common7\Tools\Launch-VsDevShell.ps1'
    $target = if ($Arch -eq 'arm64') { 'arm64' } else { 'amd64' }
    if ($nativeArm -and $Arch -eq 'arm64') {
        # Older developer shells restrict -HostArch to x86 and amd64.
        # Omitting it selects the host matching the target on native ARM64.
        & $shell -SkipAutomaticLocation -Arch arm64 -VsWherePath $locator
    } else {
        & $shell -SkipAutomaticLocation -Arch $target -HostArch amd64 -VsWherePath $locator
    }
    Write-Host "Building Windows $Arch with $((Get-Command cl.exe -CommandType Application).Source)"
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
    if ($HostedScheduler) {
        if ($env:RUNNER_ENVIRONMENT -ne 'github-hosted' -or $env:GITHUB_ACTIONS -ne 'true') {
            throw 'The scheduler diagnostic is only available on a GitHub-hosted runner.'
        }
        # This separate test harness never links into the app or the standard benchmark.
        $dir = (New-Item -ItemType Directory -Force -Path "$obj\scheduler").FullName
        $testFlags = $flags | Where-Object { $_ -notlike '/Fo*' }
        & cl.exe @testFlags /DTRUONGRADAR_BENCHMARK /DTRUONGRADAR_SCHEDULER "/Fo$dir\" tests\performance.cpp src\visual.cpp "/Fe$dir\scheduler.exe" /link /MANIFEST:EMBED /MANIFESTINPUT:assets\app.manifest @link
        if ($LASTEXITCODE) { throw 'Scheduler test build failed' }
        return
    }
    $sources = (Get-ChildItem -Path src\*.cpp).FullName
    & cl.exe @flags /MP /c @sources
    if ($LASTEXITCODE) { throw 'C++ compilation failed' }
    $objects = $sources | ForEach-Object { "$obj\$([IO.Path]::GetFileNameWithoutExtension($_)).obj" }
    & link.exe /nologo @objects "$obj\app.res" /SUBSYSTEM:WINDOWS /OUT:dist\TruongRadar.exe /MANIFEST:EMBED /MANIFESTINPUT:assets\app.manifest @link
    if ($LASTEXITCODE) { throw 'Link failed' }
    if ($Test -or $Benchmark) {
        # Use the same drawing code, with the companion positioned off-screen.
        # Keep this object out of the shipping link, including on rebuilds.
        $perfDir=Join-Path $obj 'benchmark'
        New-Item -ItemType Directory -Force -Path $perfDir | Out-Null
        $perfFlags=$flags | Where-Object { $_ -notlike '/Fo*' }
        & cl.exe @perfFlags /DTRUONGRADAR_BENCHMARK "/Fo$perfDir\" tests\performance.cpp src\visual.cpp "/Fe$perfDir\performance.exe" /link /MANIFEST:EMBED /MANIFESTINPUT:assets\app.manifest @link
        if ($LASTEXITCODE) { throw 'Performance test build failed' }
    }
    if ($Test) {
        $env:TRUONGRADAR_TEST_DIR = Join-Path $PWD "$obj\test-settings"
        New-Item -ItemType Directory -Path $env:TRUONGRADAR_TEST_DIR -Force | Out-Null
        $shared = $objects | Where-Object { $_ -notmatch '\\main\.obj$' }
        $tests = @(Get-ChildItem -Path 'tests\*_tests.cpp' -File)
        if (!$tests.Count) { throw 'No native tests found.' }
        foreach ($testFile in $tests) {
            $exe = Join-Path $obj ($testFile.BaseName + '.exe')
            $extra = @()
            if ($testFile.Name -eq 'controller_tests.cpp') { $extra = @("$obj\app.res") }
            if ($testFile.Name -eq 'spatial_tests.cpp' -and $OpenALTest) {
                if ($Arch -ne 'x64') { throw 'The pinned OpenAL Soft SDK targets x64.' }
                # This dependency is confined to its own test executable.
                # Never install a driver or include the DLL in dist.
                $dir = (New-Item -ItemType Directory -Force -Path "$obj\spatial").FullName
                $archive = Join-Path $dir 'openal-soft-1.25.2-bin.zip'
                $url = 'https://github.com/kcat/openal-soft/releases/download/1.25.2/openal-soft-1.25.2-bin.zip'
                Invoke-WebRequest -Uri $url -OutFile $archive -MaximumRetryCount 2
                if ((Get-FileHash -LiteralPath $archive).Hash -ne '67a0c4b800bd860c93c04f38caf8cbe4875f9c84700ac430efc451f70e265434') {
                    throw 'OpenAL Soft archive SHA-256 mismatch.'
                }
                Expand-Archive -LiteralPath $archive -DestinationPath $dir -Force
                $sdk = Join-Path $dir 'openal-soft-1.25.2-bin'
                Copy-Item -LiteralPath "$sdk\bin\Win64\soft_oal.dll" -Destination "$dir\OpenAL32.dll" -Force
                $exe = Join-Path $dir 'spatial_tests.exe'
                $extra = @('/DTRUONGRADAR_OPENAL',"/I$sdk\include","$sdk\libs\Win64\OpenAL32.lib")
            }
            & cl.exe @flags @extra $testFile.FullName @shared "/Fe$exe" /link /MANIFEST:EMBED /MANIFESTINPUT:assets\app.manifest @link
            if ($LASTEXITCODE) { throw "Build failed for $exe" }
            # A modal Windows error or blocked message loop should identify
            # the failing suite without exhausting the entire build timeout.
            $info = [Diagnostics.ProcessStartInfo]::new((Resolve-Path -LiteralPath $exe).Path)
            $info.UseShellExecute = $false
            $info.WorkingDirectory = $PSScriptRoot
            $process = [Diagnostics.Process]::Start($info)
            try {
                if (!$process.WaitForExit(90000)) {
                    $process.Kill($true)
                    $process.WaitForExit()
                    throw "Test timed out after 90 seconds for $exe"
                }
                if ($process.ExitCode) { throw "Test failed for $exe ($($process.ExitCode))" }
            } finally {
                $process.Dispose()
            }
        }
        $process = Start-Process -FilePath (Join-Path $PSScriptRoot 'dist\TruongRadar.exe') -ArgumentList '--smoke-test' -PassThru -WindowStyle Hidden
        if (!$process.WaitForExit(30000)) { $process.Kill(); throw 'Smoke test timed out' }
        if ($process.ExitCode) { throw "Application smoke test failed ($($process.ExitCode))" }
        Write-Output 'Application smoke test passed.'
    }
    if ($Test -and $env:RUNNER_ENVIRONMENT -eq 'github-hosted') {
        & cl.exe @flags tests\packaged_ui.cpp "/Fe$obj\packaged_ui.exe" /link /MANIFEST:EMBED /MANIFESTINPUT:assets\app.manifest @link
        if ($LASTEXITCODE) { throw 'Packaged UI test build failed' }
    }
    if ($Benchmark) {
        & "$perfDir\performance.exe" 30 60 0 1
        if ($LASTEXITCODE) { throw 'Performance test failed' }
    }
} finally {
    $env:TRUONGRADAR_TEST_DIR = $previousTestDir
    Pop-Location
}
