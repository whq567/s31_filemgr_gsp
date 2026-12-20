param(
    [string]$Compiler = "",
    [switch]$RequireCompiler
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path

function Resolve-HostCompiler {
    param([string]$Requested)
    $candidates = @()
    if ($Requested) { $candidates += $Requested }
    if ($env:HOST_CC) { $candidates += $env:HOST_CC }
    $cmd = Get-Command gcc, clang, cc -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($cmd) { $candidates += $cmd.Source }
    $candidates += @(
        'E:\mingw64\bin\gcc.exe',
        'C:\msys64\mingw64\bin\gcc.exe',
        'C:\mingw64\bin\gcc.exe',
        'C:\Program Files\LLVM\bin\clang.exe'
    )
    foreach ($c in $candidates) {
        if (-not $c) { continue }
        if (Test-Path -LiteralPath $c) {
            return (Resolve-Path -LiteralPath $c).Path
        }
        $found = Get-Command $c -ErrorAction SilentlyContinue
        if ($found) { return $found.Source }
    }
    return $null
}

$cc = Resolve-HostCompiler $Compiler
if (-not $cc) {
    if ($RequireCompiler) {
        [Console]::Error.WriteLine('No host C compiler found (set HOST_CC or pass -Compiler).')
        exit 2
    }
    Write-Host 'SKIP: no host C compiler found; appcfg host tests were not run.'
    exit 0
}

# MinGW GCC needs its own bin directory on PATH to launch cc1 and load DLLs.
$ccDir = [System.IO.Path]::GetDirectoryName($cc)
if (-not $ccDir) {
    [Console]::Error.WriteLine("Cannot determine compiler directory: $cc")
    exit 2
}
$env:PATH = $ccDir + [System.IO.Path]::PathSeparator + $env:PATH

$buildDir = Join-Path $root 'build\appcfg_host_test'
New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
$exe = Join-Path $buildDir 'appcfg_test.exe'
$ccArgs = @(
    '-std=c11', '-O2', '-g', '-Wall', '-Wextra',
    '-I', (Join-Path $root 'main'),
    '-I', (Join-Path $root 'tools\tests\host'),
    '-I', (Join-Path $root 'tools\tests\appcfg_host'),
    '-DAPPCFG_HOST_TEST',
    (Join-Path $root 'main\appcfg.c'),
    (Join-Path $PSScriptRoot 'appcfg_test.c'),
    '-o', $exe
)

Write-Host "Using compiler: $cc"
$ErrorActionPreference = 'Continue'
& $cc @ccArgs
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

Write-Host 'Running host tests...'
Push-Location $root
try {
    & $exe
    $code = $LASTEXITCODE
} finally {
    Pop-Location
}
exit $code
