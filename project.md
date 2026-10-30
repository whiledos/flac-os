# FlacOS

Учебная операционная система для x86-64. Ядро называется **static** (`static.sys`, C + Rust), сама система — **FlacOS**.
Работает в QEMU (основной путь) и, по подготовленному скрипту, в VMware Workstation. Загрузка по UEFI через Limine.

## Запуск

```
run.bat                 собрать (всегда, инкрементально) и запустить QEMU
run.bat rebuild         пересобрать с нуля
run.bat serial          + журнал ядра в консоль (COM1)
run.bat install         живая система + пустой второй диск (build\target.img) для установки
run.bat installed       запустить установленную систему (build\target.img)
set FLAC_VM=vmware     запуск в VMware Workstation/Player (python build.py vmware)
```

Сборка и тесты:

```
python build.py                          ядро + программы + образ build/static.img
python build.py --session console        образ с текстовой консолью вместо рабочего стола
python build.py mktarget                 пустой диск build/target.img (размер: FLAC_TARGET_MB, по умолчанию 64)
python tools/qtest.py "uname -a" ...     тест консоли через serial (нужен --session console)
python tools/dtest.py ...                тест рабочего стола: мышь, клавиши, скриншот (см. docstring файла)
```

Нужны: QEMU (scoop), LLVM/clang, Rust (target `x86_64-unknown-none`), Python 3 (Pillow, PyMuPDF, `resvg_py` для генерации ресурсов).
Для скорости включите компонент Windows «Windows Hypervisor Platform» (WHPX), иначе QEMU уйдёт на медленный TCG.

## Файловая система (похожа на Linux)

```
/boot/static.sys            ядро
/EFI/BOOT/, /limine.conf    загрузчик
/bin/                       программы (terminal, files, settings, notepad, calculator, browser, monitor, installer)
/usr/bin/desktop            рабочий стол (pid 1)
/usr/share/fonts/           шрифты (*.fnt: Inter, JetBrains Mono)
/usr/share/icons/           значки (icons.pak)
/etc/                       hostname, motd, zshrc, flac/system.ini, flac/user.ini (учётная запись)
/var/log/, /tmp/, /mnt/     журналы, временные файлы, другие тома (/mnt/hd<N>p<M>)
/home/<имя>/               домашний каталог пользователя, ~/.config/*.ini (настройки)
```

Корнем становится том, где есть `/boot`. `PATH=/bin:/usr/bin`. При каждой сборке `/home/admin` (пользователь по умолчанию) переносится из старого образа в новый
(`tools/fatread.py`), поэтому настройки не теряются; системные каталоги обновляются.

## Устройство

- **Ядро** (`static/`): HAL (GDT/IDT/PIC/PIT, TSC-часы, i8042 + VMMouse, PCI, Bochs VGA, virtio-gpu), Ke (планировщик, ring 3, системные вызовы,
  bugcheck), Mm (PMM, пул, виртуальная память), Ob (пространство объектов), Io (драйверы: ATA с bus-master DMA, разделы, консоль),
  VFS + FAT32 на Rust (`static/fat32rs`), сеть (e1000, ARP/IPv4/ICMP/UDP/DNS/DHCP/TCP, сокеты), zsh-подобный шелл с Linux-подобными командами.
- **Системные вызовы**: `static/include/abi.h`; пользовательские обёртки — `user/include/ustatic.h`.
- **Пользовательский SDK** (`user/lib`): `gfx` (рисование, шрифты FNT1, гладкие фигуры), `ui` (виджеты, значки, логотип), `gui` (клиент оконной системы),
  `theme` (настройки), `tls` (клиент TLS 1.2).
- **Рабочий стол** (`user/apps/desktop.c`): композитор и оконный менеджер; парящая верхняя панель (FlacOS · Files · Applications · Settings),
  док только с запущенными приложениями, меню-выпадашки, анимации, размытие обоев под панелями, экран блокировки.
- **Приложения** (`user/apps/`): terminal, files, settings, notepad, calculator, browser (HTTP/HTTPS, без CSS/JS/картинок), monitor, installer.
  Отключённые лежат в `user/apps_extra/` (clock, hello, bench).

## Возможности

- Светлая тема по умолчанию, акцент индиго, анимации (окна, меню, док, переключатели, смена страницы настроек); отключаются в Settings.
- Окна: заголовок слева, кнопки справа значками с цветной заливкой при наведении; боковые панели Files/Settings прозрачные (сквозь них видны размытые обои).
- Экран блокировки в стиле Windows: время и дата, Space/клик поднимает крышку, затем аватар и пароль (включается, если у учётной записи есть пароль).
- Пользователи: несколько учётных записей, у каждой свой `/home/<имя>` и `~/.config`; вход на экране блокировки (Tab — следующая запись) и в консоли; `useradd`, `passwd`, `userdel`, `su`, `users`.
- Установщик (Applications → Install FlacOS): разметка GPT, формат FAT32, копирование системы, учётная запись, язык, имя компьютера.
- Команды для экрана: `hz` (проверка частоты/таймера), `resolution WxH` (смена разрешения, сохраняется).
- Диски: ATA с DMA; кадры в QEMU отправляются драйвером virtio-gpu (хост обновляет окно по мере кадров, а не раз в ~30 мс).

## Ограничения и известное

- Сертификаты HTTPS не проверяются; случайные числа из слабого источника (TSC).
- Браузер без CSS, JavaScript, картинок.
- Нет разделения привилегий: у FAT нет владельцев и прав, поэтому пользователи различаются настройками и домашними каталогами, а не защитой файлов.
- Размер установки: диск от 64 МБ; старый буфер экрана при каждой смене разрешения остаётся в памяти (несколько МБ).
- Под VMware видео идёт через GOP прошивки (смена разрешения в Settings там недоступна), сеть по DHCP; запуск не проверялся на живой установке.
- Скрипт `run.bat` должен оставаться с окончаниями строк CRLF (иначе `cmd.exe` ломает метки и продолжения строк).
- README.md в корне отсутствует (удалён вне моих действий); эта страница заменяет его.

## Лицензии сторонних ресурсов

Fluent UI System Icons и Fluent Emoji (MIT), Inter и JetBrains Mono (SIL OFL), курсоры MacTahoe (GPL-3.0); иконки приложений нарисованы самим проектом (`tools/flac_icons.py`),
Limine (BSD-2). Файлы лицензий лежат рядом с исходниками в `tools/icons_src/`, `boot/limine/`.

## Планы

- Сделано: запуск Linux-приложений (статические ELF, musl), картинки и CSS в браузере, проверка сертификатов, звук (AC97), домашние каталоги, порт NetSurf.
- Дальше: динамическая линковка и потоки для Linux-программ, несколько окон и JavaScript в NetSurf, Intel HDA, права доступа к файлам.
