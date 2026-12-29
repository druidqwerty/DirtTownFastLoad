Title / Заголовок: Dirt Town: Fast Load — faster vehicle previews / Dirt Town: Fast Load — быстрая загрузка и превью техники
---
[![Support on Boosty](https://raw.githubusercontent.com/druidqwerty/DirtTownFastLoad/bc9911cd1192338d7f2a9860a33c5fb4f5f32e2d/docs/banner.png)](https://boosty.to/lrgpp)

Free and open source. The code is written by an AI; the direction, the testing and the time are mine. If the mod made your game better: [support on Boosty](https://boosty.to/lrgpp).

# Dirt Town: Fast Load

Updated a vehicle pack? Fast Load reuses pictures for unchanged machines and speeds up new captures. It also keeps frequently used game resources in memory, without editing your game archive.

- **Fast** is on by default. **Adaptive** reduces capture work when 12 or more pictures are pending.
- **Reuse** keeps matching pictures without generating new ones. Switch back to Fast to fill gaps. Skip and Vanilla are also available.
- The new index checks the JPEG contents before reusing a picture. Optional full-file validation checks even the middle of the base archive, at the cost of extra reading.

**Windows x64, Steam staging5.** Close the game. Choose Fast Load in the [installer](https://github.com/druidqwerty/DirtTownModInstaller/releases/latest) or get the [GitHub release](https://github.com/druidqwerty/DirtTownFastLoad/releases/latest). Copy only Fast Load's `WinPixEventRuntime.dll` beside `dirttown.exe`. Never overwrite an unrelated DLL. Change `mod_pictures_mode` in `fast_load_config.toml` and restart. No other mod required.

**Save-Guard:** safe to add and remove with existing saves. Back up first. Close the game and remove the Fast Load DLL to uninstall. No two-PC co-op test. Unsigned DLLs can trigger heuristic alerts: compare SHA-256 with the matching release and search the hash on [VirusTotal](https://www.virustotal.com/gui/home/search). [Source and build information](https://github.com/druidqwerty/DirtTownFastLoad) · [PIX exports](https://github.com/druidqwerty/DirtTownFastLoad/blob/v1.1.0/src/winpix_exports.cpp).

© 2026 druidqwerty. MIT License.
---
[![Поддержать на Boosty](https://raw.githubusercontent.com/druidqwerty/DirtTownFastLoad/bc9911cd1192338d7f2a9860a33c5fb4f5f32e2d/docs/banner-ru.png)](https://boosty.to/lrgpp)

Бесплатно, исходники открыты. Код пишет нейросеть, а с меня — постановка задач, тесты и время. Если мод сделал игру лучше: [поддержать на Boosty](https://boosty.to/lrgpp).

# Dirt Town: Fast Load

Если после обновления пака изменилась одна машина, не обязательно заново рисовать весь каталог. Fast Load подставит готовые картинки неизменившейся техники и ускорит создание новых. Часто используемые ресурсы игры останутся в памяти, а архив игры — без изменений.

- **Fast** включён по умолчанию. **Adaptive** снижает нагрузку, если осталось создать 12 или больше превью.
- **Reuse** использует готовые картинки без новой съёмки. Для заполнения пропусков верните Fast. Есть также полный пропуск и обычный режим игры.
- Новый индекс сверяет содержимое JPEG перед повторным использованием. По желанию можно включить проверку всех байтов архива игры. Она требует дополнительного чтения с диска.

**Windows x64, ветка Steam staging5.** Закройте игру. Выберите Fast Load в [установщике](https://github.com/druidqwerty/DirtTownModInstaller/releases/latest) или скачайте [релиз на GitHub](https://github.com/druidqwerty/DirtTownFastLoad/releases/latest). Скопируйте только `WinPixEventRuntime.dll` от Fast Load рядом с `dirttown.exe`. Не заменяйте одноимённую DLL другого мода. Для смены режима измените `mod_pictures_mode` в `fast_load_config.toml` и перезапустите игру. Другие моды не требуются.

**Save-Guard:** можно ставить и убирать на существующем сохранении. Сначала сделайте резервную копию. Для удаления закройте игру и уберите DLL Fast Load. Кооп на двух ПК не проверялся. Неподписанные DLL иногда вызывают предупреждения антивируса. Сверьте SHA-256 с релизом и при необходимости найдите хэш на [VirusTotal](https://www.virustotal.com/gui/home/search). [Исходники и сведения о сборке](https://github.com/druidqwerty/DirtTownFastLoad) · [Экспорты PIX](https://github.com/druidqwerty/DirtTownFastLoad/blob/v1.1.0/src/winpix_exports.cpp).

© 2026 druidqwerty. Лицензия MIT.
