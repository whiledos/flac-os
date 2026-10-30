# FlacOS

Учебная операционная система для x86-64. Ядро называется **static** (`static.sys`, C + Rust), сама система — **FlacOS**.
Работает в QEMU (основной путь) и в VMware Workstation (запускается и грузится; сеть там пока без DHCP-ответа). Загрузка по UEFI через Limine.
Репозиторий: `https://git.whiledo.xyz/whileAI/flac-os`. Подробности устройства — в `docs/ARCHITECTURE.md`, краткая сводка на английском — в `README.md`.

## Запуск

```
run.bat                 собрать (инкрементально) и запустить QEMU
run.bat rebuild         пересобрать с нуля
run.bat serial          + журнал ядра в консоль (COM1)
run.bat setup           FlacOS Setup: загрузка с установочного диска (build\setup.img), установка на пустой диск,
                        «Restart now» и запуск уже установленной системы
run.bat install         живая система + пустой второй диск (build\target.img) для установки из приложения
run.bat installed       запустить установленную систему (build\target.img)
set FLAC_VM=vmware      запуск в VMware Workstation/Player (python build.py vmware)
```

Сборка и тесты:

```
python build.py                          ядро + программы + образ build/static.img
python build.py setup                    + установочный диск build/setup.img
python build.py --session console        образ с текстовой консолью вместо рабочего стола
python build.py mktarget                 пустой диск build/target.img (размер: FLAC_TARGET_MB, по умолчанию 64)
python tools/qtest.py "uname -a" ...     тест консоли через serial (нужен --session console)
python tools/dtest.py ...                тест рабочего стола: мышь, клавиши, скриншот (см. docstring файла)
STATIC_ACCEL=whpx                        переменная окружения: ускорение для dtest/qtest
```

Нужны: QEMU (scoop), LLVM/clang, Rust (target `x86_64-unknown-none`), Python 3 (Pillow, PyMuPDF, numpy, `resvg_py`).
Для порта NetSurf и Linux-программ: Zig (`zig cc -target x86_64-linux-musl`); для JavaScript в NetSurf: flex и bison (`scoop install winflexbison`).
Для скорости включите компонент Windows «Windows Hypervisor Platform» (WHPX), иначе QEMU уйдёт на медленный TCG.

## Файловая система (похожа на Linux)

```
/boot/static.sys            ядро
/EFI/BOOT/, /limine.conf    загрузчик
/bin/                       программы (terminal, files, settings, notepad, calculator, browser, netsurf, monitor, installer, Linux-тесты)
/usr/bin/desktop            рабочий стол (pid 1)
/usr/share/fonts/           шрифты (*.fnt: Inter, JetBrains Mono, при наличии Segoe UI/Arial/Calibri/Tahoma)
/usr/share/icons/           значки (icons.pak)
/usr/share/wallpapers/      обои (aurora/dunes/silk/glow, каждые -dark и -light)
/usr/share/netsurf/         ресурсы NetSurf
/etc/                       hostname, motd, zshrc, flac/system.ini, flac/users.ini (учётные записи), ssl/roots.bin
/var/log/, /tmp/, /mnt/     журналы, временные файлы (там же буфер обмена файлов), другие тома (/mnt/hd<N>p<M>)
/home/<имя>/                домашний каталог, ~/.config/*.ini (настройки), ~/Desktop (файлы на рабочем столе)
```

Корнем становится том, где есть `/boot`. `PATH=/bin:/usr/bin`. При каждой сборке `/home/admin` переносится из старого образа в новый
(`tools/fatread.py`), поэтому настройки не теряются; системные каталоги обновляются.

## Устройство

- **Ядро** (`static/`): HAL (GDT/IDT/PIC/PIT, TSC-часы, i8042 + VMMouse, PCI, Bochs VGA, virtio-gpu, AC97), Ke (планировщик, ring 3, системные вызовы,
  bugcheck), Mm (PMM, пул, виртуальная память), Ob (пространство объектов), Io (ATA с DMA, разделы, консоль),
  VFS + FAT32 на Rust (`static/fat32rs`), сеть (e1000, ARP/IPv4/ICMP/UDP/DNS/DHCP/TCP, сокеты), zsh-подобный шелл, учётные записи.
- **Linux-совместимость** (`ke/linux.c`): статические ELF и static-PIE, fork/execve/pipe, файлы, tty, `/dev/dsp`; системные вызовы FlacOS доступны Linux-программам
  как `1000 + n`. Программы собираются через `zig cc` с musl.
- **Системные вызовы**: `static/include/abi.h`; пользовательские обёртки — `user/include/ustatic.h`.
- **Пользовательский SDK** (`user/lib`): `gfx` (рисование, шрифты FNT1, гладкие фигуры), `ui` (виджеты, значки, логотип, всплывающие меню), `gui` (клиент оконной системы),
  `theme` (настройки), `tls` + `x509` (TLS 1.2 с проверкой сертификатов), `img` (PNG/JPEG/GIF), `fileops` (копирование, перенос, удаление, буфер обмена).
- **Рабочий стол** (`user/apps/desktop.c`): композитор и оконный менеджер; парящая верхняя панель, док, размытие обоев, экран блокировки, анимации (60 кадров/с,
  скорость настраивается), контекстные меню, файлы из `~/Desktop` значками. Режим `session=setup` — только установщик по центру экрана.
- **Приложения** (`user/apps/`): terminal, files, settings, notepad, calculator, browser (собственный, упрощённый), monitor, installer.
- **NetSurf** (`tools/netsurf/`, `user/netsurf/`): порт NetSurf 3.11 как статического Linux-приложения с собственным окном и сетевым слоем
  (`vgui.c`, `ns.c`, `ns_fetch.c`, `vimg.c`). Исходники скачивает `fetch.py` в `third_party/` (не в репозитории), собирает `build.py`.

## Возможности

- Системные: несколько пользователей с домашними каталогами, звук (AC97, `beep`, `play`, `volume`), HTTPS с проверкой сертификатов (корни Mozilla),
  Linux-программы, `hz` и `resolution WxH` для экрана.
- Оформление: светлая и тёмная темы, акценты, шрифты (Inter и шрифты Windows, которые запекаются из `C:\Windows\Fonts` на вашей машине и не попадают в git),
  скорость анимации (быстро/обычно/медленно), восемь обоев: четыре встроенных и четыре картинки (Aurora, Dunes, Silk, Glow, `tools/genwallpapers.py`),
  у картинок есть светлая и тёмная версии, они меняются вместе с темой. Свои иконки приложений (`tools/flac_icons.py`).
- Дисплей (Settings → Displays): готовые режимы или своё разрешение (поля Width/Height, 640×480 … максимум адаптера) и частота обновления
  рабочего стола 30/60/75/120/144 Гц (`hz=` в `desktop.ini`). После смены разрешения рабочий стол показывает окно «Keep these display settings?»:
  без ответа за 15 секунд (или по Revert/Esc) возвращается прежний режим, Keep/Enter сохраняет (`res_w/res_h`).
- Контекстные меню (правый клик): на рабочем столе (Refresh, New folder, New text document, Paste, Open in Terminal, Personalize), на файле или папке
  на столе, на заголовке окна, на значке в доке.
- Files: Cut/Copy/Paste (в том числе между окнами и рабочим столом), Rename (F2) с выделенным именем, Delete с подтверждением, Properties,
  сортировка, даты, New folder и New text document.
- Установка: приложение Install FlacOS или отдельный установочный диск (`run.bat setup`) — разметка GPT, FAT32, копирование системы, учётная запись, язык, имя компьютера, перезагрузка в новую систему.
- Браузер NetSurf: HTML5/CSS 2.1 (без flex/grid), PNG/JPEG/GIF/BMP/SVG, gzip, cookie, JavaScript (Duktape; скрипты выполняются при загрузке страницы,
  позднейшие изменения DOM на экране не появляются), вкладки (до 8), окно в стиле Safari, закладки и история (`flac:bookmarks`, `flac:history`, звезда в адресе, Ctrl+D/Ctrl+B),
  поиск по словам из адресной строки (DuckDuckGo).

## Ограничения и известное

- Случайные числа из слабого источника (TSC); сертификаты проверяются без отзыва (CRL/OCSP).
- NetSurf: нет flex/grid, нет событий мыши для скриптов и перерисовки после загрузки, CSS `mask-image` не поддерживается (иконки Википедии — пустые рамки),
  Google требует JavaScript и не работает. Свой браузер `browser` проще и без JavaScript.
- Нет разделения привилегий: у FAT нет владельцев и прав, поэтому пользователи различаются настройками и домашними каталогами, а не защитой файлов.
- Удаление файлов необратимое (корзины нет); в Files и на столе действия применяются к одному элементу, перетаскивания мышью нет.
- Размер установки: диск от 64 МБ.
- Частота обновления — это частота композитора рабочего стола, а не развёртки монитора (BGA/virtio-gpu её не меняют).
- Под VMware видео идёт через GOP прошивки (смена разрешения в Settings там недоступна); сеть не получила ответа DHCP, звук выключен.
- Скрипт `run.bat` должен оставаться с окончаниями строк CRLF (иначе `cmd.exe` ломает метки и продолжения строк).
- Поддерживаемые Linux-программы: только статические, без потоков, сигналов и динамического линковщика.

## Лицензии сторонних ресурсов

Fluent UI System Icons и Fluent Emoji (MIT), Inter и JetBrains Mono (SIL OFL), курсоры MacTahoe (GPL-3.0), Limine (BSD-2), корни сертификатов Mozilla (MPL-2.0),
NetSurf и его библиотеки (GPL-2/MIT), Duktape (MIT), zlib, expat. Иконки приложений и обои нарисованы самим проектом.
Шрифты Windows не входят в репозиторий и образ распространять нельзя: они запекаются локально из вашей системы.
Файлы лицензий лежат рядом с исходниками в `tools/icons_src/`, `boot/limine/`.

## Планы

- Динамическая линковка и потоки для Linux-программ (путь к более тяжёлым браузерам).
- Перерисовка страницы после изменений DOM и события мыши в скриптах NetSurf, flex/grid.
- Файловый менеджер: выбор нескольких элементов, перетаскивание, корзина.
- Intel HDA, права доступа к файлам.
