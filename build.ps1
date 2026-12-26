# Builds NightCode with LLVM-MinGW (clang + UCRT, static, single exe).
#
#   .\build.ps1          # release
#   .\build.ps1 -Debug   # debug symbols
#
# Requires: winget install MartinStorsjo.LLVM-MinGW.UCRT

param(
    [switch]$Debug,
    [switch]$Clean,
    [string]$Arch = 'x86-64'
)

$ErrorActionPreference = 'Stop'

$binDir = $null
$toolchains = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet\Packages" -Directory -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -like 'MartinStorsjo.LLVM-MinGW*' }
if ($toolchains) {
    $bin = Get-ChildItem $toolchains[0].FullName -Directory -Recurse -Depth 2 |
        Where-Object { $_.Name -eq 'bin' } |
        Select-Object -First 1
    if ($bin) { $binDir = $bin.FullName }
}
if (-not $binDir) {
    $cmd = Get-Command 'x86_64-w64-mingw32-clang++.exe' -ErrorAction SilentlyContinue
    if (-not $cmd) { $cmd = Get-Command 'x86_64-w64-mingw32-clang++' -ErrorAction SilentlyContinue }
    if ($cmd) { $binDir = Split-Path $cmd.Source -Parent }
}
if (-not $binDir) {
    throw "LLVM-MinGW not found. Run: winget install MartinStorsjo.LLVM-MinGW.UCRT"
}

$env:PATH = "$binDir;$env:PATH"
$cxx = Join-Path $binDir 'x86_64-w64-mingw32-clang++.exe'
$resource = Join-Path $binDir 'x86_64-w64-mingw32-windres.exe'

$root = $PSScriptRoot
$scintilla = Join-Path $root 'third_party\scintilla'
$lexilla = Join-Path $root 'third_party\lexilla'
$scintillaLib = Join-Path $root 'build\lib\libnightcode_editor.a'
$outDir = Join-Path $root 'build'

# Clean only the app outputs; the editor core library lives under build\lib too,
# so rebuild it afterwards if it went away.
if ($Clean) {
    Remove-Item (Join-Path $outDir 'NightCode.exe') -Force -ErrorAction SilentlyContinue
    Remove-Item (Join-Path $outDir 'obj\app') -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item (Join-Path $outDir 'themes') -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item (Join-Path $outDir 'prompts') -Recurse -Force -ErrorAction SilentlyContinue
}

if (-not (Test-Path $scintillaLib)) {
    Write-Host "Editor core missing, building it first..."
    & (Join-Path $root 'build-editor.ps1') -Arch $Arch
    if ($LASTEXITCODE -ne 0) { throw "Editor core build failed." }
}
New-Item -ItemType Directory -Force -Path $outDir | Out-Null

$sources = Get-ChildItem (Join-Path $root 'src') -Filter *.cpp | ForEach-Object { $_.FullName }

$common = @(
    '-std=c++20', '-municode', '-mwindows', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN',
    '-DUNICODE', '-D_UNICODE', '-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00',
    "-march=$Arch",
    "-I$lexilla\include", "-I$lexilla\lexlib", "-I$scintilla\include", "-I$($root)\src"
)

$mode = if ($Debug) { @('-g', '-O0', '-D_DEBUG') } else { @('-O2', '-DNDEBUG', '-s') }

$exe = Join-Path $outDir 'NightCode.exe'
$res = Join-Path $outDir 'nightcode-res.o'

# The link step writes straight over NightCode.exe, so any handle still open on the
# old exe fails with ld.lld's "failed to write output ... Permission denied" and
# leaves the previous build in place. That is nearly always the app itself still
# running, or a real-time AV scan of the exe written a second ago. Wait out a
# transient lock, then name the real problem instead of a linker error.
for ($attempt = 0; ; $attempt++) {
    try {
        if (Test-Path $exe) {
            $probe = [System.IO.File]::Open($exe, 'Open', 'ReadWrite', 'None')
            $probe.Close()
        }
        break
    } catch {
        if ($attempt -lt 15) { Start-Sleep -Milliseconds 200; continue }
        $holder = Get-Process -Name 'NightCode' -ErrorAction SilentlyContinue |
            Where-Object { $_.Path -eq $exe } | Select-Object -First 1
        $reason = if ($holder) {
            "NightCode.exe is still running (PID $($holder.Id))"
        } else {
            "another process holds it ($($_.Exception.Message))"
        }
        throw "$reason. Close the window (or the antivirus scan) and build again: '$exe' cannot be replaced."
    }
}

Write-Host "Compiling resources..."
& $resource -i "$root\NightCode.rc" -o $res -I "$root" -O coff
if ($LASTEXITCODE -ne 0) { throw "Resource compile failed ($LASTEXITCODE)" }

Write-Host "Compiling $($sources.Count) sources (parallel incremental) -> $exe"

$objMode = if ($Debug) { 'debug' } else { 'release' }
$appObjDir = Join-Path $outDir "obj\app\$objMode"
New-Item -ItemType Directory -Force -Path $appObjDir | Out-Null

$newestHeader = (Get-ChildItem (Join-Path $root 'src') -File |
    Where-Object { $_.Extension -in @('.hpp', '.h', '.inc') } |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1).LastWriteTime

$jobs = @()
$objects = @()
foreach ($src in $sources) {
    $base = [System.IO.Path]::GetFileNameWithoutExtension($src)
    $obj = Join-Path $appObjDir ($base + '.o')
    $objects += $obj
    $srcTime = (Get-Item $src).LastWriteTime
    $upToDate = (Test-Path $obj) -and
        ((Get-Item $obj).LastWriteTime -ge $srcTime) -and
        (-not $newestHeader -or (Get-Item $obj).LastWriteTime -ge $newestHeader)
    if (-not $upToDate) {
        $jobs += [pscustomobject]@{ Src = $src; Obj = $obj }
    }
}

if ($jobs.Count -gt 0) {
    Write-Host "  rebuilding $($jobs.Count) changed unit(s) (cached: $($sources.Count - $jobs.Count))..."
    $compileFlags = @('-c') + $common + $mode
    if ($PSVersionTable.PSVersion.Major -ge 7) {
        $results = $jobs | ForEach-Object -Parallel {
            $cxx = $using:cxx
            $flags = $using:compileFlags
            $job = $_
            $out = & $cxx @flags $job.Src '-o' $job.Obj 2>&1 | Out-String
            if ($LASTEXITCODE -ne 0) { return "FAILED: $($job.Src)`n$out" }
            return $null
        } -ThrottleLimit 12
    } else {
        $pool = [runspacefactory]::CreateRunspacePool(1, 12)
        $pool.Open()
        $worker = {
            param($cxx, $flags, $job)
            $out = & $cxx @flags $job.Src '-o' $job.Obj 2>&1 | Out-String
            if ($LASTEXITCODE -ne 0) { return "FAILED: $($job.Src)`n$out" }
            return $null
        }
        $tasks = @()
        foreach ($job in $jobs) {
            $ps = [powershell]::Create()
            $ps.RunspacePool = $pool
            [void]$ps.AddScript($worker).AddArgument($cxx).AddArgument($compileFlags).AddArgument($job)
            $tasks += [pscustomobject]@{ PS = $ps; Handle = $ps.BeginInvoke() }
        }
        $results = @()
        foreach ($t in $tasks) {
            $results += $t.PS.EndInvoke($t.Handle)
            $t.PS.Dispose()
        }
        $pool.Close()
        $pool.Dispose()
    }
    $failures = $results | Where-Object { $_ }
    if ($failures) {
        $failures | ForEach-Object { Write-Host $_ }
        throw "Compile failed ($($failures.Count) unit(s))."
    }
} else {
    Write-Host "  all $($sources.Count) objects up to date."
}

Write-Host "Linking $exe..."
& $cxx @mode $objects $res $scintillaLib `
    '-municode' '-mwindows' `
    '-ldwmapi' '-lcomctl32' '-lgdi32' '-luser32' `
    '-lole32' '-loleaut32' '-luuid' '-lshell32' '-lshlwapi' '-limm32' '-luxtheme' '-lwindowscodecs' '-lmsimg32' '-ladvapi32' '-lwinhttp' `
    '-static' '-o' $exe
if ($LASTEXITCODE -ne 0) { throw "Link failed ($LASTEXITCODE)" }

foreach ($folder in @('themes', 'prompts')) {
    $destination = Join-Path $outDir $folder
    Remove-Item $destination -Recurse -Force -ErrorAction SilentlyContinue
    Copy-Item (Join-Path $root $folder) $destination -Recurse -Force
}
Remove-Item (Join-Path $outDir 'assets') -Recurse -Force -ErrorAction SilentlyContinue
Copy-Item (Join-Path $root 'assets') (Join-Path $outDir 'assets') -Recurse -Force

$info = Get-Item $exe
Write-Host ("Built {0} ({1:N0} KB)" -f $info.Name, ($info.Length / 1KB))
