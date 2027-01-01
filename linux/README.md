# RA3 Native — Linux host

Нативный Linux-хост для RA3 Native: тот же статически перекомпилированный код игры и runtime, но вместо
Android NativeActivity — окно SDL2, контекст OpenGL ES 3 (Mesa/EGL), ввод с клавиатуры и мыши и звук SDL.

Ветка форка: `linux` (upstream: `blackorange-sketch/RA3-Native`, GPL-3.0). Файлы игры и сгенерированный
lifted-код в репозиторий не входят.

## Состояние

Проверено на icebook (ALT Linux, x86-64, Radeon 780M, Mesa 26.1.8, headless Weston + Xwayland через
`ai-display`), игра **Red Alert 3 1.13 (Steam)**:

- запуск `Data/ra3_1.13.game`, главное меню, создание профиля, экран настройки скирмиша и **загрузка боя**:
  3D-сцена, HUD, миникарта, туман, ресурсы;
- 30 fps (игровой лимитер), ~264 draw call в бою;
- мышь и клавиатура (SDL2 → `input::onMouse/onKey`), ввод имени профиля, клики по меню и кнопкам;
- профили, настройки, сохранения, моды и карты — в `--data` (XDG-каталог), установленная игра не изменяется;
- **курсор как на PC**: курсор игры (`RA3Pointer.ani` и остальные `.ani/.cur`) рисуется в 1:1 (32×32, без
  телефонного увеличения `scrH/540`), системный аппаратный курсор скрыт — на экране один курсор, как в Windows;
- **экран как на PC, не «под телефон»**: по умолчанию — полноэкранный borderless-режим на родном разрешении
  рабочего стола (как fullscreen в оригинале), `--windowed --size WxH` — окно, `F11`/`Alt+Enter` переключают
  полноэкранный режим на лету; разрешение профиля один раз поднимается с дефолтных 800×600 до нативного
  разрешения дисплея (маркер `.ra3linux_display` v2; дальше — как в оригинале, через игровые Options);
  телефонные колонки кнопок не резервируются (`hud::reserves` на Linux = 0), HUD оригинального размера,
  масштабирование по умолчанию — обычный bilinear-блит (без SGSR/FSR и fast shaders), поэтому в fullscreen
  картинка 1:1, как на PC (проверено 1280×800 и 2560×1600).

Ограничения:

- **Видеоролики** (VP6: интро, брифинги) пока рисуются чёрным экраном, поэтому по умолчанию выключены
  (`playMovies = false`, как в Android-сборке без «Cutscenes»). Флаг `--cutscenes` включает их для отладки.
- **Звук**: SDL-бэкенд DirectSound реализован, но в headless-тестах звукового устройства нет; на живом
  ALSA/PipeWire требует проверки.
- **1.12** (retail/EA): лифт и инструменты для неё есть (`dev.py lift --version 1.12`), но CMake-цель и
  запуск собраны только для 1.13 (`ra3native113`).
- Лаунчера с GUI пока нет: параметры задаются флагами командной строки и `config.ini`.
- Кнопки touch-HUD по умолчанию скрыты (`hide_buttons=1`); Vulkan-рендерер Android-версии на Linux не
  собирается (GLES-путь использует проверенный рендерер `d3d9_gl.cpp`).

## Сборка и запуск

Нужны: Linux x86-64, `g++` (C++17), `cmake`, `ninja`, `git`, `python3`, `pkg-config`, dev-пакеты
`sdl2`, `egl`, `glesv2` (на ALT: `libSDL2-devel`, `libEGL-devel`, `libGLESv2-devel`), а также своя копия игры.

```sh
# 1. Capstone (pinned), лифтер analyze/lift_pe, таблицы Steam-интерфейсов (Steamworks.NET CodeGen)
python3 linux/dev.py setup

# 2. Анализ Data/ra3_1.13.game и лифт в кэш (~20 с, результат кэшируется по SHA exe + инструмента)
python3 linux/dev.py lift --game "/home/$USER/.local/share/Steam/steamapps/common/Command and Conquer Red Alert 3"

# 3. Сборка (Ninja + ccache + lld); -O1 для итераций, -O2 для релиза
python3 linux/dev.py build
python3 linux/dev.py build --opt -O2

# 4. Запуск (аргументы после -- уходят бинарнику; --game можно не указывать, если игра найдена в Steam)
python3 linux/dev.py run -- --game "/path/to/Command and Conquer Red Alert 3" --language english
```

Полезные флаги `ra3native113`: `--game PATH` (папка игры или `.game`), `--data DIR`
(по умолчанию `~/.local/share/ra3-native-linux`), `--language english|russian`, `--mod NAME`,
`--windowed` / `--size WxH` (по умолчанию полноэкранный режим на родном разрешении), `--fullscreen`,
`--fps60`, `--cutscenes`, `--log FILE`, `--config FILE`. `F11` и `Alt+Enter` переключают полноэкранный режим.
`config.ini` (`~/.config/ra3-native-linux/config.ini`) понимает те же ключи: `game`, `data`, `language`,
`mod`, `cutscenes`, `fps60`, `fullscreen`, `width`/`height`/`size`, `log`.

Моды и карты: `<data>/mods/<Mod>/*.skudef` и `<data>/maps/<Name>/<Name>.map` (установленная игра не
используется для записи; `hostPath` в `runtime/rt.cpp` для `RA3_LINUX` перенаправляет `Mods`/`Maps` в data root).

## Кэш и оптимизация сборки

Всё сгенерированное лежит вне репозитория, в `~/.cache/agent-work` (переопределяется `RA3_CACHE_ROOT`):

| Путь | Что |
|---|---|
| `deps/ra3/capstone` | Capstone pinned `04fd70b…`, статическая библиотека (один раз) |
| `deps/ra3/sdkh` | Steamworks.NET CodeGen headers для `runtime/steam_ifaces.inc` |
| `build/ra3-native-linux/tools` | `analyze`, `lift_pe` |
| `build/ra3-native-linux/lifted113` | сгенерированный C++ (382 МБ, 96 TU), `.stamp.json` с SHA входа |
| `build/ra3-native-linux/cmake-build` | CMake/Ninja сборка |
| `ccache/` | ccache (20 ГБ): первая сборка lifted-кода занимает ~2.5 мин на 16 потоках, повторная — секунды |

- `lift` не запускается повторно, если совпал `.stamp.json` (SHA exe + SHA `lift_pe` + gates + chunks).
- runtime (`ra3rt`, ~30 файлов) и lifted-код разделены: правки платформенного слоя пересобирают только
  `ra3rt` и линкуются (lld) за секунды.
- Для `-O1` первого прохода достаточно; релиз собирайте с `--opt -O2`.
- `/mnt` не используется для сборки: кэш и `ccache` — на корневом разделе.

## Что изменено относительно upstream

- `linux/linux_main.cpp` — новый хост: CLI/конфиг, автопоиск игры, SDL2 окно + GLES3-контекст, цикл событий,
  маппинг ввода (SDL scancode → Android keycode, мышь/колесо), XDG-пути.
- `runtime/gfx_sdl.cpp` — реализация `gfx::` для Linux на SDL2 (владение контекстом platform/game/render
  потоками как в `gfx_gles.cpp`, swap через `SDL_GL_SwapWindow`); заглушки Vulkan-символов для `d3d9_gl.cpp`.
- `runtime/dsound.cpp` — ветка `RA3_LINUX`: SDL audio вместо AAudio (общий микшер `mixFrames`).
- `runtime/gfx.h` — включение объявлений для `RA3_LINUX` (`gfx::resize`).
- `runtime/d3d9_gl.cpp`, `runtime/glrec.cpp` — условие сборки `__ANDROID__ || RA3_LINUX`; `yield` → `pause` на x86.
- `runtime/rt.cpp` — для Linux `Mods`/`Maps` в `dataRoot`, чтобы не писать в установленную игру.
- `runtime/hud.cpp` — на Linux `reserves()` возвращает 0: телефонные колонки кнопок не отнимают место у кадра.
- `linux/linux_main.cpp` — полноэкранный режим по умолчанию, нативное разрешение дисплея (v2-маркер миграции
  профиля), `F11`/`Alt+Enter`, bilinear-блит по умолчанию (`upscaler=0`, `fastShaders=false`).
- `linux/CMakeLists.txt`, `linux/dev.py` — сборка и кэш.

## Лицензия

Как и upstream, GPL-3.0. Исходники игры, ассеты и сгенерированный lifted-код не распространяются.
