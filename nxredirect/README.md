# nxredirect

**English** · [Русский](#русский)

nxredirect is an Atmosphère **exefs module** (`subsdkN`) for Nintendo Switch games: it intercepts the game's
file opens on its romfs and serves the file from the SD card instead —
`atmosphere/contents/<TitleID>/files/<path>` — when such a file exists, without LayeredFS.
It is part of ModKitNX: the prebuilt modules ship in `romfs/modules/<variant>/subsdk`, and the application
copies the chosen variant to `atmosphere/contents/<TitleID>/exefs/subsdkN` on the console.
The TitleID is not compiled in: the module asks the kernel at run time.

## License

GPL-2.0 — see [`LICENSE`](LICENSE). The module is based on
[exlaunch](https://github.com/shadowninja108/exlaunch) (GPL-2.0); `exlaunch/` is a copy of it with our changes.
`src/nxr_autofix_catalog.h` is GPL-2.0-or-later: the app ModKitNX (GPL-3.0-or-later) includes it too.
Bundled third-party parts keep their own notices: `exlaunch/source/rtld/` (oss-rtld, ISC — `LICENSE.txt` there),
`exlaunch/source/lib/hook/nx64/hook_impl.cpp` (And64InlineHook, MIT — header of the file).
This folder is the complete corresponding source of the binaries in `romfs/modules/`.

## Layout

| path | what |
|---|---|
| `src/` | the module itself (`main.cpp` and headers) |
| `exlaunch/` | exlaunch framework, Makefile, linker script; `exlaunch/source/program/main.cpp` includes `../../../src/main.cpp` |
| `build-romfs-modules.sh` | builds every variant of `romfs/modules/` and can compare them with its `manifest.json` |
| `scripts/`, `hosttest/` | NSO checks (`scripts/check_nso.py`) and host tests of the module logic |
| `nxr_build.py`, `build.py`, `build-diag.py` | the original build-and-gate scripts (Windows + WSL) the modules were produced with |

## Build

Requirements: Linux or WSL (Ubuntu), [devkitPro](https://devkitpro.org/wiki/Getting_Started) with devkitA64
(`DEVKITPRO`, default `/opt/devkitpro`), `make`, `rsync`; Python 3 for the checks.

All variants, bit-identical to `romfs/modules/` (run from the repository root):

```sh
bash nxredirect/build-romfs-modules.sh ~/nxr-out --check romfs/modules
bash nxredirect/build-romfs-modules.sh ~/nxr-out autofix          # one variant
python3 nxredirect/scripts/check_nso.py ~/nxr-out/autofix/subsdk --game-exefs <unpacked game exefs> --compat-nvrm
```

By hand, one variant (the build directory must not contain spaces; use a fresh one per variant —
make compares file times, not flags):

```sh
export DEVKITPRO=/opt/devkitpro
export PATH="$DEVKITPRO/tools/bin:$DEVKITPRO/devkitA64/bin:$PATH"
mkdir -p ~/nxr-build && cp -r nxredirect/exlaunch nxredirect/src ~/nxr-build/
cd ~/nxr-build/exlaunch
make MODULE_NAME=subsdk9 "C_FLAGS=-Wno-error=non-c-typedef-for-linkage <variant flags>"
# result: deploy/subsdk9 — the NSO module (deploy/main.npdm is the exlaunch template one, not used)
```

Code and data do not depend on the build directory, but the GNU build-id (NSO `ModuleId`) does: it hashes
the whole ELF including debug paths. The script maps its temporary directory to the original one
(`-ffile-prefix-map`, `--debug-prefix-map`), so its output matches `romfs/modules/` byte for byte;
a plain manual build differs from it only in those 20 bytes of build-id.

## Variants

| `romfs/modules/` | flags | what for |
|---|---|---|
| `autofix/subsdk` | — | main module: on the stock sdk calls go to its functions, on a replaced sdk its own fixes are used; writes a console passport to the SD |
| `autofix-earlyfs/subsdk` | `-DNXR_EARLY_FS_HOOK` | the same, with the file hook installed at load time — for mods that bring their own module |
| `plain/subsdk` | `-DNXR_NO_AUTOFIX` | no auto-fix, no passport — troubleshooting |
| `diag/subsdk` | `-DNXR_DIAG -DNXR_NO_AUTOFIX` | diagnostic: report `sd:/switch/ModKitNX/logs/<TitleID>/diag-NNNN.txt` |
| `diag-gfx/subsdk` | `-DNXR_DIAG -DNXR_NO_AUTOFIX -DNXR_DIAG_GFX` | diagnostic + graphics report `…/logs/<TitleID>/gfx-NNNN.txt` (black screen) |
| `plain-gfx/subsdk` | `-DNXR_NO_AUTOFIX -DNXR_DIAG_GFX` | graphics report only |
| `autofix-diag/subsdk` | `-DNXR_DIAG` | main module + diagnostic report |
| `autofix-diag-gfx/subsdk` | `-DNXR_DIAG -DNXR_DIAG_GFX` | main module + both reports |
| `autofix-diag-earlyfs/subsdk` | `-DNXR_DIAG -DNXR_EARLY_FS_HOOK` | early hook + diagnostic report |

All are built with `MODULE_NAME=subsdk9`; the file on the console gets the free slot name `subsdkN`.

Reports of the diagnostic variants (`src/nxr_logs.hpp`): one new file per game start in
`sd:/switch/ModKitNX/logs/<TitleID>/` — `diag-NNNN.txt` and `gfx-NNNN.txt`, the last 5 of each kind are kept; the
first line is `TitleID=<16 HEX> BuildID=<40 HEX|?> report=<kind>-<NNNN>`, the time is written inside. Before that
date the module wrote one file to the card root (`sd:/nxredirect-diag.txt`, `sd:/nxredirect-gfx.txt`).

`diag-NNNN.txt` (variants with `-DNXR_DIAG`, `src/nxr_watch.hpp`): the header, then the first 60 file opens and 24
romfs mounts in detail (unchanged format), then a **live part** that the module's own thread rewrites in place every
~2 s (`WriteFile` + `SetFileSize`, no delete or rename): file-open counters, the last 96 events from a lock-free ring
(the hooks only write to memory: no svc, no locks, no IPC), the modules (base .. end of code, GNU build-id — first 16
bytes, any note length: Unity games have a 16-byte one), and a **hang watchdog**:
every ~2 s only the **main** thread is paused for a moment to read its PC/LR and frame-pointer chain (as `module+offset`,
like an Atmosphère crash report); other game threads (from `nn::os::StartThread`) are not touched at all unless the main
thread's signature — PC, LR and a hash of the top 4 return addresses — has not changed for 10 s (PC and LR alone are the
same inside nnSdk's common wait wrapper) — then a `!!! ПОДОЗРЕНИЕ НА ЗАВИСАНИЕ` block and a snapshot of all threads,
once per episode and at most every 10 s while it lasts (before 29.11.2026 — 30 s). A thread sitting on a wait svc
(0x18, 0x1A, 0x1C, 0x34; found as `svc #imm` at PC or PC-4) gets a line with the svc, x0–x3 (zero inside a svc: the
Mesosphère kernel returns only x19–x28), x19/x20 and 16 raw bytes at the key; threads waiting on the same object are
grouped (`W1`, …). In the snapshot cycle the main thread and its group also get x0–x3, x19–x28 and 32 bytes at every
register that points into readable read-write (data/heap) memory, checked with `svcQueryMemory` first. A thread with
one sample says `первая выборка` instead of `0.000 с`. If the game imports `nn::oe::ExecuteProgram` (The Long Dark
does), the diagnostic module hooks it (one more trampoline, diagnostic variants only) and writes
`!!! ExecuteProgram: игра запускает свою программу index N (размер параметра M)` to the ring and straight into the
report file (flushed) before passing the call on — the game's process ends right after it. The header's `BuildID=` is filled for 16-byte ids too
(zero-padded to 20 bytes, as the NSO `ModuleId`). Threads are sampled with `svcSetThreadActivity` (0x32) + `svcGetThreadContext3` (0x33) from
the module's thread only; both are in the stock `main.npdm` of the five checked games, no new rights are added. Since
they are not guaranteed for every game, the module first reads the game's `atmosphere/contents/<TID>/exefs/main.npdm`
from the card and parses the ACI0/ACID svc masks: no 0x25, 0x32 or 0x33 (or no file) — the watchdog stays off
(`сторож выключен: …`), the event ring keeps working. A pause that fails to be lifted 8 times is retried at the start of
every next cycle and reported (`!!! ПАУЗА НЕ СНЯТА`); if the module's thread cannot be created, the header says
`сторож выключен: поток не создан` and the game goes on.
Before 29.11.2026 the report stopped after 60 opens.
Sizes and sha256 are in `romfs/modules/manifest.json` and `romfs/modules/SOURCE.md`.

---

## Русский

nxredirect — **exefs-модуль** Atmosphère (`subsdkN`) для игр Nintendo Switch: перехватывает открытие файлов
игры в её romfs и, если на карте есть файл `atmosphere/contents/<TitleID>/files/<путь>`, отдаёт его — без LayeredFS.
Модуль входит в ModKitNX: готовые модули лежат в `romfs/modules/<вариант>/subsdk`, приложение копирует выбранный
вариант в `atmosphere/contents/<TitleID>/exefs/subsdkN` на консоли. TitleID в модуль не вшит — он спрашивает его у ядра.

**Лицензия** — GPL-2.0 ([`LICENSE`](LICENSE)); основано на [exlaunch](https://github.com/shadowninja108/exlaunch)
(GPL-2.0), `exlaunch/` — его копия с нашими правками. `src/nxr_autofix_catalog.h` — GPL-2.0-or-later: его включает и
приложение ModKitNX (GPL-3.0-or-later). Сторонние части сохраняют свои уведомления:
`exlaunch/source/rtld/` (oss-rtld, ISC), `exlaunch/source/lib/hook/nx64/hook_impl.cpp` (And64InlineHook, MIT).
Эта папка — полный исходный код двоичных файлов из `romfs/modules/`.

**Сборка** — Linux или WSL (Ubuntu), devkitPro с devkitA64 (`DEVKITPRO`, по умолчанию `/opt/devkitpro`), `make`,
`rsync`; для проверок — Python 3. Из корня репозитория:

```sh
bash nxredirect/build-romfs-modules.sh ~/nxr-out --check romfs/modules   # все варианты, сверка с описью
bash nxredirect/build-romfs-modules.sh ~/nxr-out autofix                 # один вариант
```

Вручную — как в английском разделе: `make MODULE_NAME=subsdk9 "C_FLAGS=-Wno-error=non-c-typedef-for-linkage <флаги>"`
в копии `exlaunch/` + `src/` (путь без пробелов, своя свежая папка на каждый вариант), результат — `deploy/subsdk9`.
Код и данные от папки сборки не зависят, а GNU build-id (`ModuleId` в заголовке NSO) зависит: он считается по ELF
вместе с путями отладочной информации. Скрипт подменяет путь временной папки на исходный, поэтому его результат
совпадает с `romfs/modules/` побайтно; ручная сборка отличается только 20 байтами build-id.

**Варианты** и их флаги — таблица выше: `autofix` (основной), `autofix-earlyfs` (ранний перехват, для мода со своим
модулем), `plain` (без автоисправления), `diag`, `diag-gfx`, `plain-gfx`, `autofix-diag`, `autofix-diag-gfx`,
`autofix-diag-earlyfs` (диагностические: отчёт на каждый запуск игры в `sd:/switch/ModKitNX/logs/<TitleID>/` —
`diag-NNNN.txt` и `gfx-NNNN.txt`, последние 5 каждого вида, первая строка `TitleID=… BuildID=… report=…`, время —
внутри; `src/nxr_logs.hpp`; в прежних сборках — один файл в корне карты `sd:/nxredirect-diag.txt`).
**Что пишет `diag-NNNN.txt`** (варианты с `-DNXR_DIAG`, `src/nxr_watch.hpp`): шапку, затем первые 60 открытий файлов и
24 монтирования romfs подробно (формат прежний), затем **живую часть** — её свой поток модуля переписывает по месту
каждые ~2 с (`WriteFile` + `SetFileSize`, без удаления и переименования): счётчики открытий, последние 96 событий
кольца (хуки пишут только в память, без svc, замков и IPC), модули (база .. конец кода) и **сторож зависания**: каждые
~2 с на мгновение на паузу ставится только **главный** поток — его PC/LR и цепочка кадров («модуль+смещение», как в
отчёте Atmosphère); остальные потоки игры (из `nn::os::StartThread`) не трогаются вовсе, пока сигнатура главного —
PC, LR и хеш 4 верхних адресов возврата — не простоит 10 с (одни PC и LR внутри общей обёртки ожидания nnSdk одинаковы
при любом ожидании) — тогда блок `!!! ПОДОЗРЕНИЕ НА ЗАВИСАНИЕ` и снимок всех потоков, раз на эпизод и не чаще раза в
10 с, пока он длится (до 29.11.2026 — 30 с). Поток на svc ожидания (0x18, 0x1A, 0x1C, 0x34; `svc #imm` по PC или
PC-4) — строка с svc, x0–x3 (у потока внутри svc ядро Mesosphère отдаёт только x19–x28 — они нули), x19/x20 и 16
байт сырым hex у ключа; потоки, ждущие один объект, — группой (`W1`, …). В цикле снимка у главного и его группы —
ещё x0–x3, x19–x28 и по 32 байта по каждому регистру, указывающему в читаемую память данных/кучи (права R и W,
проверка `svcQueryMemory` до чтения). Модули — с GNU build-id (первые 16 байт; запись любой длины — у Unity-игр id
16 байт); в шапке `BuildID=` — и для 16-байтового id (дополнен нулями до 20 байт, как `ModuleId` NSO). Поток с одной
выборкой — «первая выборка», а не «0.000 с». Если игра импортирует `nn::oe::ExecuteProgram` (The Long Dark —
да), отладочный модуль перехватывает его (ещё один трамплин, только отладочные варианты) и пишет
«!!! ExecuteProgram: игра запускает свою программу index N (размер параметра M)» в кольцо и сразу в файл отчёта (со
сбросом) до передачи вызова дальше — после него процесс игры завершается. Выборка —
`svcSetThreadActivity` (0x32) + `svcGetThreadContext3` (0x33) только из своего потока; оба есть в родном `main.npdm`
пяти проверенных игр, новых прав модуль не просит. У всех игр они не гарантированы, поэтому модуль сначала читает
`atmosphere/contents/<TID>/exefs/main.npdm` игры с карты и разбирает маски svc в ACI0/ACID: нет 0x25, 0x32 или 0x33
(или нет файла) — сторож выключен («сторож выключен: …»), кольцо событий работает. Паузу, не снятую за 8 попыток,
модуль снимает в начале каждого следующего цикла и пишет «!!! ПАУЗА НЕ СНЯТА»; поток модуля не создался — в шапке
«сторож выключен: поток не создан», игра идёт дальше. До 29.11.2026 отчёт останавливался на 60 открытиях. Каждый
лежит в `romfs/modules/<вариант>/subsdk`; размеры и sha256 — в `romfs/modules/manifest.json` и `SOURCE.md`.
