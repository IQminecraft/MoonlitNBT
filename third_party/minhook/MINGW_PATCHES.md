# MinHook under MinGW-w64 — vendoring notes and patches

MinHook is vendored **unmodified**. This file records where it came from, what
was done to make it build with this repo's toolchain, and — explicitly — that
**no source patch was required**. If that ever changes, every edit gets a row in
the patch log below.

## Provenance

| | |
|---|---|
| Upstream | <https://github.com/TsudaKageyu/minhook> |
| Version | `v1.3.3` (current stable release) |
| Commit | `9fbd087432700d73fc571118d6a9697a36443d88` |
| Archive | <https://github.com/TsudaKageyu/minhook/archive/refs/tags/v1.3.3.zip> |
| Archive SHA-256 | `7C20D5101B50FB83296F3A3EE3889B0FB52A969C445FE41BC6F810853CC271B7` |
| Vendored on | 2026-12-10 |
| License | BSD 2-Clause, `LICENSE.txt` (Copyright (C) 2009-2017 Tsuda Kageyu) |

Files are byte-identical to the upstream archive. Verify with:

```powershell
Get-FileHash -Algorithm SHA256 third_party\minhook\src\hook.c
```

## Patch log

**None. MinHook 1.3.3 compiles cleanly, with zero warnings, as C with
`g++.exe` from MinGW-w64.** No `__declspec(selectany)` replacement, no extra
`<windows.h>` include, no ABI shim, no behavior change, no `#ifdef` surgery.

Reproduce the standalone compile check (the same flags `build.ps1` uses):

```powershell
$gxx = 'g++.exe'   # MinGW-w64 g++ on PATH
$dst = 'third_party\minhook'
foreach ($f in 'hook', 'buffer', 'trampoline', 'hde\hde64') {
    & $gxx -x c -std=c11 -m64 -O2 -DNDEBUG -DWIN32_LEAN_AND_MEAN -DNOMINMAX `
           -D_WIN32_WINNT=0x0601 -fno-strict-aliasing -Wall -Wextra `
           -I "$dst\include" -I "$dst\src" -c "$dst\src\$f.c" -o "$env:TEMP\$($f -replace '.*\\','').o"
}
```

Result on g++ 16.2.0 (`x86_64-posix-seh-rev1`): all four files exit 0, no
diagnostics.

### Why this version needed nothing

The MinGW problems people usually hit on MinHook are from older releases:

* **`__declspec(selectany)` on globals** (old `hook.c` had
  `MH_STATUS g_...` style globals with `selectany`). 1.3.3 replaced that with a
  single file-local `g_hHeap` / `g_hooks` pair inside `hook.c`, so the GCC
  complaint about `selectany` on non-static data cannot arise.
* **Missing `<windows.h>`** — 1.3.3's `hook.c`, `buffer.c` and `trampoline.c`
  already include `<windows.h>` (and `hook.c` includes `<tlhelp32.h>`), so the
  `HANDLE` / `LPVOID` declarations are all present.

`-D_WIN32_WINNT=0x0601` is passed defensively from `build.ps1` so the
thread/toolhelp declarations are pinned to Windows 7+ instead of the MinGW
default; the sources also compile without it.

## Deviations from the requested file list

The task listed `src/thread.c`, `src/thread.h`. **Those files do not exist in
MinHook 1.3.3** — thread freezing (`EnumerateThreads`, `SuspendThreads`,
`CreateToolhelp32Snapshot`, `SuspendThread`) is implemented directly inside
`src/hook.c`. `thread.c` / `thread.h` existed in the 1.2.x series and were
merged away upstream. They were not fabricated; nothing is missing.

Two additions to the requested set, both required to compile:

| File | Why it is here |
|---|---|
| `src/hde/pstdint.h` | `hde64.h` includes it unconditionally. Without it `hde64.c` and `trampoline.c` do not compile. |
| `AUTHORS.txt` | Upstream attribution that ships next to `LICENSE.txt`; BSD-2 requires preserving the copyright notice. |

`src/hde/hde32.c` / `hde32.h` are **not** vendored: on x64,
`trampoline.c` selects `hde64` (`#if defined(_M_X64) || defined(__x86_64__)`);
the `hde32` branch is the `#else` and is dead code here. `table64.h` *is*
needed — `hde64.c` includes it.

## How the build uses it

`build.ps1` → `Build-MinHookObjects` compiles these four files as **C**
(`-x c`, because the driver is `g++.exe`) into `build/<Config>/obj/minhook/*.o`
and returns the object paths. The DLL link line and the `minhook_tests` test
both pass those `.o` files directly to `g++.exe`: static linking, no import
library, no `MinHook.dll` to ship. `objdump -p build/Release/MoonlitNBT.dll`
confirms the import table has no MinHook entry.

Symbols stay unmangled in the objects (`nm` shows `T MH_Initialize`,
`T MH_CreateHook`, ...), which is what `extern "C"` in `MinHook.h` expects from
C++ callers such as `src/core/funchook.cpp`.
