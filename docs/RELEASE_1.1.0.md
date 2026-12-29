# Dirt Town: Fast Load v1.1.0 · Windows x64 · staging5

## Русский

Меньше ожидания после обновления больших паков техники. В проверке на 61 моде и 271 позиции сверка файлов и подстановка готовых превью заняли **0,75 с вместо 1,89 с**. Это медиана шести проходов на версию при имитации обновления, а не ускорение всей игры. [Методика и ограничения](https://github.com/druidqwerty/DirtTownFastLoad/blob/v1.1.0/docs/BENCHMARK_1.1.0.md).

- **`mod_pictures_mode = "adaptive"`** — при 12 и более недостающих картинках ограничивает захват до 960×540 и 20 тиков. Меньшие лимиты пользователя сохраняются. Возможен небольшой компромисс в чёткости и положении техники.
- **`mod_pictures_mode = "reuse"`** — использует готовые картинки без новой съёмки. Чтобы заполнить пропуски, верните `"fast"` (по умолчанию) или `"adaptive"`. Для обоих новых режимов оставьте `enable_pic_per_item_cache = true`.
- Повторные обращения к общим моделям и текстурам используют результат текущего прохода. Индекс v2 учитывает содержимое JPEG и оставляет нетронутыми метки `.try`. Новые картинки не попадают в индекс, если визуальные файлы изменились за время съёмки. Существующие JPEG остаются; индекс перестроится автоматически.
- Кэш в ОЗУ больше не создаёт промежуточную полную копию при обычной выдаче ресурса или текстуры. Для более тщательной проверки кэша запуска можно добавить `full_stamp_validation = true`: это медленнее, но обнаруживает и замену данных в середине архива при прежнем размере и времени изменения.

**Обновление:** Steam `staging5`, сборка `27700264`. Закройте игру, сделайте резервную копию и замените только прежнюю DLL Fast Load файлом `WinPixEventRuntime.dll` из `DirtTownFastLoad-v1.1.0-win64.zip` рядом с `dirttown.exe`. Старый `fast_load_config.toml` сохраняется. Меняйте режим в существующей строке и перезапускайте игру. Можно использовать [Dirt Town Mod Installer v2.3.0+](https://github.com/druidqwerty/DirtTownModInstaller/releases/latest). Для удаления при закрытой игре уберите DLL этого мода. Сохранения не меняются.

**Проверка:** четыре программы CTest, 17/17 сигнатур на реальном EXE, пять режимов с имитацией вызовов движка, тесты AddressSanitizer. В игре проверены отдельный запуск и совместный выход в меню с Mod Economy, Character Skins и DLL Radio. Save-Guard: 40/40 файлов без изменений. Кооп на двух ПК и качество всех картинок в игре не проверялись. Неподписанная DLL может вызвать предупреждение антивируса. Сверьте SHA-256 с `SHA256SUMS.txt`, проверьте [происхождение сборки](https://github.com/druidqwerty/DirtTownFastLoad/attestations) и при необходимости найдите хэш на [VirusTotal](https://www.virustotal.com/gui/home/search). Лицензии MinHook и xxHash включены в архив.

© 2026 druidqwerty. Лицензия MIT.

## English

Spend less time waiting after a vehicle pack update. Checking a simulated revision change and reusing 271 matching thumbnails from 61 mods took **0.75 s instead of 1.89 s** (median of six passes per version). This measures cache work, not the game's entire loading time. [Method and limitations](https://github.com/druidqwerty/DirtTownFastLoad/blob/v1.1.0/docs/BENCHMARK_1.1.0.md).

- **`mod_pictures_mode = "adaptive"`** caps captures at 960×540 and 20 settle ticks when 12 or more pictures are missing. Lower user limits win. The trade-off can be slightly softer or less settled pictures.
- **`mod_pictures_mode = "reuse"`** reuses matching pictures without generating new ones. Switch back to `"fast"` (default) or `"adaptive"` to fill gaps. Keep `enable_pic_per_item_cache = true` for both new modes.
- Shared visual dependencies are checked once per pass when file identity and change time allow it. The v2 index binds the JPEG's contents, respects `.try` markers and avoids indexing new captures if their dependencies changed during rendering. Existing pictures stay in place; the index rebuilds automatically.
- Normal RAM cache hits skip the intermediate full-size copy. Optional `full_stamp_validation = true` scans the entire tracked file set, catching changes in the middle of the archive even at the same size and modification time. This costs more I/O.

**Update:** Steam `staging5`, build `27700264`. Close the game and back up your saves. Replace only the previous Fast Load `WinPixEventRuntime.dll` beside `dirttown.exe` with the one from `DirtTownFastLoad-v1.1.0-win64.zip`. Keep `fast_load_config.toml`, edit the existing mode line and restart. Alternatively use [Dirt Town Mod Installer v2.3.0+](https://github.com/druidqwerty/DirtTownModInstaller/releases/latest). To uninstall, close the game and remove only this mod's DLL. No save changes required.

**Checks:** four CTest programs, 17/17 real EXE signatures, all five modes with simulated engine callbacks and targeted AddressSanitizer runs. Isolated game launches reached the menu alone and with Mod Economy, Character Skins and Radio's DLL. Save-Guard: 40/40 files unchanged. No two-PC co-op or in-game review of every vehicle picture. Unsigned DLLs can trigger antivirus warnings. Compare hashes with `SHA256SUMS.txt`, verify [build provenance](https://github.com/druidqwerty/DirtTownFastLoad/attestations) and optionally look up the hash on [VirusTotal](https://www.virustotal.com/gui/home/search). MinHook and xxHash licenses are included.

© 2026 druidqwerty. MIT License.
