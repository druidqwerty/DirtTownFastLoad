[![Support on Boosty](https://raw.githubusercontent.com/druidqwerty/DirtTownFastLoad/bc9911cd1192338d7f2a9860a33c5fb4f5f32e2d/docs/banner.png)](https://boosty.to/lrgpp)

Free and open source. The code is written by an AI; the direction, the testing and the time are mine. If the mod made your game better: [support on Boosty](https://boosty.to/lrgpp).

# Dirt Town: Fast Load (`v1.0.2`)

**v1.0.2 · Dirt Town (`AppID 5275590`, `staging5`) · Native C++17 Loading & Mod-Thumbnail Accelerator (`WinPixEventRuntime.dll`)** — [Русский](#русский)

---

## English

**Dirt Town: Fast Load** is a standalone native C++17 loading-screen, startup, and mod-thumbnail accelerator for **Dirt Town** — built for heavy Workshop mod lists and designed to run alongside **Mod Economy (`VERSION.dll`)**, **Dirt Town Radio (`WINMM.dll`)**, and **Character Skins Pack (`dxgi.dll`)**.

**v1.0.2:** Updated all 17 AOB signatures and prologues for **`staging5`** (`Dirt Town 0.2.0 d92831bb5c11`, build `20263610013`, Steam `buildid 27700264`, `dirttown.exe` `31951640 B`). Hardened `read_asset` (48-byte anchor rejecting twin `0x01276AF0`), `data_stamp_compute` (24 B), `ensure_mod_pictures` (28 B), and `load_skin_mesh` (40 B) against false matches, and added `--skip-game-exe` to `test_fast_load.exe`. ABI and `data.pack` format are unchanged.

> **Required Game Build (`Staging 5`):** Targets the **`staging5`** test branch in Steam (`Dirt Town 0.2.0 d92831bb5c11`, Steam `buildid 27700264`): right-click **Dirt Town** → **Properties...** → **Game Versions & Betas** → select **`staging5`** (no access code needed). Other builds are not supported.

### Previous v1.0.0 measurements (62 Mods / 271 Items)
- **Mod preview rendering (`ensure_mod_pictures`):** **~4× faster** fresh thumbnail rendering (`18` new previews in `5.08 s` ≈ `282 ms/item` vs `~1.1–1.4 s/item` vanilla) + **instant hardlink reuse** across mod-pack updates whenever an item's visual files (`.toml`, `.mesh`, `.coarse`, textures) did not change (audio/script/sibling-vehicle edits no longer trigger full-pack re-renders).
- **Startup `data_stamp` hash (`4.63 s → < 1 ms`):** caches the exact vanilla co-op data fingerprint on disk after the first run and checks tracked metadata for `dirttown.exe`, `data.pack`, `dxgi.dll`, `character_skins/skins.toml`, or `VERSION.dll`.
- **Scene & menu loading:** eliminates 4 synchronous read-only GPU ground probe/scan readback stalls per site load (72 GPU stalls skipped during 18 previews alone), maps `data.pack` (`310 MB`) once into RAM with 64-bit XOR decoding, and caches immutable pack assets + decoded RGBA8 textures in bounded RAM LRU caches.

### What It Speeds Up
- **Per-item mod picture cache + fast capture (`mod_pictures_mode = "fast"`):**
  - Tracks per-item visual FNV-1a hashes in `mod-pictures/fast_load_pic_index.toml` and reuses unchanged JPEGs via `CreateHardLinkW` (fallback `CopyFileW`), with zero disk re-hashing on warm runs.
  - Scales thumbnail capture from vanilla `2560×1440` to `1280×720` (2× SSAA for the saved `640×360` JPEG; Workshop upload previews outside `ensure_mod_pictures` stay full `2560×1440`).
  - Reduces thumbnail settle ticks from `120` to `25` in memory (`ui/picture.toml`) without editing game files.
  - Skips off-screen avatar mesh & outfit loading during item thumbnail capture (`skip_picture_avatar = true`).
  - Optional `mod_pictures_mode = "skip"` mode skips thumbnail generation completely (game cleanly renders placeholders), or `"vanilla"` leaves thumbnail generation untouched.
- **Memory-mapped `data.pack` reader (`PackMmap`):** read-only `MapViewOfFile` + aligned 64-bit XOR decryption, eliminating per-read `fopen/fseek/fread/fclose`.
- **Bounded RAM LRU caches:** caches immutable `data.pack` assets (`192 MB`) and decoded RGBA8 textures (`128 MB`). Mutable user paths (`saves/`, `mods/`, `workshop-mods/`, `AppData`, loose overrides) are never cached as immutable.
- **Startup `data_stamp` disk cache:** stored in `fast_load_data_stamp.cache` with full fingerprint validation and integrity hash.
- **Skip non-dump GPU ground diagnostics:** skips read-only `ground_probe` (`init`/`start`) and `ground_scan` GPU→CPU readbacks while preserving manual `dump` calls.

### Installation
- **Steam Workshop (Guide-Only Page):** [Dirt Town: Fast Load (`3864281015`)](https://steamcommunity.com/sharedfiles/filedetails/?id=3864281015) *(per Dirt Town Steam Workshop rules, `.dll` files are hosted on GitHub Releases rather than the Workshop).*
- **Option 1 — 1-Click Installer (Recommended):**
  1. Download the plain-text **[`DirtTownModInstaller.bat`](https://github.com/druidqwerty/DirtTownModInstaller/releases/latest)** (`v2.2.0+`) and run it.
  2. Select **`Dirt Town: Fast Load`** — it checks `staging5`, backs up saves, verifies `SHA256SUMS.txt`, and installs/updates `WinPixEventRuntime.dll`.
- **Option 2 — Manual Installation:**
  1. Switch **Dirt Town** to the **`staging5`** branch in Steam.
  2. Download `DirtTownFastLoad-v1.0.2-win64.zip` from **[GitHub Releases](https://github.com/druidqwerty/DirtTownFastLoad/releases/latest)**.
  3. Copy **`WinPixEventRuntime.dll`** into your Dirt Town game folder right next to **`dirttown.exe`** (e.g. `...\Steam\steamapps\common\Dirt Town\`).
  4. Launch the game. On first run, `fast_load_config.toml` and `dirttown_fast_load.log` are created next to `dirttown.exe`.
- **Uninstall:** Remove via `DirtTownModInstaller.bat` or delete `WinPixEventRuntime.dll` (and optionally `fast_load_config.toml`, `fast_load_data_stamp.cache`, and `dirttown_fast_load.log`).

### Configuration (`fast_load_config.toml`)
Auto-created next to `dirttown.exe` on first launch:
- `enabled = true` — master switch.
- `enable_pack_mmap = true` — memory-mapped 64-bit XOR `data.pack` reader.
- `enable_asset_cache = true` / `asset_cache_mb = 192` — immutable asset RAM LRU budget (`16..1024` MB).
- `enable_image_cache = true` / `image_cache_mb = 128` — decoded RGBA8 image RAM LRU budget (`16..1024` MB).
- `enable_data_stamp_cache = true` — validated `data_stamp` disk cache.
- `enable_skip_gpu_diagnostics = true` — skip non-dump GPU ground probe/scan stalls.
- `mod_pictures_mode = "fast"` — `"fast"` (accelerated + per-item cache), `"skip"` (skip previews), or `"vanilla"`.
- `enable_pic_per_item_cache = true` — reuse unchanged mod item JPEGs by visual hash.
- `picture_render_width = 1280` — 16:9 thumbnail render width (`640..2560`, rounded to multiple of `32`).
- `picture_settle_ticks = 25` — physics settle ticks per thumbnail (`10..120`, vanilla `120`).
- `skip_picture_avatar = true` — skip off-screen avatar mesh & outfits during thumbnail capture.
- `verbose_log = false` — enable detailed debug logging in `dirttown_fast_load.log`.

### Save-Guard and co-op
- Never edits `data.pack` or game saves, and never alters gameplay simulation, vehicle physics, economy, or network packets.
- Offline Release build passed all 7 test groups and 17/17 AOB signatures (with simulated `dxgi.dll` `0xE9` JMP tolerance) against real `staging5` `dirttown.exe` (`31951640 B`). Live game startup, co-op, and speed benchmarks were not re-run for `v1.0.2`. Restart after updates. The startup cache compares metadata and pack edges, not every byte. For troubleshooting, set `enable_data_stamp_cache = false`.

### Security & Transparency
- **Separate proxy slot:** `WinPixEventRuntime.dll` provides three PIX marker exports without replacing `VERSION.dll`, `WINMM.dll` or `dxgi.dll`. Do not overwrite a different proxy with the same name.
- **Minimal static imports:** compiled with static CRT (`/MT`) and strictly **`KERNEL32.dll`-only** Windows imports (verified in CI by `test_fast_load.exe`), zero obfuscation, zero network code. Full proxy/entry source: [`src/winpix_exports.cpp`](src/winpix_exports.cpp), [`src/winpix.def`](src/winpix.def), [`src/dllmain.cpp`](src/dllmain.cpp).
- **Verifiable public builds:** every release is compiled publicly on GitHub Actions (`windows-latest`) with automated unit tests, `SHA256SUMS.txt`, and cryptographic **SLSA Build Provenance** (`actions/attest-build-provenance@v2`). Some antivirus heuristics can flag unsigned native DLLs — you can verify provenance with `gh attestation verify` or compile directly from source. Check the release SHA-256 on [VirusTotal](https://www.virustotal.com/gui/home/search). MinHook: see `MinHook.LICENSE.txt` in the archive.

### Build from Source
Requires Windows x64, Visual Studio 2022+ (MSVC C++17), CMake 3.20+, and Ninja:
```pwsh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

### My Mods for Dirt Town
- **[Dirt Town Mod Installer](https://github.com/druidqwerty/DirtTownModInstaller/releases/latest)** — Plain-text `.bat` installer & repair utility for my Dirt Town mods.
- **[Dirt Town: Mod Economy](https://steamcommunity.com/sharedfiles/filedetails/?id=3862247526)** — Paid Forward Station shop for modded machinery, Economy Panel, Sell, Test Drive & co-op sync.
- **[Dirt Town: Character Skins Pack](https://steamcommunity.com/sharedfiles/filedetails/?id=3862873969)** — 40 procedural 3D crew outfits + adaptive HiDPI `F8` Wardrobe & co-op skin sync.
- **[Dirt Town Radio](https://steamcommunity.com/sharedfiles/filedetails/?id=3862616563)** — Synchronized in-cab Yandex Music radio for solo and co-op.
- **[Mercedes-Benz G 350 d | Station Wagon 4.5 Pack](https://steamcommunity.com/sharedfiles/filedetails/?id=3862313240)** — W464 G 350 d expedition & utility vehicles.

Copyright (c) 2026 druidqwerty. MIT License.

---

## Русский

Бесплатно, исходники открыты. Код пишет нейросеть, а с меня — постановка задач, тесты и время. Если мод сделал игру лучше: [поддержать на Boosty](https://boosty.to/lrgpp).

**Dirt Town: Fast Load** — нативный C++17-ускоритель запуска, загрузки карт и генерации превью модов для **Dirt Town**. Сделан для больших сборок из Мастерской и рассчитан на работу с **Mod Economy (`VERSION.dll`)**, **Dirt Town Radio (`WINMM.dll`)** и **Character Skins Pack (`dxgi.dll`)**.

**v1.0.2:** обновлены все 17 AOB-сигнатур и прологов под ветку **`staging5`** (`Dirt Town 0.2.0 d92831bb5c11`, build `20263610013`, Steam `buildid 27700264`, `dirttown.exe` `31951640 B`). Ужесточены шаблоны `read_asset` (48-байтный якорь отсекает близнеца `0x01276AF0`), `data_stamp_compute` (24 Б), `ensure_mod_pictures` (28 Б) и `load_skin_mesh` (40 Б), добавлен флаг `--skip-game-exe` в `test_fast_load.exe`. ABI и формат `data.pack` не изменились.

> **Обязательный билд игры («Staging 5»):** предназначен для ветки **`staging5`** в Steam (`Dirt Town 0.2.0 d92831bb5c11`, Steam `buildid 27700264`): ПКМ по **Dirt Town** → **Свойства...** → **Версии и бета-версии** → выбрать **`staging5`** (код доступа не нужен). Другие сборки не поддерживаются.

### Замеры предыдущей версии v1.0.0 (62 мода / 271 позиция)
- **Генерация превью модов (`ensure_mod_pictures`):** ускорение рендера новых картинок **в ~4 раза** (`18` новых превью за `5,08 с` ≈ `282 мс/шт.` против ванильных `~1,1–1,4 с/шт.`) + **мгновенное переиспользование через hardlink** при обновлении мод-паков, если визуальные файлы конкретной машины (`.toml`, `.mesh`, `.coarse`, текстуры) не менялись (правка звуков, скриптов или соседней техники больше не вызывает перерендер всего пака).
- **Хэш `data_stamp` при хосте/входе (`4,63 с → < 1 мс`):** сохраняет точный ванильный хэш данных на диск и проверяет отслеживаемые параметры `dirttown.exe`, `data.pack`, `dxgi.dll`, `character_skins/skins.toml` или `VERSION.dll`.
- **Загрузка площадок и меню:** убирает 4 синхронные read-only GPU-пробы грунта на каждую загрузку (72 простоя GPU снято только на 18 превью), держит `data.pack` (`310 МБ`) отображённым в памяти с 64-битным XOR и кэширует неизменяемые ассеты и декодированные PNG в ОЗУ.

### Что ускоряет мод
- **Попредметный кэш превью + быстрый захват (`mod_pictures_mode = "fast"`):**
  - Ведёт индекс визуальных FNV-1a хэшей в `mod-pictures/fast_load_pic_index.toml`, подставляет неизменённые JPEG через `CreateHardLinkW` (или копирование) и не перехэширует диск на тёплых запусках.
  - Снижает разрешение захвата превью с `2560×1440` до `1280×720` (2× SSAA для итоговых `640×360`; превью для загрузки в Workshop вне `ensure_mod_pictures` остаются `2560×1440`).
  - Сокращает тики стабилизации физики со `120` до `25` в памяти (`ui/picture.toml`) без правки файлов игры.
  - Пропускает загрузку невидимого в кадре аватара и нарядов во время съёмки превью (`skip_picture_avatar = true`).
  - Опционально доступны режимы `mod_pictures_mode = "skip"` (мгновенный пропуск превью с аккуратной заглушкой игры) и `"vanilla"`.
- **Memory-mapped чтение `data.pack` (`PackMmap`):** однократный `MapViewOfFile` (read-only) + 64-битная XOR-расшифровка вместо повторных `fopen/fseek/fread/fclose`.
- **Ограниченные LRU-кэши в ОЗУ:** неизменяемые ассеты `data.pack` (`192 МБ`) и декодированные RGBA8-текстуры (`128 МБ`). Сохранения, моды, Workshop и файлы редактора карт никогда не кэшируются как неизменяемые.
- **Дисковый кэш `data_stamp`:** хранится в `fast_load_data_stamp.cache` с проверкой целостности и зависимостей.
- **Пропуск диагностических GPU-проб грунта:** отключает `ground_probe` (`init`/`start`) и `ground_scan`, сохраняя явный режим `dump`.

### Установка
- **Steam Workshop (текстовая страница-гайд):** [Dirt Town: Fast Load (`3864281015`)](https://steamcommunity.com/sharedfiles/filedetails/?id=3864281015) *(по правилам Мастерской Steam для Dirt Town файлы `.dll` размещаются на GitHub Releases, а не в Workshop).*
- **Способ 1 — Единый установщик в 1 клик (рекомендуется):**
  1. Скачайте текстовый скрипт **[`DirtTownModInstaller.bat`](https://github.com/druidqwerty/DirtTownModInstaller/releases/latest)** (`v2.2.0+`) и запустите его.
  2. Выберите **`Ускоритель загрузки (Fast Load)`** — установщик проверит ветку `staging5`, сделает бэкап сейвов, сверит `SHA256SUMS.txt` и установит/обновит `WinPixEventRuntime.dll`.
- **Способ 2 — Вручную:**
  1. Переключите **Dirt Town** на ветку **`staging5`** в Steam.
  2. Скачайте `DirtTownFastLoad-v1.0.2-win64.zip` из **[GitHub Releases](https://github.com/druidqwerty/DirtTownFastLoad/releases/latest)**.
  3. Скопируйте **`WinPixEventRuntime.dll`** в папку с игрой рядом с **`dirttown.exe`** (например, `...\Steam\steamapps\common\Dirt Town\`).
  4. Запустите игру — при первом запуске рядом с `dirttown.exe` появятся `fast_load_config.toml` и лог `dirttown_fast_load.log`.
- **Удаление:** удалите через `DirtTownModInstaller.bat` или уберите `WinPixEventRuntime.dll` (и при желании `fast_load_config.toml`, `fast_load_data_stamp.cache` и `dirttown_fast_load.log`).

### Безопасность, кооп и прозрачность
- **Save-Guard:** мод не правит сохранения и сетевой протокол. Офлайн-сборка `v1.0.2` прошла все 7 групп тестов и 17/17 AOB-сигнатур (включая симуляцию `dxgi.dll` `0xE9` JMP) на реальном `dirttown.exe` (`staging5`, `31951640 B`). Живой запуск, кооператив и замеры скорости на `staging5` не выполнялись. После обновления перезапустите игру. Кэш запуска сверяет метаданные и края пака, а не каждый байт. Для диагностики задайте `enable_data_stamp_cache = false`.
- **Отдельная DLL:** `WinPixEventRuntime.dll` предоставляет три метки PIX и не заменяет `VERSION.dll`, `WINMM.dll` или `dxgi.dll`. Не перезаписывайте одноимённую DLL другого мода.
- **Минимальные зависимости и открытая сборка:** статический CRT (`/MT`), импорт строго только **`KERNEL32.dll`** (проверяется в CI), ноль обфускации, ноль сетевого кода. Исходники точки входа: [`src/winpix_exports.cpp`](src/winpix_exports.cpp), [`src/winpix.def`](src/winpix.def), [`src/dllmain.cpp`](src/dllmain.cpp). Каждый релиз публично собирается в GitHub Actions с `SHA256SUMS.txt` и криптографической аттестацией **SLSA Build Provenance** (`actions/attest-build-provenance@v2`). Неподписанные DLL иногда вызывают срабатывания эвристик антивирусов — подлинность бинарника проверяется через `gh attestation verify` или прямой сборкой из исходников. Проверить SHA-256 релиза: [VirusTotal](https://www.virustotal.com/gui/home/search). Лицензия MinHook в архиве: `MinHook.LICENSE.txt`.

### Сборка из исходников
Требуется Windows x64, Visual Studio 2022+ (MSVC C++17), CMake 3.20+ и Ninja:
```pwsh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

### Мои моды для Dirt Town
- **[Dirt Town Mod Installer](https://github.com/druidqwerty/DirtTownModInstaller/releases/latest)** — текстовый `.bat`-установщик и ремонт запуска для моих модов Dirt Town.
- **[Dirt Town: Mod Economy](https://steamcommunity.com/sharedfiles/filedetails/?id=3862247526)** — экономика для модовой техники, панель настроек, продажа, тест-драйв и кооп-синхронизация.
- **[Dirt Town: Character Skins Pack](https://steamcommunity.com/sharedfiles/filedetails/?id=3862873969)** — 40 процедурных 3D-образов, адаптивный HiDPI Гардероб `F8` и кооп-синхронизация скинов.
- **[Dirt Town Radio](https://steamcommunity.com/sharedfiles/filedetails/?id=3862616563)** — синхронизированное радио Яндекс Музыки в кабине для соло и коопа.
- **[Mercedes-Benz G 350 d | Пак Station Wagon 4.5](https://steamcommunity.com/sharedfiles/filedetails/?id=3862313240)** — внедорожники и спецверсии W464 G 350 d.

Copyright (c) 2026 druidqwerty. Лицензия MIT.
