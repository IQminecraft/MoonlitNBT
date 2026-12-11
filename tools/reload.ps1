# reload.ps1 - inject / eject / cycle the client WITHOUT restarting the game.
#
# WHY
# ---
# A DLL can only be injected once: `LoadLibraryW` on an already-loaded module
# returns the existing handle and does NOT re-run DllMain, so a re-inject keeps the
# OLD code running. That produced convincing but meaningless results -- the log
# looked "stale" because the resident DLL still held a handle to a deleted file.
#
# The client can eject itself (F10, or its `MoonlitEject` export), which removes
# every hook, destroys its overlay window and unregisters its window class before
# letting go of the module. That makes the development loop:
#
#     build  ->  reload.ps1 cycle  ->  test
#
# instead of a ~40 s game restart each time.
#
# INJECTOR
# --------
# No injector is bundled here. Pass any injector that accepts
#     inject|eject <dll> <pid>
# with -InjectorPath, or set the MOONLIT_INJECTOR environment variable.
#
# usage:
#   pwsh -File reload.ps1 cycle  -InjectorPath C:\path\to\injector.exe
#   pwsh -File reload.ps1 inject -InjectorPath C:\path\to\injector.exe
#   pwsh -File reload.ps1 eject  -InjectorPath C:\path\to\injector.exe
#   pwsh -File reload.ps1 status
param(
    [ValidateSet('cycle', 'inject', 'eject', 'status')]
    [string]$Mode = 'cycle',
    [string]$InjectorPath = $env:MOONLIT_INJECTOR,
    [string]$DllPath,
    [string]$LogPath
)

$ErrorActionPreference = 'Stop'

# Repository root = the parent of this script's directory. Nothing absolute is
# baked in, so the checkout can live anywhere.
$root = Split-Path -Parent $PSScriptRoot
if (-not $DllPath) { $DllPath = Join-Path $root 'build\Release\MoonlitNBT.dll' }

# The client writes its log next to the GAME EXE; when that directory is not
# writable it falls back to %TEMP%. Print whichever exists so `status`/`inject`
# never ends with a "file not found" error after a successful injection.
function Resolve-Log {
    if ($LogPath -and (Test-Path -LiteralPath $LogPath)) { return $LogPath }
    if ($LogPath) { return $null }
    $tmp = Join-Path $env:TEMP 'MoonlitNBT.log'
    if (Test-Path -LiteralPath $tmp) { return $tmp }
    return $null
}
function Show-LogTail([int]$lines) {
    $p = Resolve-Log
    if (-not $p) { Write-Host '(log not found yet; pass -LogPath if it lives elsewhere)'; return }
    Write-Host "`n--- $p (tail) ---"
    Get-Content -LiteralPath $p -Tail $lines
}

if ($Mode -ne 'status') {
    if (-not $InjectorPath -or -not (Test-Path -LiteralPath $InjectorPath)) {
        throw 'Injector not found. Pass -InjectorPath <injector.exe> (not included in this repo).'
    }
    if (-not (Test-Path -LiteralPath $DllPath)) {
        throw "DLL not found: $DllPath (build it first: pwsh -File build.ps1 -Target dll)"
    }
}

$p = Get-Process -Name 'Minecraft.Windows' -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $p) { throw 'Minecraft is not running; start it first' }
Write-Host "game pid = $($p.Id)"

function ModuleLoaded {
    $p = Get-Process -Name 'Minecraft.Windows' -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $p) { return $false }
    # `Modules` can throw for a protected process; fall back to "unknown".
    try {
        return [bool]($p.Modules | Where-Object { $_.ModuleName -eq 'MoonlitNBT.dll' })
    } catch {
        return $null
    }
}

switch ($Mode) {
    'status' {
        $m = ModuleLoaded
        if ($m -eq $null) { Write-Host 'loaded: unknown (cannot enumerate modules)' }
        elseif ($m)       { Write-Host 'loaded: YES' }
        else              { Write-Host 'loaded: no' }
        Show-LogTail 6
    }

    'inject' {
        & $InjectorPath inject $DllPath $p.Id
        if ($LASTEXITCODE -ne 0) { throw 'inject failed' }
        Start-Sleep -Seconds 3
        Show-LogTail 6
    }

    'eject' {
        & $InjectorPath eject $DllPath $p.Id
        if ($LASTEXITCODE -ne 0) { throw 'eject failed' }
        Start-Sleep -Seconds 1
        Show-LogTail 4
    }

    'cycle' {
        # Eject first so the module really leaves; then load the new build. A
        # `cycle` where the module was never loaded simply injects.
        Write-Host '--- eject ---'
        & $InjectorPath eject $DllPath $p.Id
        if ($LASTEXITCODE -ne 0) { throw 'eject failed' }
        Start-Sleep -Milliseconds 800

        Write-Host '--- inject ---'
        & $InjectorPath inject $DllPath $p.Id
        if ($LASTEXITCODE -ne 0) { throw 'inject failed' }
        Start-Sleep -Seconds 3

        Write-Host "`n--- log tail (a fresh startup proves the NEW build loaded) ---"
        Show-LogTail 8
    }
}
