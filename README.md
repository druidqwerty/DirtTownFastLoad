[![Support on Boosty](https://raw.githubusercontent.com/druidqwerty/DirtTownFastLoad/bc9911cd1192338d7f2a9860a33c5fb4f5f32e2d/docs/banner.png)](https://boosty.to/lrgpp)

Free and open source. The code is written by an AI; the direction, the testing and the time are mine. If the mod made your game better: [support on Boosty](https://boosty.to/lrgpp).

# Dirt Town: Fast Load v1.1.0

**Windows x64 · Steam `staging5` · [Download](https://github.com/druidqwerty/DirtTownFastLoad/releases/latest) · [Русский](#русский)**

## English

Updating one machine in a vehicle pack shouldn't mean rendering every thumbnail again. Fast Load checks the visual files of each item, reuses matching pictures and speeds up new captures. It also maps the base archive read-only, caches immutable resources in RAM and skips non-dump GPU ground diagnostics.

**New in 1.1.0:** two more preview modes, shared asset checks, one fewer full-size memory copy on ordinary resource and texture cache hits, and optional full-file startup validation. Missing dependencies, broken JPEG structures, changed source images and damaged indexes no longer qualify for reuse. Existing game pictures and `.try` markers are not overwritten by the mod.

On 61 packs / 271 items, **checking a simulated pack update and reusing existing previews** took 0.75 s instead of 1.89 s (median of six passes per version). Unchanged prepasses took 3.75 ms vs 2.30 ms. These are cache operations, **not total game load time**. [Method and results](https://github.com/druidqwerty/DirtTownFastLoad/blob/v1.1.0/docs/BENCHMARK_1.1.0.md)

### Install or update

1. In Steam, right-click **Dirt Town → Properties → Game Versions & Betas → `staging5`**. Supported: Dirt Town 0.2.0 `d92831bb5c11`, Steam build `27700264`, AppID `5275590`. Close the game and back up your saves.
2. Choose **Fast Load** in the optional [Dirt Town Mod Installer v2.3.0+](https://github.com/druidqwerty/DirtTownModInstaller/releases/latest). **Or** get `DirtTownFastLoad-v1.1.0-win64.zip` and `SHA256SUMS.txt` from the [same release](https://github.com/druidqwerty/DirtTownFastLoad/releases/tag/v1.1.0), check the hashes and copy only `WinPixEventRuntime.dll` beside `dirttown.exe`. Replace only a previous Fast Load DLL, never another mod's file. Workshop subscriptions do **not** install this DLL.
3. Start the game. Settings and `dirttown_fast_load.log` appear in the game folder. An existing `fast_load_config.toml` is kept; edit the existing mode line or add a missing setting and restart. No manual cache deletion is needed. The v2 picture index rebuilds from current JPEGs on the first eligible pass; old index rows alone cannot restore pictures of an already changed revision.

### Choose how previews work

Set `mod_pictures_mode` to **one** of the following quoted values. Leave `enable_pic_per_item_cache = true` for automatic reuse and batch detection.

| Value | Behavior |
| --- | --- |
| `"fast"` | Default. Reuse matching images, then render missing ones at your settings (normally 1280×720, 25 settle ticks). |
| `"adaptive"` | Like fast. If at least 12 pictures still need rendering, cap this batch at 960×540 and 20 ticks. Lower custom limits win. Faster captures can be softer or less settled. |
| `"reuse"` | Reuse matching cached pictures **without starting new captures**. New or changed items may show placeholders. Switch back to fast or adaptive to fill gaps. |
| `"skip"` | Skip both reuse and new captures. |
| `"vanilla"` | Leave the entire preview pass to the game. Other load optimizations remain active. |

Existing pictures aren't regenerated just because you changed a setting. The saved picture stays 640×360; Workshop upload captures outside the preview pass keep their original resolution. With per-item caching off, adaptive falls back to the configured fixed settings and reuse acts like skip.

### Other settings and troubleshooting

- `picture_render_width = 1280` (640–2560, rounded to 32), `picture_settle_ticks = 25` (10–120), `skip_picture_avatar = true` (skip the off-screen avatar during capture only).
- `enable_pack_mmap = true`, `enable_asset_cache = true`, `enable_image_cache = true`. RAM budgets: `asset_cache_mb = 192`, `image_cache_mb = 128` (16–1024 each). In-flight readers can briefly retain evicted buffers. Loose mods, saves and virtual Character Skins files are excluded.
- `enable_data_stamp_cache = true` stores the **game's own** result. Default `full_stamp_validation = false` checks metadata, executable headers, both edges of `data.pack` and the skins manifest. Set it to `true` for a slower scan of every byte in the EXE, pack and tracked optional `dxgi.dll`, `VERSION.dll` and `character_skins/skins.toml`. Switching modes causes a fresh calculation. These are change detectors, not security checks. Restart after pack updates. Disable the stamp cache if diagnosing a co-op mismatch.
- `enable_skip_gpu_diagnostics = true` keeps explicit ground probe dumps. `verbose_log = true` adds diagnostics. `Previews` separates the estimated backlog from capture attempts and successes; `Preview I/O` shows shared reads and RAM hits. `enabled = false` disables all hooks after restart.

### Save-Guard, compatibility and verification

Safe to add to or remove from an existing save. Fast Load writes its own configuration, log and caches, not save data, gameplay rules or network packets. To uninstall, close the game and remove only the Fast Load DLL. Optionally remove its configuration, `fast_load_data_stamp.cache`, log and `mod-pictures/fast_load_pic_index.toml`. **Do not clear your profile or the entire pictures folder.**

Tested in isolated staging5 launches alone and with Mod Economy, Radio's DLL and Character Skins. The offline suite checks 17/17 signatures on the local EXE and runs all five policies with simulated engine callbacks. No live two-PC co-op test. Other game builds are not supported.

This unsigned native DLL can trigger antivirus heuristics. See the [entry point](https://github.com/druidqwerty/DirtTownFastLoad/blob/v1.1.0/src/dllmain.cpp), [three PIX exports](https://github.com/druidqwerty/DirtTownFastLoad/blob/v1.1.0/src/winpix_exports.cpp), [public build](https://github.com/druidqwerty/DirtTownFastLoad/actions) and [VirusTotal hash lookup](https://www.virustotal.com/gui/home/search). No obfuscation or network client. Only `KERNEL32.dll` is statically imported. ZIP, DLL and sums have GitHub Actions build provenance.

```powershell
Get-FileHash .\DirtTownFastLoad-v1.1.0-win64.zip -Algorithm SHA256
gh attestation verify .\DirtTownFastLoad-v1.1.0-win64.zip -R druidqwerty/DirtTownFastLoad
```

### Build and credits

Windows x64, MSVC C++17, CMake 3.20+, Ninja. In an x64 Developer PowerShell:

```powershell
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

Set `DIRTTOWN_EXE` for a custom path. `CI=true` skips only the installed-game signature test. Built with AI assistance (DeepSeek Harness / GPT-6.3 Astra). Includes [MinHook](https://github.com/TsudaKageyu/minhook) and [xxHash 0.8.4](https://github.com/Cyan4973/xxHash/releases/tag/v0.8.4) (header copyright © 2012–2023 Yann Collet, BSD-2-Clause); see `MinHook.LICENSE.txt` and `xxHash.LICENSE.txt` in the ZIP.

**My other Dirt Town mods:** [Mod Economy](https://github.com/druidqwerty/DirtTownModEconomy) · [Character Skins](https://github.com/druidqwerty/DirtTownCharacterSkins) · [Radio (preview)](https://github.com/druidqwerty/DirtTownRadio) · [G 350 d](https://github.com/druidqwerty/DirtTownG350d)

© 2026 druidqwerty. MIT License.

---

## Русский

[![Поддержать на Boosty](https://raw.githubusercontent.com/druidqwerty/DirtTownFastLoad/bc9911cd1192338d7f2a9860a33c5fb4f5f32e2d/docs/banner-ru.png)](https://boosty.to/lrgpp)

Бесплатно, исходники открыты. Код пишет нейросеть, а с меня — постановка задач, тесты и время. Если мод сделал игру лучше: [поддержать на Boosty](https://boosty.to/lrgpp).

**Dirt Town: Fast Load v1.1.0** ускоряет загрузку ресурсов и создание превью техники. Если в большом паке поменялась одна машина, мод проверит модели и текстуры каждой позиции и подставит готовые картинки для остальных. Архив игры открывается только для чтения, а повторно используемые ресурсы и текстуры остаются в оперативной памяти.

**Что нового:** два режима превью, проверка общих моделей без повторного чтения, на одну полную копию меньше при обычной выдаче ресурса или текстуры из кэша. Появилась полная сверка файлов при проверке кэша запуска. Мод не распространяет картинки с нарушенной структурой JPEG, изменённым содержимым или неполными зависимостями и не перезаписывает готовые превью и метки `.try` игры.

На стенде из 61 мода с 271 позицией **проверка обновления и подстановка готовых картинок** заняла 0,75 с вместо 1,89 с — медиана шести проходов на каждую версию. Когда всё уже на месте, проверка заняла 3,75 мс вместо 2,30 мс. Это замер кэша, **не времени запуска всей игры**. [Методика и результаты](https://github.com/druidqwerty/DirtTownFastLoad/blob/v1.1.0/docs/BENCHMARK_1.1.0.md)

### Установка и обновление

1. В Steam откройте **Dirt Town → Свойства → Версии и бета-версии → `staging5`**. Поддерживается Dirt Town 0.2.0 `d92831bb5c11`, сборка Steam `27700264`, Windows x64. Закройте игру и сделайте резервную копию сохранений.
2. Выберите **Fast Load** в [Dirt Town Mod Installer v2.3.0+](https://github.com/druidqwerty/DirtTownModInstaller/releases/latest). **Или** скачайте `DirtTownFastLoad-v1.1.0-win64.zip` и `SHA256SUMS.txt` из [одного релиза](https://github.com/druidqwerty/DirtTownFastLoad/releases/tag/v1.1.0), сверьте суммы и положите только `WinPixEventRuntime.dll` рядом с `dirttown.exe`. Заменяйте лишь прежнюю DLL Fast Load, не одноимённый файл другого мода. Подписка в Мастерской DLL **не устанавливает**.
3. После запуска рядом с игрой появятся настройки и журнал `dirttown_fast_load.log`. Старый `fast_load_config.toml` сохранится. Измените существующую строку режима или добавьте недостающую настройку и перезапустите игру. Чистить кэш вручную не нужно: новый индекс при первом подходящем проходе заново учтёт текущие JPEG. Из одного старого индекса восстановить картинки для уже сменившейся версии пака нельзя.

### Как выбрать режим превью

Укажите **одно** значение `mod_pictures_mode` в кавычках. Для повторного использования картинок и подсчёта очереди оставьте `enable_pic_per_item_cache = true`.

| Значение | Что произойдёт |
| --- | --- |
| `"fast"` | По умолчанию. Готовые картинки используются повторно, недостающие создаются с вашими настройками. Обычно это 1280×720 и 25 тиков стабилизации. |
| `"adaptive"` | Если после проверки осталось от 12 новых картинок, на эту партию — не более 960×540 и 20 тиков. Более низкие лимиты сохраняются. Картинки могут стать чуть мягче, техника — не до конца осесть. |
| `"reuse"` | Только готовые картинки, **без нового рендера**. Вместо новых и изменившихся машин могут появиться заглушки. Чтобы заполнить пропуски, верните `"fast"` или `"adaptive"`. |
| `"skip"` | Пропустить и проверку, и создание превью. |
| `"vanilla"` | Картинками занимается сама игра. Остальные ускорения продолжают работать. |

Смена настройки не пересоздаёт готовые картинки. Итоговый размер — 640×360, съёмка для публикации в Мастерской вне этого прохода остаётся в исходном разрешении. Если отключить попредметный кэш, `adaptive` использует фиксированные настройки, а `reuse` действует как `skip`.

### Другие настройки и диагностика

- `picture_render_width = 1280` (640–2560 с округлением до 32), `picture_settle_ticks = 25` (10–120), `skip_picture_avatar = true` (пропустить невидимого персонажа только при съёмке).
- `enable_pack_mmap = true`, `enable_asset_cache = true`, `enable_image_cache = true`. Лимиты кэшей в МБ: `asset_cache_mb = 192`, `image_cache_mb = 128` (каждый от 16 до 1024). Пока идёт чтение, вытесненный буфер может кратковременно оставаться в памяти. Сохранения, файлы модов и виртуальные скины не считаются неизменяемыми ресурсами.
- `enable_data_stamp_cache = true` сохраняет **результат самой игры**. При `full_stamp_validation = false` проверяются метаданные, заголовки EXE, начало и конец `data.pack`, а также список скинов. Значение `true` включает более медленную проверку всего содержимого EXE, архива и отслеживаемых `dxgi.dll`, `VERSION.dll`, `character_skins/skins.toml`, если они есть. При смене режима игра пересчитает результат. Это проверка изменений, не защита от подделки. После обновлений перезапускайте игру. Если есть проблемы со входом в кооп, для диагностики отключите кэш `data_stamp`.
- `enable_skip_gpu_diagnostics = true` пропускает лишние диагностические чтения с видеокарты, но оставляет ручной дамп пробы грунта. `verbose_log = true` включает подробный журнал. В `Previews` отдельно показаны очередь, попытки съёмки и успехи, в `Preview I/O` — повторные чтения и попадания в кэш. `enabled = false` отключает мод после перезапуска.

### Save-Guard, совместимость и проверка

Мод можно ставить и убирать на существующем сохранении. Он записывает свои настройки, журнал и кэши, не меняет сейвы, игровые правила и сетевые пакеты. Для удаления закройте игру и уберите DLL Fast Load. По желанию удалите его настройки, `fast_load_data_stamp.cache`, журнал и `mod-pictures/fast_load_pic_index.toml`. **Не удаляйте профиль или всю папку картинок.**

Запуск проверен в отдельных копиях `staging5` с одним Fast Load и вместе с Mod Economy, DLL Radio и Character Skins. Офлайн проверены 17/17 сигнатур на игровом EXE и все пять режимов с имитацией вызовов движка. Кооп на двух ПК не проверялся. Другие сборки игры не поддерживаются.

Неподписанная DLL может вызвать эвристическое предупреждение антивируса. Открыты [точка входа](https://github.com/druidqwerty/DirtTownFastLoad/blob/v1.1.0/src/dllmain.cpp), [три экспорта PIX](https://github.com/druidqwerty/DirtTownFastLoad/blob/v1.1.0/src/winpix_exports.cpp) и [сборка GitHub Actions](https://github.com/druidqwerty/DirtTownFastLoad/actions). Нет обфускации или сетевого клиента. Статический импорт — только `KERNEL32.dll`. Сверьте SHA-256 с релизом и при необходимости найдите его на [VirusTotal](https://www.virustotal.com/gui/home/search). Команды проверки происхождения и сборки приведены выше.

Код создан с помощью ИИ (DeepSeek Harness / GPT-6.3 Astra). В архиве есть лицензии MinHook и [xxHash 0.8.4](https://github.com/Cyan4973/xxHash/releases/tag/v0.8.4).

**Мои другие моды для Dirt Town:** [Mod Economy](https://github.com/druidqwerty/DirtTownModEconomy) · [Character Skins](https://github.com/druidqwerty/DirtTownCharacterSkins) · [Radio (предварительная версия)](https://github.com/druidqwerty/DirtTownRadio) · [G 350 d](https://github.com/druidqwerty/DirtTownG350d)

© 2026 druidqwerty. Лицензия MIT.
