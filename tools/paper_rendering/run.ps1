# Offline launcher for an already provisioned CoronaEngine checkout on Windows.
# Does not update submodules or run the dependency/bootstrap scripts.
[CmdletBinding()]
param(
    [ValidateSet('Demo','Sky','Mob','Test','Benchmark','Evaluate','Long','Video','All')]
    [string]$Mode = 'Demo',
    [switch]$Engine,
    [switch]$UseBinary,
    [switch]$IncludeVideo,
    [switch]$IncludeLong,
    [string]$OutputDir,
    [string]$CMake,
    [ValidateRange(1,32)][int]$Jobs = 3,
    [ValidateRange(256,16777216)][int]$Samples = 262144
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$examples = Join-Path $root 'build/examples/relwithdebinfo'
$lab = Join-Path $root 'build/paper-lab'
$hostBuild = Join-Path $root 'build/paper-repro'
$build = $lab
$bin = $build
if ($Engine) {
    $build = $hostBuild
    $bin = Join-Path $build 'bin/RelWithDebInfo'
}
if (!$OutputDir) { $OutputDir = Join-Path $root 'build/paper-results' }
$OutputDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDir)
$program = Join-Path $bin 'corona_paper_demo.exe'
$ref = Join-Path $bin 'corona_sky_reference.exe'
$previous = @{}
function Set-PaperVariable([string]$Key, [string]$Value) {
    if (!$previous.ContainsKey($Key)) { $previous[$Key] = [Environment]::GetEnvironmentVariable($Key, 'Process') }
    [Environment]::SetEnvironmentVariable($Key, $Value, 'Process')
}
function Read-PaperCache([string]$Name) {
    foreach ($dir in @($examples, $build)) {
        $file = Join-Path $dir 'CMakeCache.txt'
        if (Test-Path -LiteralPath $file) {
            foreach ($line in Get-Content -LiteralPath $file) {
                if ($line -match ('^'+[regex]::Escape($Name)+':[^=]+=(.+)$')) { return $Matches[1] }
            }
        }
    }
}
function Invoke-PaperCommand([string]$File, [string[]]$Arguments) {
    & $File @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$File failed with exit code $LASTEXITCODE" }
}

Push-Location -LiteralPath $root
try {
    if (!$UseBinary) {
        $envFile = Join-Path $examples 'generators/dev_build_environment.cmake'
        if (Test-Path -LiteralPath $envFile) {
            foreach ($line in Get-Content -LiteralPath $envFile) {
                if ($line -match '^set\(ENV\{(PATH|INCLUDE|LIB|LIBPATH|VCINSTALLDIR|VCToolsInstallDir|VSINSTALLDIR)\} \[\[(.+)\]\]\)') {
                    Set-PaperVariable $Matches[1] $Matches[2]
                }
            }
        }
        if (!$CMake) { $CMake = Read-PaperCache 'CMAKE_COMMAND' }
        if (!$CMake -or !(Test-Path -LiteralPath $CMake)) { $CMake = (Get-Command cmake.exe).Source }
        $venv = Join-Path $root '.venv/Scripts'
        Set-PaperVariable 'PATH' ((Split-Path -Parent $CMake)+';'+$venv+';'+$env:PATH)
        Set-PaperVariable 'PYTHONUTF8' '1'
        $python = Join-Path $venv 'python.exe'
        if (!(Test-Path -LiteralPath $python)) { $python = (Get-Command python.exe).Source }
        $targets = @('corona_paper_demo')
        if ($Mode -eq 'All') { $targets += 'corona_sky_reference' }
        if ($Engine) {
            if (!(Test-Path -LiteralPath $envFile)) { throw "Engine mode needs a provisioned RelWithDebInfo examples build." }
            Set-PaperVariable 'CORONA_DEV_BOOTSTRAP_ACTIVE' '1'
            $basePython = Read-PaperCache 'CORONA_PYTHON'
            if (!$basePython) { $basePython = $python }
            $options = @('-S','.', '-B',$build, '-G','Ninja Multi-Config',
                         '-DCORONA_DEV_CONFIGURATION=RelWithDebInfo','-DCORONA_DEV_TARGET_FAMILY=examples',
                         "-DCORONA_PYTHON=$basePython", '-DBUILD_CORONA_EDITOR=OFF','-DBUILD_TESTING=ON',
                         '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON','-DCORONA_PAPER_RENDERING=ON')
            $targets += @('corona_vision_engine_scene_tests','corona_paper_scene')
        } else {
            $options = @('-S','src/vision/paper_rendering','-B',$build,'-G','Ninja',
                         '-DCMAKE_BUILD_TYPE=RelWithDebInfo',"-DPython3_EXECUTABLE=$python")
        }
        Invoke-PaperCommand $CMake $options
        Invoke-PaperCommand $CMake (@('--build',$build,'--config','RelWithDebInfo',
                                      '--parallel',"$Jobs",'--target') + $targets)
    }
    if (!(Test-Path -LiteralPath $program)) { throw "No executable in $bin. Build once without -UseBinary." }
    Set-Location -LiteralPath $bin
    $exportPython = Join-Path $root '.venv/Scripts/python.exe'
    if (!(Test-Path -LiteralPath $exportPython)) {
        $foundPython = Get-Command python.exe -ErrorAction SilentlyContinue
        if ($foundPython) { $exportPython = $foundPython.Source }
    }
    if ($Engine) {
        Set-PaperVariable 'CORONA_MOB_EQ2' 'normalized'
        foreach ($item in @(@('pc','isr','isr','--paper-rendering'),
                            @('mobile','esr','esr','--paper-rendering'),
                            @('pc','isr','restir','--paper-restir'))) {
            Set-PaperVariable 'CORONA_HILLAIRE' $item[0]
            Set-PaperVariable 'CORONA_MOB_FGSR' $item[1]
            Set-PaperVariable 'CORONA_PAPER_DUMP' (Join-Path $OutputDir ('engine/'+$item[2]))
            Invoke-PaperCommand (Join-Path $bin 'corona_vision_engine_scene_tests.exe') @($item[3])
        }
        $sceneBin = Join-Path $build 'src/RelWithDebInfo'
        Set-Location -LiteralPath $sceneBin
        Invoke-PaperCommand (Join-Path $sceneBin 'corona_paper_scene.exe') @($OutputDir)
        Set-Location -LiteralPath $bin
        if (Test-Path -LiteralPath $exportPython) {
            Invoke-PaperCommand $exportPython @((Join-Path $PSScriptRoot 'engine_images.py'),(Join-Path $OutputDir 'engine'))
        }
    }
    if ($Mode -eq 'All') {
        foreach ($arg in @('--demo','--evaluate','--benchmark')) { Invoke-PaperCommand $program @($arg,$OutputDir) }
        Invoke-PaperCommand $ref @($OutputDir,"$Samples","$Jobs")
    } elseif ($Mode -ne 'Video') {
        Invoke-PaperCommand $program @(('--'+$Mode.ToLowerInvariant()),$OutputDir)
    }
    if ($Mode -in @('Test','All')) {
        Invoke-PaperCommand $exportPython @((Join-Path $PSScriptRoot 'check_sequence.py'),$program)
    }
    if ($IncludeLong -and $Mode -ne 'Long') { Invoke-PaperCommand $program @('--long',$OutputDir) }
    if ($IncludeVideo -or $Mode -eq 'Video') {
        Invoke-PaperCommand $exportPython @((Join-Path $PSScriptRoot 'video.py'),$program,$OutputDir)
    }
    if (($Mode -in @('Demo','All','Video','Long','Evaluate','Benchmark')) -and
        (Test-Path -LiteralPath (Join-Path $OutputDir 'sky/day.png')) -and
        (Test-Path -LiteralPath (Join-Path $OutputDir 'mob/linear_metrics.csv')) -and
        (Test-Path -LiteralPath $exportPython)) {
        Invoke-PaperCommand $exportPython @((Join-Path $PSScriptRoot 'report.py'),$OutputDir)
    }
    if ($Mode -ne 'Test') { Write-Host "Results in $OutputDir" }
} finally {
    Pop-Location
    foreach ($key in $previous.Keys) { [Environment]::SetEnvironmentVariable($key,$previous[$key],'Process') }
}
