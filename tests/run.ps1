# Builds and runs every tests\*_test.cpp. Exit code is non-zero when a test fails.
#
#   .\tests\run.ps1

$ErrorActionPreference = 'Stop'

$cxx = $null
$toolchains = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet\Packages" -Directory -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -like 'MartinStorsjo.LLVM-MinGW*' }
if ($toolchains) {
    $bin = Get-ChildItem $toolchains[0].FullName -Directory -Recurse -Depth 2 |
        Where-Object { $_.Name -eq 'bin' } | Select-Object -First 1
    if ($bin) { $cxx = Join-Path $bin.FullName 'x86_64-w64-mingw32-clang++.exe' }
}
if (-not $cxx -or -not (Test-Path $cxx)) {
    $cmd = Get-Command 'x86_64-w64-mingw32-clang++.exe' -ErrorAction SilentlyContinue
    if (-not $cmd) { $cmd = Get-Command 'x86_64-w64-mingw32-clang++' -ErrorAction SilentlyContinue }
    if ($cmd) { $cxx = $cmd.Source }
}
if (-not $cxx -or -not (Test-Path $cxx)) { throw "LLVM-MinGW not found. Run: winget install MartinStorsjo.LLVM-MinGW.UCRT" }

$root = Split-Path $PSScriptRoot -Parent
$lexillaInc = Join-Path $root 'third_party\lexilla\include'
$out = Join-Path $root 'build\tests'
New-Item -ItemType Directory -Force -Path $out | Out-Null

$failed = 0
$tests = Get-ChildItem $PSScriptRoot -Filter '*_test.cpp'
if (-not $tests) { Write-Host "no tests found"; exit 0 }

$commonFlags = @(
    '-std=c++20', '-O1', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN', '-DUNICODE', '-D_UNICODE',
    '-DNIGHTCODE_TEST_BUILD',
    "-I$root\src", "-I$lexillaInc"
)
$linkFlags = @('-static', '-lgdi32', '-luser32', '-lmsimg32', '-lshlwapi', '-lwindowscodecs', '-lole32', '-lwinhttp')

# Compile src/i18n.cpp once and link the cached object into every test.
$i18nSrc = Join-Path $root 'src\i18n.cpp'
$i18nHdr = Join-Path $root 'src\i18n.hpp'
$i18nObj = Join-Path $out 'i18n.o'
$i18nObjExists = Test-Path $i18nObj
$i18nStale = -not $i18nObjExists -or
    ((Get-Item $i18nObj).LastWriteTime -lt (Get-Item $i18nSrc).LastWriteTime) -or
    ((Test-Path $i18nHdr) -and ((Get-Item $i18nObj).LastWriteTime -lt (Get-Item $i18nHdr).LastWriteTime))
if ($i18nStale) {
    Write-Host "Building shared i18n.o..."
    & $cxx '-c' @commonFlags $i18nSrc '-o' $i18nObj
    if ($LASTEXITCODE -ne 0) { throw "Failed to compile src/i18n.cpp" }
}

$jobs = @()
foreach ($test in $tests) {
    $exe = Join-Path $out ($test.BaseName + '.exe')
    $sources = @($test.FullName)
    # Pull in the implementation files the test needs, by convention: a test named
    # <area>_test.cpp links src\<area>.cpp when it exists.
    $impl = Join-Path $root ("src\" + ($test.BaseName -replace '_test$', '') + '.cpp')
    if ((Test-Path $impl) -and ($impl -ne $i18nSrc)) { $sources += $impl }
    # A test whose module depends on another one declares it on a `// deps:` line,
    # e.g. `// deps: gitgraph.cpp` for tests/scm_test.cpp. That keeps the runner
    # free of a hardcoded per-test table.
    foreach ($line in (Get-Content $test.FullName -TotalCount 20)) {
        if ($line -match '^\s*//\s*deps:\s*(.+)$') {
            foreach ($name in ($matches[1] -split '[, ]+')) {
                if (-not $name) { continue }
                $extra = Join-Path $root ("src\" + $name)
                if ((Test-Path $extra) -and ($extra -ne $i18nSrc) -and ($sources -notcontains $extra)) {
                    $sources += $extra
                }
            }
        }
    }
    $jobs += [pscustomobject]@{
        Name    = $test.Name
        Exe     = $exe
        Sources = $sources
    }
}

Write-Host "Compiling $($jobs.Count) test binaries in parallel..."
if ($PSVersionTable.PSVersion.Major -ge 7) {
    $buildResults = $jobs | ForEach-Object -Parallel {
        $cxx = $using:cxx
        $commonFlags = $using:commonFlags
        $linkFlags = $using:linkFlags
        $i18nObj = $using:i18nObj
        $job = $_
        $out = & $cxx @commonFlags @($job.Sources) $i18nObj @linkFlags '-o' $job.Exe 2>&1 | Out-String
        [pscustomobject]@{ Name = $job.Name; Exe = $job.Exe; Ok = ($LASTEXITCODE -eq 0); Output = $out }
    } -ThrottleLimit 12
} else {
    $pool = [runspacefactory]::CreateRunspacePool(1, 12)
    $pool.Open()
    $worker = {
        param($cxx, $commonFlags, $linkFlags, $i18nObj, $job)
        $out = & $cxx @commonFlags @($job.Sources) $i18nObj @linkFlags '-o' $job.Exe 2>&1 | Out-String
        [pscustomobject]@{ Name = $job.Name; Exe = $job.Exe; Ok = ($LASTEXITCODE -eq 0); Output = $out }
    }
    $tasks = @()
    foreach ($job in $jobs) {
        $ps = [powershell]::Create()
        $ps.RunspacePool = $pool
        [void]$ps.AddScript($worker).AddArgument($cxx).AddArgument($commonFlags).AddArgument($linkFlags).AddArgument($i18nObj).AddArgument($job)
        $tasks += [pscustomobject]@{ PS = $ps; Handle = $ps.BeginInvoke() }
    }
    $buildResults = @()
    foreach ($t in $tasks) {
        $buildResults += $t.PS.EndInvoke($t.Handle)
        $t.PS.Dispose()
    }
    $pool.Close()
    $pool.Dispose()
}

foreach ($res in $buildResults) {
    Write-Host "`n=== $($res.Name) ==="
    if (-not $res.Ok) {
        Write-Host "  build failed"
        if ($res.Output) { Write-Host $res.Output }
        $failed++
        continue
    }
    & $res.Exe
    if ($LASTEXITCODE -ne 0) { $failed++ }
}

Write-Host ""
if ($failed -eq 0) {
    Write-Host "ALL TESTS PASSED"
    exit 0
}
Write-Host "$failed test file(s) failed"
exit 1
