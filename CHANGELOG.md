# Supercow for PS Vita

[Русский](#ru) · [English](#en)

<a id="ru"></a>

## 1.0.4

### Управление и достижения

- На карте нажмите ✕, чтобы запустить выбранный уровень. Наводить курсор на «Старт» больше не нужно. Если игра попросит подтверждение, выберите ответ крестовиной и нажмите ✕. Для выбора другой точки на карте используйте стик и L.
- В главном меню и на паузе крестовина переключает пункты, ✕ подтверждает выбор, а ○ возвращает назад. START открывает и закрывает паузу. Чтобы посмотреть вниз в уровне, нажмите □ или ↓.
- Кнопка «Достижения» появилась в правом нижнем углу главного меню. Нажмите □ или коснитесь кнопки, чтобы открыть все 13 наград. Стрелка показывает выбор. ← и → перебирают награды, ↑ и ↓ переключают ряды, а ✕ показывает условия получения.
- Исправлена обработка быстрых и одновременных касаний. Игра больше не получает дублирующие события мыши при касании. Удержание ✕ при переходе между экранами не вызывает повторного выбора.

### Плавность и загрузка

- Обе сборки перешли на FluxGL 1.1.0 с профилем CACHED. Сокращено число повторных привязок текстур и лишних проверок при отрисовке спрайтов.
- В режимах 30 и 60 FPS игра учитывает время, уже прошедшее при выводе кадра. Интерполяция движения сохраняет остаток времени между обновлениями. Шаг игровой логики остался прежним, 33 мс.
- Часть вычислений перенесена на аппаратный блок VFP. Для снижения нагрузки в сценах с огнём плотность частиц по умолчанию уменьшена до 50%. Вернуть исходную плотность можно через `fire_particles = 100`.
- Загрузчик кэширует до 8 МиБ часто используемых данных из `uploads.dz`, чтобы реже обращаться к карте памяти при переходе между уровнями.

### Звук и стабильность

- Озвучка воспроизводится с учётом исходной частоты каждого OGG. Исправлены ошибки повторного запуска, остановки и освобождения звуков, из-за которых реплики ускорялись, накладывались или пропадали.
- Лимит загруженных звуков увеличен со 128 до 512, число одновременно воспроизводимых эффектов и реплик выросло с 8 до 16. Смена музыки больше не ждёт окончания чтения предыдущего трека под общей блокировкой микшера.
- Исправлены чтение невыровненных данных при загрузке и обращение к освобождённой памяти при выводе имён функций. Отладочная сборка пишет в `debug.log` напрямую. Передача по UDP отключена по умолчанию.

Сохранения, игровые данные и существующий `config.txt` можно оставить. Новые параметры работают и без добавления в файл. [Настройки](README.md#configuration) и [управление](README.md#controls).

## 1.0.3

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

## 1.0.4

### Controls and trophies

- Press Cross on the map to start the selected level without aiming at Start. If the game asks for confirmation, pick an answer with the D-pad and press Cross. Use a stick and L to select another location.
- Use the D-pad in the main and pause menus, Cross to select and Circle to go back. Start pauses and resumes play. Square or D-pad Down looks down in a level.
- Press Square or tap the new Trophies button in the bottom right of the main menu to browse all 13 trophies. An arrow marks the selection. Left and Right cycle through trophies, Up and Down switch rows, and Cross shows the requirements.
- Fixed handling of rapid taps and simultaneous touches. Touch input no longer generates duplicate mouse events. Holding Cross across screen transitions no longer repeats a selection.

### Frame pacing and loading

- Both builds use FluxGL 1.1.0 with the CACHED profile. The renderer skips redundant texture binds and unnecessary vertex attribute checks when drawing sprites.
- At both 30 and 60 FPS, the frame limiter accounts for refreshes already spent presenting a frame. Movement interpolation now carries the remaining time across updates while preserving the 33 ms simulation step.
- Selected floating-point operations now use the Vita's VFP hardware. Fire particle density defaults to 50% to reduce work in fire-heavy scenes. Set `fire_particles = 100` for the original density.
- The loader caches up to 8 MiB of frequently used data from `uploads.dz` to reduce storage reads between levels.

### Audio and stability

- Voice playback now follows each OGG file's sample rate. Fixed playback, stop and sample lifetime issues that could cause fast, overlapping or missing dialogue.
- Raised the sample limit from 128 to 512 and concurrent effect and voice channels from 8 to 16. Switching music no longer waits for the previous track to finish a storage read while holding the mixer lock.
- Fixed unaligned reads during loading and a reference to freed memory when logging function names. Debug builds write directly to `debug.log` with UDP logging off by default.

Keep your saves, game data and existing `config.txt`. New settings use their defaults when absent. See [configuration](README.md#configuration) and [controls](README.md#controls).

## 1.0.3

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
