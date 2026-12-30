#requires -Version 7.0
<#
    Moonlit NBT Client - build script
    Builds a Windows x64 DLL with MinGW-w64 (g++), no MSVC required.

    Incremental + parallel: each source compiles to its own .o under
    build/<Config>/obj/, unchanged files are skipped (header dependencies are
    tracked through the -MMD .d files), and the files that do need compiling
    are built in parallel. The old script handed every source to a single
    serial g++ invocation, so a one-line fix recompiled the whole tree.

    -Target tests (and all) BUILD AND RUN the test executables; a non-zero exit
    from any test fails the build. -Target dll only builds MoonlitNBT.dll.
    Changing the source LIST (deleting a file) forces a relink: a timestamp
    test alone would keep the old binary.
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Config = 'Release',

    [ValidateSet('dll', 'tests', 'all')]
    [string]$Target = 'all',

    [switch]$Clean
)

$ErrorActionPreference = 'Stop'

$Root       = $PSScriptRoot
$SrcDir     = Join-Path $Root 'src'
$TestDir    = Join-Path $Root 'tests'
$BuildDir   = Join-Path $Root 'build'
$OutDir     = Join-Path $BuildDir $Config
$ObjDir     = Join-Path $OutDir 'obj'
$MinHookDir = Join-Path $Root 'third_party\minhook'
$MinHookInc = Join-Path $MinHookDir 'include'

# Dependency files may contain paths relative to the working directory.
# Pinning it to the repo root makes those paths resolve the same way no
# matter where the script was invoked from.
Set-Location $Root

# ---------------------------------------------------------------- toolchain
$MinGwCandidates = @(
    (Join-Path $env:USERPROFILE 'scoop\apps\mingw\current\bin'),
    (Join-Path $env:USERPROFILE 'scoop\shims'),
    'C:\msys64\mingw64\bin',
    'C:\Program Files\mingw64\bin'
)
$MinGwBin = $null
foreach ($c in $MinGwCandidates) {
    if (Test-Path (Join-Path $c 'g++.exe')) { $MinGwBin = $c; break }
}
if (-not $MinGwBin) {
    # Scoop installs each toolchain under <scoop root>\apps\mingw\<version>\bin and
    # normally keeps a `current` junction pointing at one of them. The junction can
    # be missing or stale, so the versioned directories are globbed too. No path is
    # hardcoded: the scoop root is taken from $env:SCOOP, the user profile, or any
    # fixed drive that has a scoop directory.
    $scoopRoots = @()
    if ($env:SCOOP) { $scoopRoots += $env:SCOOP }
    $scoopRoots += (Join-Path $env:USERPROFILE 'scoop')
    foreach ($drive in (Get-PSDrive -PSProvider FileSystem -ErrorAction SilentlyContinue |
                            Where-Object { $_.Root -match '^[A-Za-z]:\\$' })) {
        $scoopRoots += (Join-Path $drive.Root 'scoop')
    }
    foreach ($scoopRoot in ($scoopRoots | Select-Object -Unique)) {
        $apps = Join-Path $scoopRoot 'apps\mingw'
        if (-not (Test-Path -LiteralPath $apps)) { continue }
        foreach ($d in (Get-ChildItem -LiteralPath $apps -Directory -ErrorAction SilentlyContinue |
                            Sort-Object Name -Descending)) {
            $cand = Join-Path $d.FullName 'bin'
            if (Test-Path (Join-Path $cand 'g++.exe')) { $MinGwBin = $cand; break }
        }
        if ($MinGwBin) { break }
    }
}
if (-not $MinGwBin) {
    $cmd = Get-Command g++ -ErrorAction SilentlyContinue
    if ($cmd) { $MinGwBin = Split-Path $cmd.Source -Parent }
}
if (-not $MinGwBin) { throw 'g++.exe not found. Install MinGW-w64 or add it to PATH.' }

$GXX = Join-Path $MinGwBin 'g++.exe'

Write-Host "== Moonlit NBT Client ==" -ForegroundColor Cyan
Write-Host "toolchain : $GXX"
Write-Host "config    : $Config"
Write-Host "target    : $Target"

if ($Clean -and (Test-Path $BuildDir)) {
    Write-Host "cleaning $BuildDir"
    Remove-Item -Recurse -Force $BuildDir
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
New-Item -ItemType Directory -Force -Path $ObjDir | Out-Null

# ---------------------------------------------------------------- flags
$Defs = @(
    '-DWIN32_LEAN_AND_MEAN',
    '-DNOMINMAX',
    '-D_CRT_SECURE_NO_WARNINGS'
)

$Warn = @('-Wall', '-Wextra', '-Wno-unused-parameter',
          '-Wno-missing-field-initializers', '-Wno-cast-function-type')

if ($Config -eq 'Release') {
    $Opt = @('-O2', '-DNDEBUG', '-ffunction-sections', '-fdata-sections')
    $Lnk = @('-Wl,--gc-sections', '-s')
} else {
    $Opt = @('-O0', '-g', '-DDEBUG', '-D_DEBUG')
    $Lnk = @()
}

$LinkCommon = @('-static', '-static-libgcc', '-static-libstdc++', '-Wl,--exclude-all-symbols')
# gdi32 is required by the in-game feedback overlay (src/client/overlay.cpp):
# it draws its banner with CreateFontW / TextOutW / BitBlt.
# d3d11/dxgi/d2d1/dwrite/d3dcompiler are the Liquid GUI's Present-hook
# panel (src/client/draw/liquid/); the old UI path uses none of them.
# gdiplus is NOT linked any more: its only two users (the PNG corner logo and the
# item-icon decoder) were removed with brand.cpp and itemicons.cpp.
$SysLibs    = @('-luser32', '-lkernel32', '-lpsapi', '-lole32', '-loleaut32', '-ladvapi32', '-lgdi32', '-lversion', '-ld3d11', '-ld3d12', '-ldxgi', '-ld2d1', '-ldwrite', '-ld3dcompiler')

# Compile flags per target kind. The DLL and the tests historically differ
# (the tests never got $Defs), so their objects live in separate trees
# (obj/dll/... and obj/tests/...) and are never mixed. Objects ARE shared
# between the individual tests, which all use the same flags.
$CxxFlagsDll   = @('-std=c++23', '-m64') + $Warn + $Opt + $Defs +
                 @('-I', $SrcDir, '-I', $MinHookInc)
$CxxFlagsTests = @('-std=c++23', '-m64') + $Warn + $Opt +
                 @('-I', $SrcDir, '-I', $MinHookInc)

function Get-Sources {
    param([string]$Dir, [string[]]$ExtraExclude = @())
    if (-not (Test-Path $Dir)) { return @() }
    Get-ChildItem -Path $Dir -Recurse -File -Filter '*.cpp' |
        Where-Object {
            $p = $_.FullName
            -not ($ExtraExclude | Where-Object { $p -like $_ })
        } |
        Sort-Object FullName |
        Select-Object -ExpandProperty FullName
}

# ------------------------------------------------- incremental build core
# A compile job is one source -> one .o (+ its -MMD .d dependency file).
# The .o path mirrors the repo-relative source path under obj/<kind>/, so
# same-named sources in different directories can never collide.

function New-CompileJobs {
    param([string[]]$Sources, [string]$Kind)
    $jobs = @()
    foreach ($src in $Sources) {
        $rel = [IO.Path]::GetRelativePath($Root, $src)
        if ($rel.StartsWith('..')) {
            # Outside the repo (should not happen): fall back to the leaf
            # name rather than writing objects outside the build tree.
            $rel = Split-Path $src -Leaf
        }
        $relObj = [IO.Path]::ChangeExtension($rel, '.o')
        $obj = Join-Path $ObjDir (Join-Path $Kind $relObj)
        $jobs += [pscustomobject]@{ Src = $src; Obj = $obj; Dep = "$obj.d" }
    }
    return $jobs
}

# Parse the first rule of a gcc -MMD dependency file. Returns the list of
# prerequisite paths, or $null when the file is missing/unparseable; the
# caller treats $null as "recompile", so a parse failure can only cost
# time, never produce a stale object.
function Get-Dependencies {
    param([string]$DepFile)
    if (-not (Test-Path -LiteralPath $DepFile)) { return $null }
    try {
        $text = [IO.File]::ReadAllText($DepFile)
    } catch {
        return $null
    }
    # Join backslash-newline continuations, then keep only the first rule
    # (the -MP phony rules that follow just repeat the same headers).
    $text = $text -replace "\\\r?\n", ' '
    $firstLine = ($text -split "\r?\n")[0]
    # The target is followed by ': '. A drive-letter colon ('C:/...') is not
    # followed by a space, so this finds the real separator.
    $idx = $firstLine.IndexOf(': ')
    if ($idx -lt 0) { return $null }
    $rest = $firstLine.Substring($idx + 2)
    $deps = @()
    # Tokens may contain backslash-escaped spaces; keep each token whole,
    # then undo the escapes gcc applies ('\ ', '\#', '$$').
    foreach ($m in [regex]::Matches($rest, '[^\s\\]+(?:\\.[^\s\\]*)*')) {
        $p = $m.Value -replace '\\ ', ' ' -replace '\\#', '#'
        $p = $p -replace '\$\$', '$$'
        $deps += $p
    }
    if ($deps.Count -eq 0) { return $null }
    return $deps
}

function Test-NeedsCompile {
    param($Job, [bool]$Force)
    if ($Force) { return $true }
    if (-not (Test-Path -LiteralPath $Job.Obj)) { return $true }
    $objTime = [IO.File]::GetLastWriteTimeUtc($Job.Obj)
    if ([IO.File]::GetLastWriteTimeUtc($Job.Src) -gt $objTime) { return $true }
    $deps = Get-Dependencies $Job.Dep
    if ($null -eq $deps) { return $true }
    foreach ($d in $deps) {
        $p = $d
        if (-not [IO.Path]::IsPathRooted($p)) { $p = Join-Path $Root $p }
        # A missing dependency (deleted/renamed header) forces a recompile;
        # gcc then reports the real error if the include is actually gone.
        if (-not (Test-Path -LiteralPath $p)) { return $true }
        if ([IO.File]::GetLastWriteTimeUtc($p) -gt $objTime) { return $true }
    }
    return $false
}

# Compile the out-of-date subset of $Jobs with $Flags, in parallel when
# possible. $ExtraStamp folds link-side flags into the stamp so that a
# flag edit in this script rebuilds (and therefore relinks) everything it
# affects, instead of silently reusing objects built the old way.
function Invoke-CompileBatch {
    param(
        [string]$Label,
        [array]$Jobs,
        [string[]]$Flags,
        [string]$StampName,
        [string[]]$ExtraStamp = @()
    )

    $stampFile = Join-Path $ObjDir "$StampName.flags"
    # The compiler's own timestamp is included so a MinGW upgrade in place
    # also invalidates the objects.
    $stampText = (@($GXX, [IO.File]::GetLastWriteTimeUtc($GXX).Ticks) +
                  $Flags + $ExtraStamp) -join "`n"
    $force = $true
    if (Test-Path -LiteralPath $stampFile) {
        $force = ([IO.File]::ReadAllText($stampFile) -ne $stampText)
    }

    $todo = @($Jobs | Where-Object { Test-NeedsCompile $_ $force })
    $skipped = $Jobs.Count - $todo.Count

    $hasParallel = (Get-Command ForEach-Object).Parameters.ContainsKey('Parallel')
    $throttle = [Math]::Min([Environment]::ProcessorCount, $todo.Count)
    $mode = if ($hasParallel -and $throttle -gt 1) { "parallel x$throttle" } else { 'serial' }
    Write-Host ("      compile: {0} file(s) ({1} up-to-date, {2})" -f $todo.Count, $skipped, $mode)

    if ($todo.Count -gt 0) {
        # Create output directories up front; parallel workers must not race
        # to create the same directory.
        foreach ($job in $todo) {
            New-Item -ItemType Directory -Force -Path (Split-Path $job.Obj -Parent) | Out-Null
        }

        $CompileFlags = $Flags
        if ($hasParallel -and $throttle -gt 1) {
            $results = $todo | ForEach-Object -Parallel {
                $job = $_
                $gxx = $using:GXX
                # $using: values cross a serialization boundary and arrays can
                # arrive as ArrayList; re-wrap so splatting @flags is safe.
                $flags = @($using:CompileFlags)
                # Native stderr must be captured, not thrown, so failures can
                # be aggregated and reported together below.
                $ErrorActionPreference = 'Continue'
                $PSNativeCommandUseErrorActionPreference = $false
                # Remove the old object first: if this compile fails, no stale
                # .o is left behind for the linker or the next run to reuse.
                if (Test-Path -LiteralPath $job.Obj) {
                    Remove-Item -LiteralPath $job.Obj -Force
                }
                $out = & $gxx @flags -c $job.Src -o $job.Obj -MMD -MP -MF $job.Dep 2>&1 |
                    ForEach-Object { "$_" }
                [pscustomobject]@{
                    Src      = $job.Src
                    Obj      = $job.Obj
                    ExitCode = $LASTEXITCODE
                    Output   = ($out -join "`n")
                }
            } -ThrottleLimit $throttle
        } else {
            # Serial fallback with identical semantics (no -Parallel support,
            # or a single file where parallelism buys nothing).
            $PSNativeCommandUseErrorActionPreference = $false
            $results = foreach ($job in $todo) {
                if (Test-Path -LiteralPath $job.Obj) {
                    Remove-Item -LiteralPath $job.Obj -Force
                }
                $out = & $GXX @CompileFlags -c $job.Src -o $job.Obj -MMD -MP -MF $job.Dep 2>&1 |
                    ForEach-Object { "$_" }
                [pscustomobject]@{
                    Src      = $job.Src
                    Obj      = $job.Obj
                    ExitCode = $LASTEXITCODE
                    Output   = ($out -join "`n")
                }
            }
        }

        $failed = @()
        foreach ($r in @($results)) {
            if ($r.ExitCode -ne 0 -or -not (Test-Path -LiteralPath $r.Obj)) {
                $failed += $r
            } elseif ($r.Output) {
                # Warnings from successful compiles are still shown.
                Write-Host $r.Output
            }
        }
        if ($failed.Count -gt 0) {
            foreach ($r in $failed) {
                Write-Host "`n[compile failed] $($r.Src) (exit $($r.ExitCode))" -ForegroundColor Red
                if ($r.Output) { Write-Host $r.Output }
            }
            # The stamp is deliberately not written: the next run must retry
            # with the same force decision instead of trusting half-built
            # objects.
            throw "$Label compile failed: $($failed.Count) file(s)"
        }
    }

    [IO.File]::WriteAllText($stampFile, $stampText)
}

# Link $Out from $Inputs only when the output is missing or older than an
# input. Arguments go through a response file, as the DLL link always did,
# so paths with spaces survive.
function Invoke-Link {
    param(
        [string]$Label,
        [string]$Out,
        [string[]]$Inputs,
        [string[]]$LinkArgs,
        [string[]]$TrailingArgs = @(),
        [string]$RspName
    )
    $needsLink = -not (Test-Path -LiteralPath $Out)
    if (-not $needsLink) {
        $outTime = [IO.File]::GetLastWriteTimeUtc($Out)
        foreach ($i in $Inputs) {
            if ([IO.File]::GetLastWriteTimeUtc($i) -gt $outTime) {
                $needsLink = $true
                break
            }
        }
    }
    # A DELETED or renamed source changes the input LIST without making any
    # surviving object newer than the output, so the timestamp test alone would
    # keep the previous binary (with the removed code still in it). Remember the
    # list next to the output and relink when it changes.
    $manifest = "$Out.sources"
    $listText = (($Inputs | Sort-Object) -join "`n")
    $oldList = if (Test-Path -LiteralPath $manifest) {
        Get-Content -LiteralPath $manifest -Raw
    } else {
        $null
    }
    if ($null -eq $oldList -or $oldList.TrimEnd() -ne $listText) {
        $needsLink = $true
    }
    if (-not $needsLink) {
        Write-Host "      up-to-date -> $Out" -ForegroundColor DarkGray
        return
    }

    $resp = Join-Path $OutDir $RspName
    $lines = @($LinkArgs) +
             ($Inputs | ForEach-Object { "`"$_`"" }) +
             @($TrailingArgs)
    Set-Content -LiteralPath $resp -Value $lines -Encoding UTF8

    & $GXX "@$resp"
    if ($LASTEXITCODE -ne 0) { throw "$Label link failed (exit $LASTEXITCODE)" }
    Set-Content -LiteralPath $manifest -Value $listText -Encoding UTF8
    Write-Host ("      ok -> {0} ({1:N0} bytes)" -f $Out, (Get-Item $Out).Length) -ForegroundColor Green
}

# ---------------------------------------------------------------- MinHook
# MinHook (https://github.com/TsudaKageyu/minhook, v1.3.3) is vendored under
# third_party/minhook and built as a STATIC library: plain C objects linked
# straight into the DLL / test executables. There is no import library and no
# second DLL to ship - the game only ever loads MoonlitNBT.dll.
#
# The C files MUST be compiled in C mode. MinHook.h declares the MH_* entry
# points inside `extern "C"`, so compiling these .c files with the g++ C++
# front end would produce mangled symbols on one side and unmangled lookups on
# the other, and every MH_* call would fail to link. `-x c` forces the C front
# end even though the driver is g++.exe.
function Build-MinHookObjects {
    # Compile once per build run: `-Target all` walks the DLL and the tests in a
    # single process and must not pay for the same four files twice. Across
    # runs the objects are incremental like everything else.
    if ($script:MinHookObjects) { return $script:MinHookObjects }

    $mhSrc = Join-Path $MinHookDir 'src'
    if (-not (Test-Path (Join-Path $mhSrc 'hook.c'))) {
        throw "MinHook sources are missing under $MinHookDir (expected src\hook.c)"
    }

    $objDir = Join-Path $ObjDir 'minhook'
    New-Item -ItemType Directory -Force -Path $objDir | Out-Null

    # -D_WIN32_WINNT=0x0601: MinHook needs the thread/toolhelp declarations, so
    # the target is pinned to Windows 7 rather than left to the MinGW default.
    $cFlags = @(
        '-x', 'c', '-std=c11', '-m64', '-O2',
        '-DNDEBUG', '-DWIN32_LEAN_AND_MEAN', '-DNOMINMAX',
        '-D_WIN32_WINNT=0x0601', '-fno-strict-aliasing',
        '-Wall', '-Wextra',
        '-I', $MinHookInc, '-I', $mhSrc
    )
    if ($Config -eq 'Debug') { $cFlags += '-g' }

    Write-Host "`n[minhook] $MinHookDir" -ForegroundColor Yellow
    $jobs = @()
    # hde64.c lives in src\hde and includes "table64.h" / "pstdint.h" from there;
    # the -I src flag above is what makes those resolve. hde32 is compiled only
    # for 32-bit MinHook builds and is not used by the x64 trampoline.
    foreach ($rel in @('hook.c', 'buffer.c', 'trampoline.c', 'hde\hde64.c')) {
        $src = Join-Path $mhSrc $rel
        $name = Split-Path $rel -Leaf
        $obj = Join-Path $objDir ($name -replace '\.c$', '.o')
        $jobs += [pscustomobject]@{ Src = $src; Obj = $obj; Dep = "$obj.d" }
    }
    Invoke-CompileBatch -Label 'minhook' -Jobs $jobs -Flags $cFlags -StampName 'minhook'
    $objects = @($jobs | ForEach-Object { $_.Obj })
    Write-Host ("      ok -> {0} object(s) in {1}" -f $objects.Count, $objDir) -ForegroundColor Green

    $script:MinHookObjects = $objects
    return $objects
}

# ---------------------------------------------------------------- DLL
if ($Target -in @('dll', 'all')) {
    $dllSrc = @(Get-Sources -Dir $SrcDir -ExtraExclude @('*_test.cpp'))
    if (-not $dllSrc) { throw "no sources found under $SrcDir" }

    # Static MinHook: the src/core/funchook.cpp layer calls MH_* directly, so
    # these objects are not optional - without them the DLL link dies on
    # undefined MH_Initialize / MH_CreateHook references.
    $mhObjs = @(Build-MinHookObjects)

    Write-Host "`n[dll] $($dllSrc.Count) source file(s)" -ForegroundColor Yellow
    $jobs = @(New-CompileJobs -Sources $dllSrc -Kind 'dll')
    Invoke-CompileBatch -Label 'dll' -Jobs $jobs -Flags $CxxFlagsDll -StampName 'dll' `
        -ExtraStamp ($LinkCommon + $Lnk + $SysLibs + @('-shared'))

    $out = Join-Path $OutDir 'MoonlitNBT.dll'
    # Emit a MAP FILE. Without it, an address found in a crash dump inside OUR module
    # cannot be resolved to a function, and diagnosing a client-side crash becomes
    # guesswork. The map is what turns "MoonlitNBT.dll+0x6995c" into a symbol.
    $map = Join-Path $OutDir 'MoonlitNBT.map'
    $linkArgs = @('-std=c++23', '-m64') + $Warn + $Opt + @(
        '-shared',
        "-o `"$out`"",
        "-Wl,-Map=`"$map`""
    ) + $LinkCommon + $Lnk
    $inputs = @($jobs | ForEach-Object { $_.Obj }) + $mhObjs
    Invoke-Link -Label 'dll' -Out $out -Inputs $inputs -LinkArgs $linkArgs `
        -TrailingArgs $SysLibs -RspName 'dll.rsp'

    # The distribution is the DLL alone. The corner logo PNG and the extracted
    # item icons are gone: the watermark is drawn by the game's own UI renderer and
    # the item list has no image files (its icons would have to come from the game
    # itself).
}

# ---------------------------------------------------------------- tests
if ($Target -in @('tests', 'all')) {
    $testCases = @(
        @{ Name = 'nbt_tests';   Main = 'tests\test_nbt.cpp';
           Src  = @('src\nbt\tag.cpp', 'src\nbt\mojangson.cpp',
                    'src\nbt\binary_nbt.cpp', 'src\core\log.cpp') },
        @{ Name = 'guard_tests'; Main = 'tests\test_guard.cpp';
           Src  = @('src\core\heap.cpp', 'src\core\memory.cpp', 'src\core\log.cpp') },
        @{ Name = 'synthetic_tests'; Main = 'tests\synthetic_layout.cpp';
           Src  = @('src\client\gamenbt.cpp', 'src\client\game.cpp', 'src\client\game_profile.cpp',
                    'src\core\heap.cpp', 'src\core\memory.cpp',
                    'src\core\log.cpp', 'src\nbt\tag.cpp') },
        @{ Name = 'log_tests';   Main = 'tests\test_log.cpp';
           Src  = @('src\core\log.cpp') },
        @{ Name = 'hook_tests';  Main = 'tests\test_hooks.cpp';
           Src  = @('src\core\hooks.cpp', 'src\core\x64len.cpp',
                    'src\core\log.cpp', 'src\core\memory.cpp') },
        @{ Name = 'abi_tests';   Main = 'tests\test_abi.cpp'; Src = @() },
        # The pure parts of the draw backend: the UTF-8 clamping that replaced the
        # old 15-byte cut, and ScanResult's default match count.
        @{ Name = 'draw_tests';  Main = 'tests\test_draw.cpp';
           Src  = @('src\core\memory.cpp', 'src\core\log.cpp') },
        # Static-link smoke test for the vendored MinHook: includes MinHook.h,
        # calls MH_Initialize/MH_Uninitialize and checks the status codes. It is
        # the proof that the C objects above link into a C++23 executable.
        @{ Name = 'minhook_tests'; Main = 'tests\test_minhook.cpp'; Src = @();
           MinHook = $true },
        @{ Name = 'command_tests'; Main = 'tests\test_commands.cpp';
           Src  = @('src\client\commands.cpp', 'src\client\gamechat.cpp',
                    'src\client\instance.cpp',
                    'src\client\chatinput.cpp', 'src\client\flags.cpp',
                    'src\client\sig.cpp', 'src\client\inputhook.cpp',
                    'src\client\uilink.cpp', 'src\client\draw\input.cpp',
                    'src\client\item_finder.cpp',
                    'src\client\overlay.cpp', 'src\client\player.cpp',
                    'src\client\gamenbt.cpp', 'src\client\game.cpp', 'src\client\game_profile.cpp', 'src\client\itemreg.cpp',
                    'src\client\tagbuild.cpp', 'src\client\clipboard.cpp',
                    'src\client\transfer.cpp', 'src\client\diagout.cpp',
                    'src\client\eject.cpp',
                    'src\core\heap.cpp', 'src\core\memory.cpp',
                    'src\core\log.cpp', 'src\core\hooks.cpp',
                    'src\core\x64len.cpp',
                    'src\nbt\tag.cpp', 'src\nbt\mojangson.cpp',
                    'src\nbt\binary_nbt.cpp') },
        @{ Name = 'item_tests';  Main = 'tests\test_item.cpp';
           Src  = @('src\client\item_finder.cpp',
                    'src\client\hotkeys.cpp', 'src\client\gamenbt.cpp',
                    'src\client\game.cpp', 'src\client\game_profile.cpp', 'src\client\itemreg.cpp',
                    'src\client\tagbuild.cpp', 'src\client\clipboard.cpp',
                    'src\client\transfer.cpp',
                    'src\client\diagout.cpp', 'src\client\overlay.cpp', 'src\client\player.cpp',
                    'src\client\eject.cpp',
                    # hotkeys.cpp now drives the shared command layer, and that
                    # layer prints through the client-only chat, so both are
                    # needed to link this test.
                    'src\client\commands.cpp', 'src\client\gamechat.cpp',
                    'src\client\instance.cpp',
                    'src\client\chatinput.cpp', 'src\client\flags.cpp',
                    'src\client\sig.cpp', 'src\client\inputhook.cpp',
                    'src\client\uilink.cpp', 'src\client\draw\input.cpp',
                    'src\core\heap.cpp', 'src\core\memory.cpp',
                    'src\core\log.cpp', 'src\core\hooks.cpp',
                    'src\core\x64len.cpp',
                    'src\nbt\tag.cpp', 'src\nbt\mojangson.cpp',
                    'src\nbt\binary_nbt.cpp') },
        # Instruction length decoder (inline-hook relocation): immediate sizes.
        @{ Name = 'x64len_tests'; Main = 'tests\test_x64len.cpp';
           Src = @('src\core\x64len.cpp') },
        # Cursor ownership vs release success (P1-7): pure state machine.
        @{ Name = 'cursor_tests'; Main = 'tests\test_cursor.cpp'; Src = @() },
        # Foreground identity rule (P1-8): the pure accept/reject decision.
        @{ Name = 'window_tests'; Main = 'tests\test_window.cpp'; Src = @() },
        # ClientInstance publication state (P1-1..3): CI/trust pairing,
        # invalidation and generation. Pure logic, no game link.
        @{ Name = 'instance_tests'; Main = 'tests\test_instance.cpp'; Src = @() },
        # Education Play: version gate, placement and the one-shot click latch
        # are pure logic (no game link).
        @{ Name = 'education_tests'; Main = 'tests\test_education.cpp'; Src = @() }
    )

    # Resolve every test's source list first, so all test objects compile in
    # one parallel batch and sources shared between tests (log.cpp and
    # friends) are compiled once and reused, not rebaked per test.
    $resolved = @()
    $allTestSrc = @()
    foreach ($tc in $testCases) {
        $main = Join-Path $Root $tc.Main
        if (-not (Test-Path $main)) {
            Write-Host "`n[tests] skipped $($tc.Name) (no $main)" -ForegroundColor DarkGray
            continue
        }

        $srcList = @($main)
        foreach ($f in $tc.Src) {
            $full = Join-Path $Root $f
            # A listed source that does not exist is a build-script bug (a typo
            # or a renamed file). Silently skipping it only surfaces later as an
            # undefined-reference link error with no hint which file was meant.
            if (-not (Test-Path $full)) {
                throw "$($tc.Name): listed source not found: $f"
            }
            $srcList += $full
        }

        $resolved += [pscustomobject]@{
            Name    = $tc.Name
            SrcList = $srcList
            MinHook = [bool]$tc.MinHook
        }
        $allTestSrc += $srcList
    }

    Write-Host "`n[tests] $($resolved.Count) test executable(s)" -ForegroundColor Yellow
    $script:TestFailures = @()
    $uniqueSrc = @($allTestSrc | Sort-Object -Unique)
    $testJobs = @(New-CompileJobs -Sources $uniqueSrc -Kind 'tests')
    $jobBySrc = @{}
    foreach ($job in $testJobs) { $jobBySrc[$job.Src] = $job }
    Invoke-CompileBatch -Label 'tests' -Jobs $testJobs -Flags $CxxFlagsTests -StampName 'tests' `
        -ExtraStamp (@('-static', '-static-libgcc', '-static-libstdc++') + $SysLibs)

    foreach ($tc in $resolved) {
        $outExe = Join-Path $OutDir "$($tc.Name).exe"
        # Only the MinHook smoke test needs the static MinHook objects; the other
        # tests never call MH_* and stay exactly as cheap to link as before.
        $extraObjs = @()
        if ($tc.MinHook) { $extraObjs = @(Build-MinHookObjects) }

        # $SysLibs is required: the client layer now includes the feedback overlay
        # (overlay.cpp), which uses gdi32 (CreateFontW / TextOutW / BitBlt). Without
        # it the client-layer tests fail to LINK, which looks like a missing symbol
        # rather than a missing library.
        $linkArgs = @('-std=c++23', '-m64') + $Warn + $Opt +
                    @('-static', '-static-libgcc', '-static-libstdc++',
                      "-o`"$outExe`"")
        $inputs = @($tc.SrcList | ForEach-Object { $jobBySrc[$_].Obj }) + $extraObjs

        Write-Host "`n[tests] $outExe" -ForegroundColor Yellow
        Invoke-Link -Label $tc.Name -Out $outExe -Inputs $inputs -LinkArgs $linkArgs `
            -TrailingArgs $SysLibs -RspName "$($tc.Name).rsp"

        # Run it. `-Target tests` builds AND runs, so a green build cannot hide a
        # failing test; a non-zero exit fails the whole build.
        & $outExe
        if ($LASTEXITCODE -ne 0) {
            $script:TestFailures += "$($tc.Name) (exit $LASTEXITCODE)"
            Write-Host ("      FAILED -> {0}" -f $outExe) -ForegroundColor Red
        } else {
            Write-Host "      passed" -ForegroundColor Green
        }
    }

    if ($script:TestFailures.Count -gt 0) {
        throw ("tests failed: " + ($script:TestFailures -join ", "))
    }
    Write-Host "`n[tests] all test executables passed" -ForegroundColor Green
}

Write-Host "`nbuild complete." -ForegroundColor Cyan
