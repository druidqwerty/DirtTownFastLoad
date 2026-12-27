# Dirt Town: Fast Load v1.0.1 · Windows x64 · staging4

## Русский

- После обновления пака Fast Load учитывает модели и текстуры, на которые ссылаются глубоко вложенные TOML. Если обход выходит за лимиты, мод оставляет генерацию превью игре.
- Оборванные JPEG без конечной метки больше не используются повторно. Мод не заменяет файл, который игра уже начала писать.
- Параллельные записи кэшей используют разные временные файлы. Обновляемые изображения модов и виртуальные скины не закрепляются в кэше неизменяемых ресурсов.

**Обновление:** закройте игру. Из `DirtTownFastLoad-v1.0.1-win64.zip` замените только `WinPixEventRuntime.dll` от Fast Load рядом с `dirttown.exe`. Настройки можно оставить. Для удаления уберите эту DLL при закрытой игре. В архив входят лицензии проекта и MinHook.

**Проверка:** 7 групп тестов, 17/17 сигнатур исполняемого файла. При запуске пяти модов вместе на staging4 установились все 10 перехватов. Чтение ресурсов работает в одной цепочке с Character Skins. Кооператив не проверяли, скорость не замеряли. Для проверки неподписанной DLL сравните SHA-256 с `SHA256SUMS.txt` соответствующего релиза и при необходимости найдите его на [VirusTotal](https://www.virustotal.com/gui/home/search). Прокси-DLL может вызывать эвристические предупреждения.

© 2026 druidqwerty. Лицензия MIT.

## English

- Preview reuse now accounts for models and textures referenced through deeply nested TOML files. If traversal exceeds its limits, Fast Load leaves rendering to the game.
- JPEGs missing their end marker are no longer reused. Fast Load will not replace an existing preview while the game may be writing it.
- Concurrent cache writers use separate temporary files. Mutable mod images and virtual skins no longer enter the immutable asset caches.

**Update:** close the game and replace only Fast Load's `WinPixEventRuntime.dll` beside `dirttown.exe` from `DirtTownFastLoad-v1.0.1-win64.zip`. Keep your settings. Remove this DLL with the game closed to uninstall. The archive includes the project and MinHook licenses.

**Verification:** All 7 test groups and 17/17 executable signatures passed. All 10 hooks installed during a five-mod staging4 startup, including the shared asset reader with Character Skins. No co-op or speed benchmark in this run. Unsigned proxy DLLs may trigger heuristic alerts. Compare the file's SHA-256 with the matching release's `SHA256SUMS.txt` and look it up on [VirusTotal](https://www.virustotal.com/gui/home/search) if needed.

© 2026 druidqwerty. MIT License.
