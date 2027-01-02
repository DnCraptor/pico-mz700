# Sharp MZ-700 для RP2040/RP2350 — pico-mz700

Эмулятор Sharp MZ-700 для Murmulator и плат на RP2040/RP2350. Платформенный
слой взят из [pico-mz](https://github.com/DnCraptor/pico-mz), машинное ядро
MZ-700 написано с нуля для этого репозитория.

## Возможности

- Z80 (Z80_JLS), 3,546894 МГц, 64 КБ RAM, 4 КБ monitor ROM (IPL), 4 КБ CGROM;
- переключение банков памяти через порты E0h-E4h;
- 8255 PPI: клавиатурная матрица 10×8, порт C (лента, мотор, INTMASK, VBLANK);
- 8253 PIT: три канала, канал 0 — звук, канал 1 — строчная частота,
  OUT1 → CLK2, OUT2 + PC2 → прерывание Z80;
- видео 320×200, 40×25, 8 цветов, атрибуты, PCG-700; вывод на HDMI/DVI и VGA
  640×480 (кадр 640×200 с удвоением по горизонтали) или на композит PAL/NTSC;
- звук: канал 0 PIT → beeper 48 кГц; вывод через PWM (RC-фильтр) или
  I2S-ЦАП (PCM5100A/TDA1387). На платах со съёмным звуковым модулем тип
  выхода определяется прозвонкой выводов при старте; Pico-PC — только PWM,
  Pimoroni Pico DV — только I2S;
  в сборках `HDMI-HSTX` звук идёт одновременно и по HDMI;
- клавиатура PS/2 и USB HID (TinyUSB host);
- кассета MZT/MZF:
  - прямая загрузка машинного кода (attribute 01h) из браузера;
  - эмуляция ленты через PC1/PC3/PC4/PC5 для команды монитора `L`
    (short 240/264 мкс, long 464/494 мкс, read point 368 мкс, leader
    22000/11000 импульсов, две копии блока);
- встроенный браузер MZT/MZF на SD-карте;
- IPL ROM и CGROM вшиты в прошивку; через меню **F9** можно выбрать другие
  `.rom`-файлы с SD-карты или вернуться к встроенным; выбор сохраняется в
  `/mz700/rom.cfg`.

## Видеовыход и совместимость с USB-захватом

По умолчанию (`MZ_HDMI_AUDIO=OFF`) прошивка работает как **чистый DVI без
HDMI audio/data islands** и кодирует TMDS-пары legacy-способом Murmulator OS /
pico-spec 1.2.39: второй символ пары — первый с инвертированными D0-7
(D8 и D9 сохраняются, маска сериализованного слова `0x0003ffffffffffff`).
Дешёвые USB 2.0 capture-устройства принимают такую кодировку; легальные
DC-balanced пары они сбрасывают через ~0.1 с и показывают собственные
«no signal» цветные полосы (та же проблема решалась в pico-spec).

Сборки `HDMI-HSTX` (`-DHDMI_HSTX=ON`, только RP2350 на Murmulator 2.0 и Olimex
PICO-PC) выводят HDMI со звуком аппаратным блоком HSTX, тем же драйвером, что в
pico-mz. Картинка на USB-захвате стабильна, звук по HDMI есть (проверено на
`m2p2`). Блок выведен только на GP12–GP19, поэтому для
остальных плат не годится.

На остальных платах HDMI-аудио формирует PIO и включается явно:

```powershell
-DMZ_HDMI_AUDIO=ON
```

Такая сборка использует легальные DC-balanced TMDS-пары и data islands
(их требуют строгие HDMI-приёмники), получает суффикс `-HDMI-AUDIO` перед
номером версии, но на дешёвом USB-захвате картинка может пропадать. В релиз
сборки с `MZ_HDMI_AUDIO=ON` не входят.

Платформа: HDMI-DVI, HDMI-HSTX, VGA или композит + USB/PS2 keyboard. По умолчанию `PICO_PLATFORM=rp2350`,
`PICO_BOARD=murmulator`, 252 МГц.

## Сборка

RP2350 (m2p2):

```powershell
cmake -S . -B build-m2p2 -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DPICO_BOARD=murmulator2 `
  "-DCMAKE_MAKE_PROGRAM=C:/Users/New/.pico-sdk/ninja/v1.13.2/ninja.exe"
cmake --build build-m2p2
```

RP2040 (m2p1):

```powershell
cmake -S . -B build-m2p1 -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DPICO_PLATFORM=rp2040 -DPICO_BOARD=murmulator2 `
  "-DCMAKE_MAKE_PROGRAM=C:/Users/New/.pico-sdk/ninja/v1.13.2/ninja.exe"
cmake --build build-m2p1
```

Для Murmulator 1.x используйте `PICO_BOARD=murmulator` (`m1p2`/`m1p1`);
другие платы — `olimex-pico-pc`, `waveshare_rp2350_pizero`,
`waveshare_rp2040_pizero`, `pimoroni-pico-dv`.

## Builds

История изменений: [CHANGELOG.md](CHANGELOG.md).

Имя файла: `<префикс>-mz700-252-HDMI-DVI[-PWM|-I2S][-HDMI-AUDIO]-<версия>.uf2`
`<префикс>-mz700-252-HDMI-HSTX[-PWM]-<версия>.uf2`,
`<префикс>-mz700-252-VGA-<версия>.uf2` или
`<префикс>-mz700-<324|315>-TV-SOFT-<PAL|NTSC>-<версия>.uf2`.
`-PWM` и `-I2S` есть только у плат с принудительным звуком; на `m1`, `m2` и
`z0` прошивка сама выбирает PWM или I2S при старте. `-HDMI-AUDIO` бывает
только у отдельных сборок с `-DMZ_HDMI_AUDIO=ON` (в релиз не входят).

| Префикс | Плата | Чип | Видео | Звук |
|---|---|---|---|---|
| `m1p1`, `m1p2` | Murmulator 1.x | RP2040, RP2350 | HDMI-DVI, VGA; `m1p2` ещё и композит | PWM/I2S, автоопределение |
| `m2p1`, `m2p2` | Murmulator 2.0 | RP2040, RP2350 | HDMI-DVI, VGA; `m2p2` ещё и HDMI-HSTX и композит | PWM/I2S, автоопределение |
| `PCp1`, `PCp2` | Olimex RP2040-PICO-PC | RP2040, RP2350 | HDMI-DVI; `PCp2` ещё и HDMI-HSTX | PWM |
| `DVp1`, `DVp2` | Pimoroni Pico DV Demo Base | RP2040, RP2350 | HDMI-DVI | I2S |
| `z0p1` | Waveshare RP2040-PiZero | RP2040 | HDMI-DVI | PWM/I2S, автоопределение |
| `z0p2` | Waveshare RP2350-PiZero | RP2350B | HDMI-DVI | PWM/I2S, автоопределение |

Файлы версии 0.2.7 (`bin/Release/`):

- `m1p1-mz700-252-HDMI-DVI-0.2.7.uf2` — RP2040 / Murmulator 1.x;
- `m1p1-mz700-252-VGA-0.2.7.uf2` — то же, VGA;
- `m1p2-mz700-252-HDMI-DVI-0.2.7.uf2` — RP2350 / Murmulator 1.x;
- `m1p2-mz700-252-VGA-0.2.7.uf2` — то же, VGA;
- `m1p2-mz700-324-TV-SOFT-PAL-0.2.7.uf2` — то же, композит PAL;
- `m1p2-mz700-315-TV-SOFT-NTSC-0.2.7.uf2` — то же, композит NTSC;
- `m2p1-mz700-252-HDMI-DVI-0.2.7.uf2` — RP2040 / Murmulator 2.0;
- `m2p1-mz700-252-VGA-0.2.7.uf2` — то же, VGA;
- `m2p2-mz700-252-HDMI-DVI-0.2.7.uf2` — RP2350 / Murmulator 2.0;
- `m2p2-mz700-252-HDMI-HSTX-0.2.7.uf2` — то же, HDMI со звуком;
- `m2p2-mz700-252-VGA-0.2.7.uf2` — RP2350 / Murmulator 2.0, VGA;
- `m2p2-mz700-324-TV-SOFT-PAL-0.2.7.uf2` — RP2350 / Murmulator 2.0, композит PAL;
- `m2p2-mz700-315-TV-SOFT-NTSC-0.2.7.uf2` — RP2350 / Murmulator 2.0, композит NTSC;
- `PCp1-mz700-252-HDMI-DVI-PWM-0.2.7.uf2` — RP2040 / Olimex PICO-PC;
- `PCp2-mz700-252-HDMI-DVI-PWM-0.2.7.uf2` — RP2350 / Olimex PICO-PC;
- `PCp2-mz700-252-HDMI-HSTX-PWM-0.2.7.uf2` — то же, HDMI со звуком;
- `DVp1-mz700-252-HDMI-DVI-I2S-0.2.7.uf2` — RP2040 / Pimoroni Pico DV;
- `DVp2-mz700-252-HDMI-DVI-I2S-0.2.7.uf2` — RP2350 / Pimoroni Pico DV;
- `z0p1-mz700-252-HDMI-DVI-0.2.7.uf2` — RP2040 / Waveshare RP2040-PiZero;
- `z0p2-mz700-252-HDMI-DVI-0.2.7.uf2` — RP2350B / Waveshare RP2350-PiZero.

### VGA и композит

Оба сигнала формирует резисторный ЦАП Murmulator: GP6–GP13 на Murmulator 1.x,
GP12–GP19 на Murmulator 2.0. Композит рассчитан на разъём RCA платы.

- VGA (`-DVGA_DRV=ON`): 640×480@60, 640×400 полезных пикселей, по 40 строк
  сверху и снизу.
- Композит (`-DSOFTTV=ON`, NTSC — ещё и `-DTV_NTSC=ON`): PAL 312 строк, около
  50 кадров/с; NTSC 262 строки, около 60 кадров/с. Развёртка прогрессивная,
  200 строк кадра стоят по центру. Только RP2350.
- На границах цветов и у тонких линий на композите возможна цветная кайма.
- Звук в этих сборках только аналоговый.

> RP2040: в 264 КБ SRAM не помещаются два 64-КБ кадра, поэтому используется
> один буфер кадра; возможны разрывы при обновлении экрана. RP2350 использует
> два буфера.

Встроенные ROM по умолчанию берутся из `roms/ipl.rom` и `roms/cgrom.rom`
(по 4096 байт) и превращаются в C++-массивы при сборке (`tools/embed_rom.py`).
Другие файлы можно подставить при конфигурации:

```powershell
cmake -S . -B build-rp2350 -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DMZ700_IPL_ROM=C:/path/to/ipl.rom -DMZ700_CGROM_ROM=C:/path/to/cgrom.rom
```

## SD-карта и замена ROM

```
/mz700/
    ipl.rom       # необязательно: 4096 байт, замена встроенного IPL
    cgrom.rom     # необязательно: 4096 байт, замена встроенного CGROM
    rom.cfg       # создаётся меню: выбранные IPL/CGROM или builtin
    games/        # *.mzt, *.mzf (и подкаталоги)
```

Прошивка запускается без SD-карты и без ROM-файлов: встроенные монитор
`1Z-013A` и CGROM `MZ7CGint` уже во flash. Каталог `/mz700` создаётся
автоматически.

Меню **F9** (`MZ-700 ROM SETTINGS`):

- `Choose IPL ROM from SD...` / `Choose CGROM from SD...` — выбрать `.rom`
  (ровно 4096 байт) в файловом браузере;
- `Use built-in IPL`, `Use built-in CGROM`, `Use built-in for both`;
- `Apply and reset` — применить и перезапустить монитор;
- `Back` — выйти (изменения применяются, если они были).

Выбор сохраняется в `/mz700/rom.cfg`. Если файл отсутствует или неверного размера,
используется встроенный ROM, а строка состояния браузера при старте сообщает об этом. Для обратной совместимости `/mz700/ipl.rom` и
`/mz700/cgrom.rom` автоматически подхватываются, если `rom.cfg` ещё нет.

## Управление

- **Ctrl+Alt+Del** (`C+A+D`) — полный сброс/перезагрузка прошивки (watchdog reboot);
- **F10** — открыть/закрыть браузер MZT/MZF;
- **F9** — меню замены IPL/CGROM ROM;
- **F12** — сброс MZ-700;
- в браузере: Up/Down, PgUp/PgDn, Enter (войти в каталог / выбрать ленту),
  Backspace (на уровень выше), Esc (закрыть);
- MZT/MZF с атрибутом `01h` загружается в RAM и запускается сразу;
- остальные ленты монтируются как кассета и запускается монитор: введите `L`
  и Enter, монитор сам включит мотор и прочитает ленту.

Встроенный ROM `1Z-013A` — это **монитор**, а не BASIC. BASIC в MZ-700 не
находится в ROM: его загружают с кассеты командой монитора `L`. Поэтому
`PRINT "1"` в мониторе не является BASIC-командой: первая буква `P` запускает
мониторную команду теста принтера/плоттера, которая опрашивает порт принтера
`FEh` и без принтера остаётся ждать. Для BASIC нужно смонтировать кассету
MZ-700 BASIC (MZT/MZF) и выполнить `L` + Enter.

OSD меню рисуется в родной ширине MZ-700 — 40 колонок, 8×8 шрифт с удвоением
по горизонтали; каждый упакованный байт кадра содержит один цвет в обоих
нибблах.

## Нативные тесты

```powershell
cmake -S tests/mz700 -B build-tests -G Ninja -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ `
  "-DCMAKE_MAKE_PROGRAM=C:/Users/New/.pico-sdk/ninja/v1.13.2/ninja.exe"
cmake --build build-tests
.\build-tests\mz700_tests.exe
```

Проверяются карта памяти и банки, видео и dirty-строки, клавиатура и PPI, PIT,
прерывания, тайминг кадра, beeper 48 кГц, MZT/MZF и прямая загрузка, выполнение
Z80. Дополнительно в хост-тестах реальные ROM `1Z-013A` + `MZ7CGint`:
монитор загружается, принимает `L` с клавиатуры, читает синтетический MZT
через эмуляцию кассеты и запускает программу.

На железе (Murmulator 2.0, RP2350) работала сборка 0.2.3: стабильная картинка
на USB-захвате с legacy DVI-парами. В сборке 0.2.6 проверена
`m2p2` `HDMI-HSTX`: картинка на захвате стабильна, звук по HDMI есть. В 0.2.7 проверена
`m2p2` `VGA`. Композит проверен только в эмуляторе на `m2p2`. Остальные
платы и чипы, звук PWM/I2S и Ctrl+Alt+Del не проверялись.

## Ограничения

- нет контроллера дисководов/Quick Disk;
- запись на ленту и сохранение MZT из монитора не реализованы;
- прямая загрузка поддерживает только машинный код (`attribute 01h`);
- имена файлов в браузере ограничены 63 символами, лента — 64 записями;
- HDMI-аудио в сборках `-HDMI-AUDIO` несовместимо с некоторыми USB-захватами;
- поддержка PCG-700 регистров E010-E012 базовая.

## TODO

| Что | Почему | Где |
|---|---|---|
| VGA и композит PAL/NTSC | проверить на железе: VGA на `m1p1`, `m1p2`, `m2p1`; композит на `m1p2`, `m2p2` | `drivers/vga-nextgen`, `drivers/tv-software` |
| Композит на RP2040 | не включён: подготовка строки, по оценке, заняла бы почти всё её время | `CMakeLists.txt` |
| TV (RGB), TFT-ST7789, TFT-ILI9341 | не поддерживаются: CMake их отклоняет, драйверы не подключены | `CMakeLists.txt` |
| старый HDMI-драйвер (`HDMI`, не `HDMI_DVI`) | то же ограничение CMake; используются `drivers/hdmi-dvi` и `drivers/hdmi-hstx` | `CMakeLists.txt` |
| `MZ_HDMI_640=OFF` (800×600@60, 400 МГц) | A/B-опция, в релиз не входит и на железе не проверялась | `CMakeLists.txt:58-65` |
| `MZ_HDMI_AUDIO=ON` | легальные TMDS-пары сбрасываются дешёвым USB-захватом, звук по HDMI на железе не проверялся; сборка остаётся опциональной; на `m2p2` и `PCp2` её заменяет `HDMI-HSTX` | `drivers/hdmi-dvi/hdmi-dvi.c` |
| `HDMI-HSTX` на `PCp2` | проверить на железе | `drivers/hdmi-hstx` |

## Лицензия и благодарности

Код репозитория распространяется по **GPL-3.0-or-later** (см. `COPYING.txt`).
Платформенный слой и драйверы взяты из `DnCraptor/pico-mz` и сохраняют свои
лицензии; Z80_JLS — GPL-3.0; libdvi/Pico SDK/TinyUSB/FatFs — согласно их
лицензиям. Аппаратное поведение MZ-700 сверялось с монитором 1Z-013A и
документацией sharpmz.org. Решение с legacy TMDS-парами и диагностика
USB-захвата — из pico-spec (`C:\Pico\murmulator\Cross\pico-spec`, 1.2.39).

Вывод HDMI на HSTX (`drivers/hdmi-hstx`) — из murm386, основан на frank-quake2 и
pico_hdmi (`drivers/hdmi-hstx/LICENSE.pico_hdmi`).

Файлы `roms/ipl.rom` (монитор Sharp `1Z-013A`) и `roms/cgrom.rom` (CGROM
`MZ7CGint`) вшиты для готовности «из коробки»; права на них принадлежат
соответствующим правообладателям, и они не покрываются GPL. Их можно заменить
через меню или параметры сборки `MZ700_IPL_ROM` / `MZ700_CGROM_ROM`.
