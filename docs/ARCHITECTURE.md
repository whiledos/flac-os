# FlacOS — архитектура

FlacOS — учебная ОС для x86-64 с ядром `static` (`static.sys`, C + Rust), устроенным по образцу
Windows NT: HAL → Kernel → Executive (Ob / Mm / Io) → подсистема. Команды и шелл — Linux/zsh-подобные,
файловая структура — своя.

## Слои

| Слой                       | Что это                                  | Где                      |
|----------------------------|------------------------------------------|--------------------------|
| HAL                        | порты, GDT/IDT, PIC/PIT, UART, PS/2, framebuffer, RTC | `static/hal/` |
| Ke                         | старт системы, ловушки, STOP-экран (bugcheck) | `static/ke/`        |
| Mm / Ex                    | физические страницы + пул ядра           | `static/mm/`             |
| Ob                         | единое дерево объектов (`\Device`, `\Driver`, …) | `static/ob/`     |
| Io                         | драйверы, устройства, IRP; ATA, Partmgr, клавиатура, UART, консоль | `static/io/` |
| FSD                        | `fat32rs` — драйвер FAT32 на **Rust**    | `static/fat32rs/`        |
| VFS                        | единое дерево с `/`, таблица монтирования | `static/fs/`            |
| Консольная подсистема      | ввод, редактор строки, Tab, история      | `static/subsys/console.c` |
| Шелл `zsh`                 | интерпретатор (`zsh.c`) + команды (`cmds.c`) | `static/subsys/`     |
| Загрузчик                  | Limine (UEFI) → `static.sys`             | `boot/`                  |

## Загрузка

```
OVMF (UEFI) → /EFI/BOOT/BOOTX64.EFI (Limine) → /boot/static.sys (higher half)
  KiSystemStartup → KiInitializeSystem
    serial → framebuffer → GDT/TSS/IDT → Mm → PIC/PIT + sti → Ob
    → драйверы (FbCon, Kbd8042, Uart16550, Partmgr, Ata) → разбор разделов (GPT/MBR)
    → VFS: монтирование → zsh (читает /etc/zshrc и ~/.zshrc)
```

## Файловая структура (похожа на Linux)

Одно дерево, разделитель `/`. Системный том — корень `/`; остальные тома появляются
в `/mnt/<имя>` (например `hd1p1`).

```
/
  EFI/BOOT/                 загрузчик (BOOTX64.EFI, limine.conf)
  boot/static.sys           ядро
  bin/                      программы (terminal, files, ...)
  usr/bin/desktop           рабочий стол (pid 1)
  usr/share/fonts/          шрифты (*.fnt)
  usr/share/icons/          значки (icons.pak)
  etc/                      hostname, motd, zshrc, flac/system.ini
  var/log/
  home/admin/               домашний каталог (~): .zshrc, .config/, Documents/
  tmp/
  mnt/                      точки монтирования других томов
```

Корень определяется как том, где есть `/boot`. `PATH=/bin:/usr/bin`.

## Пространство имён объектов (`lsobj`)

```
\
  Device\Console, Keyboard0, Serial0
  Device\Harddisk0\Partition0     сырой диск (пользователю: hd0)
  Device\Harddisk0\Partition1     раздел GPT с FAT32 (hd0p1)
  Driver\{FbCon,Kbd8042,Uart16550,Partmgr,Ata,Fat32}
  FileSystem\Fat32  -> \Driver\Fat32
```

Это «ядерный» вид; пользователь видит только дерево VFS. `lsblk` и `df` показывают короткие
имена устройств `hd0`, `hd0p1`.

## Шелл zsh (подмножество)

* промпт как в zsh: `admin@static ~ %` (`PROMPT` с `%n %m %~ %# %F{..} %B`);
* переменные `$VAR ${VAR} $?`, `export`, `unset`, `env`, присваивание `VAR=value`;
* кавычки `'…'` `"…"`, `\`; `~`; glob `* ? [..]` (как в zsh: «no matches found»);
* `|` `>` `>>` `<`, списки `;` `&&` `||`; алиасы; `!!`;
* Tab-дополнение (команды, пути, `$переменные`, с экранированием пробелов),
  история ↑/↓ и в `~/.zsh_history` между перезагрузками, Ctrl-A/E/U/K/W/L/D;
* стартовые файлы: `/FlacOS/Config/zshrc`, `~/.zshrc`.

Команды: `ls cd pwd cat echo mkdir rmdir rm cp mv touch stat tree find grep wc head tail sort uniq tee
seq hexdump xxd cmp clear uname whoami id hostname date uptime free df mount lsblk lsobj dmesg
fastfetch env export unset alias unalias history which source sleep true false help exit reboot
poweroff panic`.

Не реализовано: функции, `if/for/while`, фоновые задачи, регулярные выражения в `grep`
(поиск подстроки с `^`/`$`), права доступа (FAT их не хранит — `ls -l` показывает условные).

## C ↔ Rust

Rust-crate `static_fat32` собирается как `staticlib` для `x86_64-unknown-none`
(`#![no_std]` + `alloc`) и линкуется `ld.lld` вместе с C-объектами:

* глобальный аллокатор Rust = пул ядра (`ExAllocatePool` / `ExFreePool`);
* `panic!` → `KeRustPanic` → bugcheck `RUST_PANIC`;
* `fat32_*` имеют C-ABI тех же сигнатур, что поля `FS_DRIVER` в `include/fs.h`;
  таблица драйвера (`fs/fat32_glue.c`) указывает прямо на Rust.

## Планировщик и процессы

* **Потоки** (`ke/sched.c`): круглый (round-robin) планировщик, `KeSleepMs`, события (`KEVENT`),
  простой цикл `KeIdleLoop`. Ядро **не вытесняется**: поток работает, пока не заблокируется;
  по таймеру вытесняется только код ring 3. Поэтому структуры ядра обходятся без блокировок.
* **Виртуальная память** (`mm/vm.c`): у каждого процесса свой PML4; верхняя половина (ядро, прямое
  отображение памяти, framebuffer) общая, нижняя — пользовательская. Копирование в/из пользователя
  идёт через трансляцию адресов, ошибка страницы в ring 3 завершает процесс.
* **Ring 3** (`hal/syscall.S`, `ke/syscall.c`): `syscall/sysret` (STAR/LSTAR/FMASK), вход через `iretq`,
  ABI в `include/abi.h`. Системные вызовы: файлы, каталоги, `spawn`/`wait`, `mmap`, framebuffer,
  события ввода, сообщения и разделяемая память, статистика, вызов kernel-zsh (для терминала).
* **ELF** (`ke/elf.c`): статические не-PIE x86-64, один RWX-сегмент по адресу 4 МиБ.
* **Linux-совместимость** (`ke/linux.c`): программа без метки `e_ident[EI_OSABI] = 0x56` (её `build.py` ставит всем
  приложениям FlacOS) считается Linux-программой. Для неё включены номера системных вызовов Linux x86-64, стек System V
  (`argc/argv/envp/auxv`), `brk`, анонимные `mmap/munmap`, TLS через `arch_prctl` (FS base и состояние FPU/SSE
  переключаются вместе с потоком). Реализован минимум для статической libc; неизвестный вызов даёт `-ENOSYS` и пишется
  в журнал. У процесса своя таблица дескрипторов (64), свой cwd; файлы — `open/openat/read/write/pread/readv/lseek/
  fstat/stat/getdents64/rename/unlink/mkdir/rmdir/chdir/getcwd/dup/fcntl`, `/dev/null|zero|urandom|tty`, файловый
  `mmap` (приватная копия). stdin — буфер канала/перенаправления шелла, а в текстовой консоли — клавиатура (строками).
  Процессы: `fork/vfork/clone` (без CLONE_THREAD; полная копия адресного пространства, без copy-on-write),
  `execve` (новый образ собирается в новом адресном пространстве и подменяет старое только при успехе), `wait4`,
  `pipe/pipe2` (блокирующее чтение/запись, EOF и EPIPE), `dup2` с закрытием целевого fd, `FD_CLOEXEC`, `kill` самому себе.
  Статический PIE (ET_DYN без интерпретатора) грузится по адресу 4 МиБ и перемещает себя сам. В текстовой консоли
  stdin/stdout — терминал (`TCGETS`, `TIOCGWINSZ`). Не поддержаны: потоки, сигналы, динамический линковщик.
  Тесты: `user/linux/lhello.c`, `lfiles.c`, `lfork.c`, `lpie.c` (`/bin/l*`); настоящая libc (musl) проверяется
  `user/linux/musl/mhello.c` (собирается `zig cc -target x86_64-linux-musl -static`).
  Системные вызовы FlacOS доступны Linux-программам под номерами `1000 + n` (`FlacSyscall`).
* **NetSurf** (`tools/netsurf/`, `user/netsurf/`): браузер NetSurf 3.11 с полноценным движком HTML5/CSS, собранный как
  один статический Linux-исполняемый файл. `fetch.py` скачивает исходники и библиотеки (libcss, libdom, hubbub, ...)
  в `third_party/` (в репозитории их нет), `build.py` собирает всё через `zig cc` без make/perl/gperf (генерируемые
  таблицы делает сам скрипт) и линкует `build/netsurf/netsurf`; `build.py` образа кладёт его в `/bin`. Фронтенд:
  `vgui.c` (окно, панель, шрифты, рисование с clip, сокеты и TLS из SDK FlacOS; заголовки только FlacOS), `ns.c`
  (таблицы NetSurf: окно, plotters, bitmap, layout, таймеры, главный цикл; заголовки только NetSurf), `ns_fetch.c`
  (fetcher http/https: сокеты ядра, TLS с проверкой сертификатов, chunked, gzip через zlib, редиректы, cookie; по завершении fetch
  надо вызвать `fetch_remove_from_queues`, иначе очередь ядра NetSurf встаёт), `vimg.c` (обработчики PNG и JPEG на
  `user/lib/img.c` вместо libpng/libjpeg; GIF и BMP — libnsgif/libnsbmp; SVG — libsvgtiny, а пути рисует `pl_path` в `ns.c` через сглаженную
  заливку `vgui_path_fill`; CSS `mask-image` не поддерживается). Окно в стиле Safari: панель с кнопками и адресной «таблеткой» (имя сайта по центру, замок для https, загрузка бежит по её нижнему краю) и полоса вкладок под ней, видимая от двух вкладок (до 8; рисуется в `vgui.c`, состояние вкладки - в `struct gui_window` в
  `ns.c`; Ctrl+T, Ctrl+W, ссылки с новой вкладкой открываются в ней), без JavaScript;
  запуск: Applications → NetSurf или `netsurf <адрес>`.
  Закладки и история: `ns.c` хранит их в `~/.config/bookmarks.txt` и `history.txt` (звезда в адресной «таблетке», Ctrl+D; кнопка-список и Ctrl+B).
  Страницы `flac:bookmarks` и `flac:history` строит `ns_flac_page` (тема светлая или тёмная по системной), а отдаёт их собственный fetcher схемы
  `flac:` в `ns_fetch.c` (`flac:remove-bookmark?N` и `flac:clear-history` ведут редиректом обратно).
  JavaScript: Duktape из дерева NetSurf и 223 DOM-привязки, которые генерирует `nsgenbind` из `.bnd` и WebIDL (`tools/netsurf/build.py`:
  `build_nsgenbind` собирает генератор через `zig cc` для Windows, парсеры делают bison и flex - `scoop install winflexbison`; в исходниках
  генератора правится имя временного файла: на Windows `name.` теряет точку и совпадает с результатом). Скрипты выполняются при загрузке
  страницы; таймеры срабатывают, но NetSurf строит дерево отрисовки один раз, поэтому изменения DOM после загрузки (таймер, клик) на экране
  не появляются, а события DOM, кроме `load`, в движок не доходят.
* **IPC** (`ke/proc.c`): у процесса почтовый ящик из 64-байтовых сообщений; shared memory — сегменты
  физических страниц, отображаемые в несколько процессов.
* **Ввод**: клавиатура и PS/2-мышь (с колесом) по IRQ 1/12 в кольцевые буферы.

## Драйверы

| Драйвер | Что делает | Где |
|---|---|---|
| PCI | перебор шины (порты 0xCF8/0xCFC), имена известных устройств; `lspci`, страница About | `hal/pci.c` |
| Bochs VGA | смена разрешения на лету через регистры VBE DISPI (`SYS_SET_MODE`) | `hal/bga.c` |
| VMMouse | абсолютный указатель через «чёрный ход» VMware (мышь без захвата в QEMU), PS/2 как запасной вариант | `hal/kbd.c` |
| i8042 | клавиатура и PS/2-мышь с колесом по IRQ 1/12 | `hal/kbd.c` |
| ATA PIO, UART, PIT, RTC | как раньше; PIT 1 кГц, время — TSC (калибровка по PIT ch.2) | `io/ata.c`, `hal/` |
| Intel AC97 | ????: ???? ???????? ????? 48 ??? 16 ??? ?????? ????? bus-master DMA, ?????? ?? 32 ??????? ?? 8 ???; `HalAudioPlayPcm` ???????? ????? PCM (8/16 ???, ????/??????, ????? ???????) ? ????????? ??????? ???????? ?????????????; ????????? ?????? `SYS_AUDIO_*`, ??????? ????? `beep`, `play`, `volume`, ??? Linux-???????? `/dev/dsp` (OSS) | `hal/ac97.c` |
| Intel e1000 | регистры через MMIO BAR0 (`MmMapMmio`: Limine мапит в HHDM только RAM, поэтому BAR получает свой слот PML4 `0xFFFFFA00…`, uncached), кольца DMA в RAM, приём опросом из потока `net` | `net/e1000.c` |

## Сеть

`net/net.c`: Ethernet → ARP (кэш), IPv4 (без фрагментации), ICMP echo, UDP, DNS-клиент (A-записи, кэш),
TCP-клиент (трёхстороннее рукопожатие, повторы, окно, FIN) и блокирующие сокеты. Конфигурация статическая
под QEMU SLIRP: `10.0.2.15/24`, шлюз `10.0.2.2`, DNS `10.0.2.3`. Системные вызовы: `SYS_NET_INFO`,
`SYS_NET_RESOLVE`, `SYS_SOCK_CONNECT/SEND/RECV/CLOSE`, `SYS_PING`, `SYS_ENTROPY`; сокеты закрываются при
завершении процесса (`SockCloseOwner`). Шелл: `ifconfig`, `ping`, `nslookup`.

Приложение `browser` (`user/apps/browser.c`): HTTP/1.1 `GET` (`Connection: close`), редиректы, chunked,
конечный автомат загрузки вперемешку с событиями окна (UI не замирает при чтении), парсер HTML-подмножества
в плоскую модель «слово/перенос/линия/маркер» и построчная раскладка с переносами. HTTPS идёт через `user/lib/tls.c` (TLS 1.2, ECDHE X25519/P-256, AES-128-GCM,
SHA-256 PRF, extended master secret); сертификаты не проверяются. JavaScript, CSS и картинок нет.

## Файловая система FAT32 (Rust)

Чтение, запись, создание, удаление, **rename/перемещение** (запись каталога, у каталогов правится `..`),
усечение и **рост** файла, длинные имена, обновление **FSInfo**, чтение непрерывными кусками кластеров.
`mv` на одном томе — это rename записи, а не копирование.

## Рабочий стол (Fluent)

Процесс `desktop` (pid 1, `user/apps/desktop.c`) — оконный менеджер и композитор в стиле Windows 11:

* скруглённые окна с мягкими тенями, заголовок с кнопками свернуть/развернуть/закрыть, изменение
  размера за края и разворачивание (клиент по запросу пересоздаёт буфер: `M_RESIZE`/`M_RESIZED`);
* панель задач с центрированными значками (закреплённые + запущенные, индикатор у активного),
  меню Start с поиском, быстрые настройки (тема, раскладка, 24 часа), часы и дата;
* тёмная/светлая тема и 8 акцентных цветов, обои Bloom/Gradient/Waves/Solid, генерируемые под акцент;
* шрифт Inter (SIL OFL), запечённый `tools/genfont2.py` в `user/fonts/*.fnt` и устанавливаемый в
  `/FlacOS/Fonts`; сглаженный текст, латиница и кириллица; векторные иконки (`user/lib/ui.c`);
* графика (`user/lib/gfx.c`): альфа-смешивание, скруглённые фигуры с антиалиасингом, тени — целочисленная
  арифметика, FPU не используется.

Приложения: `terminal` (цветовые схемы, форма курсора), `files` (Details/Tiles, сортировка, скрытые
файлы, rename, новая папка), `notepad` (номера строк, подсветка строки, ширина Tab), `monitor`
(график памяти), `clock` (аналоговые/цифровые), **`browser`**, **`settings`** — System, Personalization, Display
(смена разрешения), Time & language, Apps (настройки встроенных программ), About (железо, драйверы, PCI).

Настройки лежат в `~/.config/*.ini` (`desktop.ini`, `terminal.ini`, `files.ini`, `notepad.ini`, …);
после изменения Settings шлёт `M_RELOAD`, композитор перечитывает тему и рассылает окнам `M_THEME`.

Сессия выбирается в `/FlacOS/Config/system.ini` (`session=desktop|console`).

## Что дальше

1. Вытеснение внутри ядра, блокировки, несколько CPU (APIC/SMP).
2. Демонстрационные «настоящие» программы вместо вызова kernel-zsh из терминала: шелл как процесс ring 3,
   псевдотерминал, `fork/exec`-подобный запуск с каналами.
3. Изменяемый размер окон, прозрачность, обои из файла, значки из файлов, drag-and-drop.
4. Свой загрузчик вместо Limine, AHCI/NVMe + блочный кэш, USB, проверка сертификатов TLS (хранилище корневых CA, RSA/ECDSA), CSS и картинки в браузере.
5. Функции и `if/for/while` в zsh, автоподсказки по истории.

## Пользователи

Учётные записи — `/etc/flac/users.ini` (блоки `[имя]` с `uid`, `salt`, `hash`, `home`; хэш — SHA-256 от `соль:пароль`, пустой — без пароля);
из него же генерируется `/etc/passwd` для Linux-программ. Код: `static/subsys/users.c`. У каждого пользователя свой каталог
`/home/<имя>` и свой `~/.config` (тема, настройки приложений): программы узнают текущего пользователя системным вызовом `SYS_USER_INFO`,
рабочий стол проверяет пароль через `SYS_USER_CHECK` (хэши в пользовательское пространство не выдаются). Экран блокировки — это и экран
входа: Tab переключает учётную запись; при смене пользователя окна прежнего закрываются и загружаются настройки нового. В текстовой
консоли при нескольких учётных записях или пароле сначала запрашивается `login:`. Команды: `users`, `useradd`, `passwd`, `userdel`, `su`,
`whoami`, `id`. Linux-программы получают `getuid()`, `HOME`, `USER`, `PWD` текущего пользователя. Разделения привилегий нет: FAT не хранит
владельцев и права, любой может управлять учётными записями — это разделение настроек и файлов по соглашению, а не защита.

## Установка и вход

Приложение installer (Applications → Install FlacOS) разбивает выбранный диск (GPT + раздел ESP), форматирует FAT32, монтирует новый том (SYS_DISK_RESCAN: разделы появляются как /mnt/hd<N+8>p1), копирует систему по файлам и создаёт учётную запись (/etc/flac/users.ini: имя в нижнем регистре, соль, SHA-256 пароля; /etc/passwd) с домашним каталогом /home/<имя> и язык. Запись на системный диск ядро запрещает. Рабочий стол при наличии пароля показывает экран блокировки (меню FlacOS → Lock Screen). Диск работает через bus-master DMA контроллера PIIX (PIO — запасной путь). При старте виден сплэш; при панике и в консольной сессии HalVgpuRelease возвращает экран прошивочному фреймбуферу.

## Диск установки (Setup)

python build.py setup собирает uild/setup.img - тот же образ, но с session=setup в /etc/flac/system.ini. Ядро для setup запускает рабочий стол (ke/main.c), а он (pps/desktop.c, SetupMode) не рисует верхнюю панель, док и значки, не позволяет сворачивать окно и сам запускает installer setup по центру экрана. Установщик (pps/installer.c, SetupMode) копирует систему на выбранный диск, создаёт учётную запись и записывает в новый system.ini session=desktop; кнопка «Restart now» вызывает u_power(1). 
un.bat setup запускает QEMU с setup.img и пустым 	arget.img и с -no-reboot; когда QEMU завершается, python build.py isinstalled проверяет /etc/flac/installed на новом диске, и система стартует уже с него.
