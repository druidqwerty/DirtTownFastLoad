# Dirt Town: Fast Load v1.0.2 · Windows x64 · staging5

## Русский

- Обновлены все 17 AOB-сигнатур и прологов под ветку **`staging5`** (`Dirt Town 0.2.0 d92831bb5c11`, build `20263610013`, Steam `buildid 27700264`, `dirttown.exe` `31951640 B`). ABI игры и формат `data.pack` не изменились.
- Ужесточены шаблоны поиска от ложных совпадений: `read_asset` (48-байтный якорь со смещением `+0x05`, отсекает близнеца `0x01276AF0` и поддерживает `0xE9`-перехват `dxgi.dll`), `data_stamp_compute` (24 Б), `ensure_mod_pictures` (28 Б) и `load_skin_mesh` (40 Б); обновлены прологи `ground_scan` (`sub rsp, 0x4f8`, 19 Б) и `backdrop_build` (15 Б).
- В `tests/test_fast_load.cpp` добавлен флаг `--skip-game-exe` (наравне с `--ci` и `CI`) и обновлены все 17 ожидаемых RVA под `staging5`.

**Обновление:** переключите **Dirt Town** в Steam на ветку **`staging5`** (`buildid 27700264`) и закройте игру. Из `DirtTownFastLoad-v1.0.2-win64.zip` замените только `WinPixEventRuntime.dll` от Fast Load рядом с `dirttown.exe`. Настройки можно оставить. Для удаления уберите эту DLL при закрытой игре. В архив входят лицензии проекта и MinHook.

**Проверка:** Release x64 (MSVC + Ninja, `/MT /W4 /WX /Brepro`, только импорт `KERNEL32.dll`, 3 экспорта PIX). Пройдены `ctest` (`CI=true`), `--skip-game-exe`, полный прогон на реальном `dirttown.exe` (`staging5`: 7/7 групп тестов, 17/17 сигнатур и симуляция перехвата `dxgi.dll`) и изолированный фоновый запуск `staging5` до главного меню вместе с `VERSION.dll`, `dxgi.dll` и `WINMM.dll` (`read_asset` цепочкой поверх `dxgi.dll`, `PackMmap` `data.pack`, 10/10 хуков за ~215 мс, Save-Guard 40/40 без изменений). Кооператив и замеры скорости на `staging5` не выполнялись. Для проверки неподписанной DLL сравните SHA-256 с `SHA256SUMS.txt` соответствующего релиза и при необходимости найдите его на [VirusTotal](https://www.virustotal.com/gui/home/search). Прокси-DLL может вызывать эвристические предупреждения.

© 2026 druidqwerty. Лицензия MIT.

## English

- Updated all 17 AOB signatures and prologues for the **`staging5`** branch (`Dirt Town 0.2.0 d92831bb5c11`, build `20263610013`, Steam `buildid 27700264`, `dirttown.exe` `31951640 B`). Game ABI and `data.pack` format are unchanged.
- Hardened patterns against false matches: `read_asset` (48-byte anchor at `+0x05`, rejecting twin `0x01276AF0` and tolerating `dxgi.dll` `0xE9` hook), `data_stamp_compute` (24 B), `ensure_mod_pictures` (28 B), and `load_skin_mesh` (40 B); updated prologues for `ground_scan` (`sub rsp, 0x4f8`, 19 B) and `backdrop_build` (15 B).
- Added `--skip-game-exe` alongside `--ci` / `CI` in `tests/test_fast_load.cpp` and updated all 17 expected `staging5` RVAs.

**Update:** switch **Dirt Town** in Steam to **`staging5`** (`buildid 27700264`) and close the game. Replace only Fast Load's `WinPixEventRuntime.dll` beside `dirttown.exe` from `DirtTownFastLoad-v1.0.2-win64.zip`. Keep your settings. Remove this DLL with the game closed to uninstall. The archive includes the project and MinHook licenses.

**Verification:** Release x64 (MSVC + Ninja, `/MT /W4 /WX /Brepro`, `KERNEL32.dll`-only imports, 3 PIX exports). Passed `ctest` (`CI=true`), `--skip-game-exe`, full run against real `staging5` `dirttown.exe` (7/7 test groups, 17/17 signatures, simulated `dxgi.dll` `0xE9` hook chaining on `read_asset`), and an isolated background `staging5` launch to the main menu alongside `VERSION.dll`, `dxgi.dll`, and `WINMM.dll` (chained on `read_asset`, `PackMmap` mapped `data.pack`, 10/10 hooks in ~215 ms, Save-Guard 40/40 unchanged). Co-op and speed benchmarks were not re-run on `staging5`. Unsigned proxy DLLs may trigger heuristic alerts. Compare the file's SHA-256 with the matching release's `SHA256SUMS.txt` and look it up on [VirusTotal](https://www.virustotal.com/gui/home/search) if needed.

© 2026 druidqwerty. MIT License.
