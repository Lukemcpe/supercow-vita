# Supercow for PS Vita

[Русский](#ru) · [English](#en)

<a id="ru"></a>

## Изменения после 1.0.2

Эти изменения пока доступны в исходниках. Заменять `uploads.dz` или пересоздавать сохранения не нужно.

### Управление

- В меню и на карте левый стик и крестовина двигают курсор. Нажмите ✕ для выбора или удерживайте ✕ для перетаскивания. В уровне левый стик снова отвечает за движение, а ✕ за прыжок.
- Правый стик и L работают с курсором даже на паузе и в диалогах. Удерживайте R для точной настройки ползунков. На PS TV используйте L1 и R1.
- Игра переключает режим по запросам музыки и появлению экранных кнопок. Если режим выбран неверно, нажмите △. Если при входе в уровень удерживать ✕, персонаж больше не прыгает случайно.
- Экранные кнопки скрываются при использовании физических кнопок или движении левым стиком и возвращаются при касании экрана. Первое касание сразу выполняет действие. SELECT по-прежнему переключает 30 и 60 FPS.
- В `config.txt` параметр `auto_controls` по умолчанию равен `1`. При значении `0` видимость задаёт `hide_arrows`. Уменьшено влияние дрейфа стика и мелких движений пальца.
- На PS TV добавлен повторный опрос подключённых DualShock 3 и 4 с возвратом к системному порту при потере связи. Системный сенсорный указатель доступен. Пустые и перехваченные системой события игнорируются.
- Убрано повторное обновление экранной клавиатуры. Кнопки и касания, удерживаемые при её закрытии, не передаются игре до отпускания.

### Звук и графика

- При переходе на карту останавливаются старые звуки, включая реплики предисловия. Новые эффекты карты работают сразу. Для переключения достаточно запроса `map.ogg`, даже если файл отсутствует.
- Аудиопоток чередует два выходных буфера. Запуск, пауза и закрытие музыкального потока синхронизированы с микшером. Для коротких эффектов освобождается лишняя память после декодирования.
- Загрузчик исправляет чёрный ромб вокруг звезды перехода в памяти. Проверяются прозрачность центра и цвет углов `gag.tga`. Сохраняются контур и жёлтое свечение. Поддерживаются квадратные 32-битные TGA без сжатия и с RLE.
- Повторные открытия исправленной звезды из архива используют одну копию в памяти до закрытия игры. Лимит кэша составляет 2 МиБ. Экранные кнопки скрываются при отрисовке без повторной загрузки текстур.

### Сборка и диагностика

- Исправлено чтение настроек с комментариями. Поддерживаются `fps` и `target_fps`. В режиме 60 FPS убраны лишние ожидания главного потока.
- В релизной сборке отключены профилирование кадров, трассировка вызовов OpenGL и вывод логов загрузчика. Релиз не создаёт и не очищает `debug.log`.
- В отладочной сборке добавлены метки `BASS_Map`, `SC_HUD`, `SC_CURSOR`, `SC_PAD` и `SC_STAR`. Они показывают остановку звуков, видимость кнопок, режим курсора, порт геймпада и обработку звезды.

<a id="en"></a>

## Unreleased changes since 1.0.2

These changes are in the source tree. Keep your existing game data and saves.

### Controls

- Navigate menus and the map with the left stick or D-pad. Press Cross to select or hold it to drag. Movement and jump return in levels. A held click no longer becomes a jump on entry.
- Use the right stick and L at any time, including pause screens and dialogs. Hold R for precision. Use L1 and R1 on PS TV. Music requests and on-screen controls guide automatic mode changes. Triangle switches modes manually.
- Physical input hides the on-screen controls. The first touch brings them back and takes effect immediately. Small stick or touch movements are filtered. Select still toggles 30 and 60 FPS.
- Automatic switching defaults to on. Set `auto_controls = 0` to use `hide_arrows` as a fixed preference.
- PS TV checks for DualShock 3 and 4 reconnections and falls back to the system port. It keeps the system touch pointer available and ignores empty or intercepted input samples.
- Removed a duplicate keyboard update and suppressed held input until release after the keyboard closes.

### Audio and graphics

- Requesting the map track stops active sounds from the previous scene, including intro dialogue. New map sounds can play immediately even if the music file is missing.
- Alternating buffers protect submitted audio. Music playback, pause and close operations are synchronized with the mixer. Decoded effects release unused sample memory.
- The loader checks the corners and centre of the transition star in `gag.tga` and removes the black background in memory, preserving the outline and glow. It supports square 32-bit raw and RLE TGA files. One corrected packed image up to 2 MiB can be reused during a session.
- The renderer skips hidden control sprites without reloading textures.

### Builds and diagnostics

- Fixed config parsing with inline comments. Both `fps` and `target_fps` work. Reduced unnecessary main-thread waits at 60 FPS.
- Release builds disable frame profiling, GL call tracing and loader logging. They leave any previous `debug.log` untouched.
- Debug builds report map audio stops, button visibility, cursor mode, controller port and star processing under `BASS_Map`, `SC_HUD`, `SC_CURSOR`, `SC_PAD` and `SC_STAR`.
