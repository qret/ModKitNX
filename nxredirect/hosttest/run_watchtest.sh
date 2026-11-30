#!/bin/bash
# Хост-тест «где игра встала» (src/nxr_watch.hpp — кольцо событий, первый журнал,
# таблица потоков, сторож зависания): сборка, прогон и НЕГАТИВНЫЕ ПРОБЫ.
#
#   run_watchtest.sh            — настоящая логика плюс все поломки, общий вердикт
#   run_watchtest.sh none       — только настоящая логика (обязана быть ЗЕЛЁНОЙ)
#   run_watchtest.sh <поломка>  — намеренно испорченная копия (обязана быть КРАСНОЙ)
#   NXR_GAME_NPDM=<main.npdm игры> — ОБЯЗАТЕЛЬНО: разбор прав на svc проверяется на
#   настоящем файле (из своего дампа; в репозиторий не кладётся). Без него тест красный.
#
# Ломается ТОЛЬКО копия во временной папке; файлы проекта не трогаются.
# Ничего не удаляется: каждая проба работает в своей подпапке.
# Запускать из WSL Ubuntu; нужен только g++ (с -pthread), devkitPro не требуется.
set -u

HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$HERE/../src"
WORK="${NXR_WATCHTEST_DIR:-/tmp/nxredirect-watchtest}"

BREAKS="ring-no-claim ring-no-index-check hang-zero sample-no-reset walk-no-bounds handle-pseudo first-no-ready copy-head format-old threads-no-dedupe hang-no-close snap-always snap-no-throttle npdm-no-acid npdm-no-bounds sig-ignored still-zero buildid-only-20 svc-no-pc4 wait-no-lr wait-mem-unchecked dump-all-threads dump-unchecked exec-no-short skip-all"

prepare() {
    d="$1"
    mkdir -p "$d"
    cp -f "$HERE/watch_test.cpp" "$d/"
    cp -f "$SRC/nxr_watch.hpp" "$SRC/nxr_logs.hpp" "$SRC/nxr_path.hpp" "$d/"
}

# brk <файл> <sed-выражение> <строка, которая обязана появиться>
brk() {
    sed -i "$2" "$1"
    grep -qF -- "$3" "$1" || { echo "        поломка не легла: $3"; return 2; }
    return 0
}

apply_break() {
    d="$1"; b="$2"; h="$d/nxr_watch.hpp"; t="$d/watch_test.cpp"
    case "$b" in
        none) ;;
        ring-no-claim)
            # Писатель не захватывает ячейку: два писателя на круг друг от друга
            # пишут её вперемешку — читатель примет склейку за событие.
            brk "$h" 's/            if ((cur & Busy) != 0 || cur > idx ||/            if (false ||/' "if (false ||" ;;
        ring-no-index-check)
            # Читатель не сверяет номер: перезаписанное событие выдаётся за старое.
            brk "$h" 's/            if (a != idx + 1) {/            if (a == 0) {/' "if (a == 0) {" ;;
        hang-zero)
            # Порог зависания 0: любая пауза главного потока — «подозрение».
            brk "$h" 's/    constexpr std::uint64_t HangTicks = 10 \* TickHz;/    constexpr std::uint64_t HangTicks = 0;/' "HangTicks = 0;" ;;
        sample-no-reset)
            # Смена PC/LR не сбрасывает «стоит»: идущий поток считался бы зависшим.
            brk "$h" 's/        if (!t.have || t.pc != pc || t.lr != lr || t.sig != sig) {/        if (!t.have) {/' "        if (!t.have) {" ;;
        sig-ignored)
            # Сигнатура без кадров (только PC и LR, как до 29.11.2026): поток, который между
            # ожиданиями в общей обёртке работал, выглядит стоящим — ложное начало зависания.
            brk "$h" 's/        if (!t.have || t.pc != pc || t.lr != lr || t.sig != sig) {/        if (!t.have || t.pc != pc || t.lr != lr) {/' "t.lr != lr) {" ;;
        still-zero)
            # Одна выборка печатается как «стоит 0.000 с»: не отличить от «сдвинулся».
            brk "$h" 's/        if (!t.have || t.samples < 2) {/        if (!t.have) {/' "        if (!t.have) {" ;;
        buildid-only-20)
            # build-id только 20 байт (прежний поиск): у main Unity-игр (16 байт) — «?».
            brk "$h" 's/                if (d >= 1 \&\& d <= 0x20 \&\& d <= n - i - 16) {/                if (d == 0x14 \&\& d <= n - i - 16) {/' "if (d == 0x14 &&" ;;
        svc-no-pc4)
            # svc ищется только по PC: поток, у которого PC за svc, — «не на svc».
            brk "$h" 's/        if (pc >= 4 \&\& read(pc - 4, \&insn) \&\& IsSvcInsn(insn, \&imm)) {/        if (false) {/' "        if (false) {" ;;
        wait-no-lr)
            # Без аргументов svc группа не сверяет место вызова: разные объекты — в одну группу.
            brk "$h" 's/               (p.args || p.lr == q.lr);/               true;/' "               true;" ;;
        wait-mem-unchecked)
            # Память у ключа читается без проверки доступности: на консоли — падение игры.
            brk "$h" 's/            w.memOk\[k\] = want\[k\] != 0 \&\& w.memAt\[k\] != 0 \&\& readable(w.memAt\[k\], 16);/            w.memOk[k] = want[k] != 0 \&\& w.memAt[k] != 0;/' "w.memAt[k] != 0;" ;;
        dump-all-threads)
            # Регистры и память печатаются у всех потоков, а не у главного и его группы: объём и паузы.
            brk "$h" 's/                if (i != 0 \&\& (g0 == 0 || wg.group\[i\] != g0)) {/                if (false) { (void)g0;/' "(void)g0;" ;;
        dump-unchecked)
            # Память по регистру читается без проверки «данные/куча»: на консоли — чтение чужой памяти.
            brk "$h" 's/                               isData(r.reg\[k\], static_cast<std::uint64_t>(RegDumpBytes));/                               (true || isData(0, 0));/' "(true || isData(0, 0));" ;;
        exec-no-short)
            # Событие ExecuteProgram в кольце печатается как «(пустое событие)»: запуск программы не виден.
            brk "$h" 's/            case KindExec:/            case 99:/' "            case 99:" ;;
        walk-no-bounds)
            # Обход кадров без границ стека: чтение чужой памяти (на консоли — падение).
            brk "$h" 's/        while (n < max && fp != 0 && (fp & 7) == 0 && fp >= lo && hi >= 16 && fp <= hi - 16) {/        while (n < max \&\& fp != 0 \&\& (fp \& 7) == 0) { (void)lo; (void)hi;/' "(void)lo; (void)hi;" ;;
        handle-pseudo)
            # Псевдодескриптор «текущий поток» принят за поле ThreadType.
            brk "$h" 's/            if (h == 0 || (h & 0xFFFF0000u) == 0xFFFF0000u) {/            if (h == 0) {/' "            if (h == 0) {" ;;
        first-no-ready)
            # Ячейка первого журнала не публикуется: подробных строк не будет.
            brk "$h" 's/            m_Slots\[k\].ready.store(1, std::memory_order_release);/            ; \/\* no-ready \*\//' "/* no-ready */" ;;
        copy-head)
            # Длинный путь хранит НАЧАЛО: имя файла (главное) теряется.
            brk "$h" 's/            dst\[3 + i\] = src\[n - keep + i\];/            dst[3 + i] = src[i];/' "dst[3 + i] = src[i];" ;;
        format-old)
            # Подробная строка не в прежнем формате: приложение её не разберёт.
            brk "$h" 's/        o.Add(e.redirected ? "  подменено ДА  " : "  подменено НЕТ ");/        o.Add(e.redirected ? "  подменено: да " : "  подменено НЕТ ");/' "подменено: да" ;;
        threads-no-dedupe)
            # Повтор ThreadType занимает новую ячейку: таблица забивается дублями.
            brk "$h" 's/                if (m_Type\[i\].load(std::memory_order_relaxed) == type) {/                if (false) {/' "                if (false) {" ;;
        hang-no-close)
            # Эпизод не закрывается: «долгая загрузка» выглядит вечным зависанием.
            brk "$h" 's/^                active  = false;/                ; \/\* no-close \*\//' "/* no-close */" ;;
        snap-always)
            # Снимок всех потоков и без подозрения: паузы всех потоков игры раз в 2 с.
            brk "$h" 's/            if (st != State::Suspect) {/            if (false) {/' "            if (false) {" ;;
        snap-no-throttle)
            # Снимок всех в каждом цикле эпизода: паузы всех потоков раз в 2 с, пока стоит.
            brk "$h" 's/            return now >= last \&\& now - last >= FullSnapEvery;/            (void)last; return true;/' "(void)last; return true;" ;;
        npdm-no-acid)
            # Право считается по одному ACI0: загрузчик же требует и ACID.
            brk "$h" 's/        bool Has(int s) const { return parsed && s >= 0 && s < SvcMax && aci\[s\] && acid\[s\]; }/        bool Has(int s) const { return parsed \&\& s >= 0 \&\& s < SvcMax \&\& aci[s]; }/' "&& aci[s]; }" ;;
        npdm-no-bounds)
            # Подблок возможностей не сверяется с размером секции: чтение за файлом.
            brk "$h" 's/        if (off < hdrSize || size % 4 != 0 || off > secSize || size > secSize - off) {/        if (false) {/' "        if (false) {" ;;
        skip-all)
            # Проверки не выполняются вовсе — обязан сработать «затвор нуля».
            brk "$t" 's/^    Test\([A-Za-z]*\)();/    \/\/Test\1();/' "    //TestRing();" ;;
        *)
            echo "неизвестная поломка: $b"; return 2;;
    esac
    return 0
}

run_one() {
    b="$1"
    d="$WORK/$b"
    prepare "$d" || return 2
    apply_break "$d" "$b" || return 2
    if ! (cd "$d" && g++ -std=c++20 -O2 -Wall -Wextra -pthread -o watch_test watch_test.cpp -I. >build.log 2>&1); then
        echo "        (сборка не удалась — считаем красным)"
        tail -3 "$d/build.log"
        return 1
    fi
    (cd "$d" && ./watch_test "${NXR_GAME_NPDM:-}" >run.log 2>&1)
    rc=$?
    if [ "$b" = "none" ]; then
        cat "$d/run.log"
    else
        grep -E "FAIL" "$d/run.log" | head -3
    fi
    [ $rc -ne 0 ] && return 1
    return 0
}

if [ "${1:---all}" = "--all" ]; then
    fails=0
    echo "=== настоящая логика (обязана быть ЗЕЛЁНОЙ) ==="
    if run_one none; then
        echo "  ЗЕЛЕНО — верно"
    else
        echo "  КРАСНО — ПЛОХО: настоящая логика не проходит свой же тест"
        fails=$((fails + 1))
    fi
    for b in $BREAKS; do
        echo "=== негативная проба '$b' (обязана быть КРАСНОЙ) ==="
        run_one "$b"
        rc=$?
        if [ $rc -eq 0 ]; then
            echo "  ЗЕЛЕНО — ПЛОХО: поломка не поймана, проверка пустая"
            fails=$((fails + 1))
        elif [ $rc -eq 2 ]; then
            echo "  ПОЛОМКА НЕ ПРИМЕНИЛАСЬ — ПЛОХО: проба ничего не проверила"
            fails=$((fails + 1))
        else
            echo "  КРАСНО — верно, поломка поймана"
        fi
    done
    echo
    if [ "$fails" -eq 0 ]; then
        echo "ИТОГ: тест зелёный, все $(echo $BREAKS | wc -w) негативных проб поймано"
        exit 0
    fi
    echo "ИТОГ: неудач $fails"
    exit 1
fi

run_one "$1"
exit $?
