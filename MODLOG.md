# MODLOG — Dirt Town: Fast Load

## v1.0.0 (2026-12-26)
- Initial native C++17 implementation compiled as a zero-conflict `WinPixEventRuntime.dll` proxy (`KERNEL32.dll`-only imports, `/MT /W4 /WX /utf-8 /Brepro`).
- Loader-lock-safe initialization: `OnProcessAttach` spawns a lightweight worker thread and defers all AOB scanning, I/O, and MinHook setup to `EnsureInitialized()` via `InitOnceExecuteOnce`.
- Implemented AOB resolution for all 17 verified Win64 targets in `dirttown.exe` with `dxgi.dll` (`read_asset` already hooked) coexistence support.
- Added memory-mapped `data.pack` reader with 64-bit XOR chunk decryption (`Hook_pack_read_raw`).
- Added bounded RAM LRU caches for immutable assets (`Hook_read_asset`) and decoded RGBA images (`Hook_decode_image`), using OOM-safe `AssignGameString` and strict immutability guards.
- Added validated disk cache for startup `data_stamp` (`Hook_data_stamp_compute`) fingerprinted against `dirttown.exe`, `data.pack`, `dxgi.dll`, `VERSION.dll`, and `character_skins/skins.toml`.
- Added GPU ground diagnostic probe/scan skip hooks (`Hook_ground_probe`, `Hook_ground_scan`) preserving explicit dump mode.
- Added `Fast` / `Skip` / `Vanilla` mod picture pipeline (`Hook_ensure_mod_pictures`, `Hook_take_mod_picture`, `Hook_backdrop_build`, `Hook_load_skin_mesh`) with per-item visual hash reuse (`fast_load_pic_index.toml`), virtual in-memory `ui/picture.toml` settle-tick patching, root-scoped `avatar.toml` stripping, 16:9 backdrop scaling, and avatar skin mesh skip.
- Added pre-MinHook `dxgi.dll` coexistence handshake in `InitOnceCallback` (waits up to 1500 ms with `character_skins/skins.toml` or 300 ms otherwise for `dxgi.dll` `0xE9` hook on `read_asset` + 25 ms settle) to avoid MinHook `Freeze()` / byte-0 scan races with Character Skins.
- Added offline CTest verification suite (`tests/test_fast_load.cpp`) covering PE audit, live DLL load/exports, real-binary AOB + `dxgi.dll` jump simulation, `PackMmap` XOR parity, LRU/immutability guards, `StampFingerprint` invalidation + trailing-line tamper rejection, `PicCache` visual hashing/warm-entry no-op/TOML transforms, and config parsing/clamping.
- Added GitHub Actions release & SLSA Build Provenance workflow (`.github/workflows/release.yml`).
- Live verified on Dirt Town `0.2.0` (`staging4`, alongside `VERSION.dll` + `WINMM.dll` + `dxgi.dll`): `10/10` hooks active in `166–185 ms`, clean `dxgi.dll` chaining (`40` skins intact), `VERSION.dll` (`24` hooks intact), `0` `sdl warn 9` / `0` GPU ground diagnostics, `start.toml` `700 -> 629 ms`, `main menu` `120.6 -> 97.6 ms`, `18` new mod thumbnails rendered in `5.08 s` (`~282 ms/item`, ~4x faster than vanilla), `data_stamp` cached cleanly, Save-Guard `20/20` SHA-256 PASS.
- Published guide-only Steam Workshop page `3864281015` (`README.txt` + `LICENSE` only, `visibility=0`, 2 pinned bilingual discussion threads `591824723218008213` / `591824723218008230`) and integrated into `DirtTownModInstaller v2.2.0` (`2026-12-27`).
