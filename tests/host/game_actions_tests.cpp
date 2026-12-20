// SPDX-License-Identifier: GPL-3.0-or-later
// ModKitNX — хост-тесты правила кнопок страницы игры (source/game_actions.hpp).
#include <cstdio>

#include "game_actions.hpp"
#include "programs_logic.hpp"

using mk::app::decideGameActions;
using mk::app::GameActionsInput;
using mk::app::Reinstall;

static int g_fail = 0, g_pass = 0;
#define CHECK(cond, what)                                                       \
    do {                                                                        \
        if (cond) {                                                             \
            ++g_pass;                                                           \
        } else {                                                                \
            ++g_fail;                                                           \
            std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, what); \
        }                                                                       \
    } while (0)

int main() {
    {   // Не установлено, хватает подмены (пример: «Исправлять нечего», ZBIC нет, мод не выбран).
        GameActionsInput s;
        s.sdkChosen = s.sdkDiffers = true;
        s.moduleHasWork = false;
        const auto a = decideGameActions(s);
        CHECK(a.install && !a.uninstall, "не установлено — Установить");
        CHECK(a.sdkSwap, "хватает подмены — Подменить sdk");
        CHECK(!a.alsoSwaps, "есть «Подменить sdk» — строки «также подменит» нет");
        CHECK(!a.sdkRemove && a.reinstall == Reinstall::None, "нет подмены и переустановки");
    }
    {   // Модулю есть что исправлять (2 из 3) — «Подменить sdk» нет, подмена — в «Установить».
        GameActionsInput s;
        s.sdkChosen = s.sdkDiffers = true;
        s.moduleHasWork = true;
        const auto a = decideGameActions(s);
        CHECK(!a.sdkSwap, "модулю есть работа — без «Подменить sdk»");
        CHECK(a.alsoSwaps, "«Установка также подменит sdk»");
    }
    {   // Нечего исправлять, но ZBIC снимается / выбран мод — подмены мало.
        GameActionsInput s;
        s.sdkChosen = s.sdkDiffers = true;
        s.moduleHasWork = false;
        s.zbicUnpack = true;
        CHECK(!decideGameActions(s).sdkSwap, "ZBIC — без «Подменить sdk»");
        s.zbicUnpack = false;
        s.modChosen = true;
        CHECK(!decideGameActions(s).sdkSwap, "выбран мод — без «Подменить sdk»");
        s.modChosen = false;
        s.sdkChosen = false;
        const auto a = decideGameActions(s);
        CHECK(!a.sdkSwap && !a.alsoSwaps, "sdk не выбрана — ни кнопки, ни строки");
    }
    {   // Gurei: каталогу делать нечего, ZBIC нет, мод не выбран, но у sdk есть пробелы, которые модуль не восполнит
        // (nn::friends). «Подменить sdk» не показывается, «Установить» = только подмена sdk (план «Подменить sdk»).
        GameActionsInput s;
        s.sdkChosen = s.sdkDiffers = true;
        s.moduleHasWork = false;
        s.sdkGaps = true;
        auto a = decideGameActions(s);
        CHECK(!a.sdkSwap, "неустранимые пробелы — без «Подменить sdk»");
        CHECK(a.install && a.installSwapOnly, "неустранимые пробелы — «Установить» = только подмена");
        CHECK(!a.alsoSwaps, "только подмена — строки «также подменит» нет");
        s.debugChosen = true;
        a = decideGameActions(s);
        CHECK(a.install && !a.installSwapOnly && a.alsoSwaps, "отладочная сборка — ставится модуль, подмена в нём");
        s.debugChosen = false;
        s.moduleHasWork = true;
        a = decideGameActions(s);
        CHECK(!a.installSwapOnly && a.alsoSwaps, "модулю есть работа — полная установка");
        s.moduleHasWork = false;
        s.zbicUnpack = true;
        CHECK(!decideGameActions(s).installSwapOnly, "ZBIC — полная установка");
        s.zbicUnpack = false;
        s.modChosen = true;
        CHECK(!decideGameActions(s).installSwapOnly, "выбран мод — полная установка");
        s.modChosen = false;
        s.swapPresent = s.swapOurs = true;
        a = decideGameActions(s);
        CHECK(!a.installSwapOnly && a.sdkRemove && a.uninstall && a.uninstallSwapOnly,
              "наша подмена уже стоит — «Установить» полная, снимает «Удалить установленное» (только подмену)");
        s.swapPresent = s.swapOurs = false;
        s.sdkGaps = false;
        a = decideGameActions(s);
        CHECK(a.sdkSwap && !a.installSwapOnly, "без пробелов — «Подменить sdk», «Установить» как прежде");
        s.sdkGaps = true;
        s.moduleInstalled = true;
        a = decideGameActions(s);
        CHECK(!a.install && !a.installSwapOnly, "модуль стоит — «Установить» нет");
    }
    {   // Pokémon Legends: Z-A (sdk игры 19.3.11, прошивка 19.0.1): подмена не нужна, ZBIC нет, модулю нечего
        // исправлять, пробелов нет — игре ничего не нужно.
        GameActionsInput s;
        s.swapNotNeeded = true;
        s.moduleHasWork = false;
        auto a = decideGameActions(s);
        CHECK(a.nothingNeeded && !a.install && !a.installModOnly, "модов нет — «ничего не нужно», без «Установить»");
        CHECK(!a.sdkChoice && !a.debugToggle && !a.sdkSwap && !a.alsoSwaps, "модов нет — без выбора sdk и флажка");
        CHECK(!a.uninstall && a.reinstall == Reinstall::None && !a.sdkRemove, "модов нет — других кнопок нет");
        // Мод в списке есть, но выбрано «Без мода» (modChosen = false) — как без модов: см. проверки выше.
        s.modChosen = s.modDiffers = true;
        a = decideGameActions(s);
        CHECK(a.install && a.installModOnly && !a.nothingNeeded, "мод выбран — «Установить мод»");
        CHECK(!a.sdkChoice && a.debugToggle && !a.alsoSwaps && !a.sdkSwap, "мод — флажок есть, выбора sdk нет");
        s.debugChosen = true;
        a = decideGameActions(s);
        CHECK(a.installModOnly && a.debugToggle, "отладочная с модом — та же кнопка");
        s.debugChosen = false;
        s.moduleInstalled = true;
        a = decideGameActions(s);
        CHECK(!a.install && !a.installModOnly && !a.nothingNeeded && a.uninstall, "модуль стоит — «Удалить установленное»");
        CHECK(a.reinstall == Reinstall::OtherMod && a.sdkChoice && a.debugToggle, "модуль стоит — прежние правила");
        s.modChosen = s.modDiffers = false;
        a = decideGameActions(s);
        CHECK(a.uninstall && a.reinstall == Reinstall::None && !a.nothingNeeded, "модуль стоит без модов — только удалить");
        s.moduleInstalled = false;
        // Любая работа — прежние правила.
        s.moduleHasWork = true;
        CHECK(!decideGameActions(s).nothingNeeded && decideGameActions(s).install, "модулю есть работа — «Установить»");
        s.moduleHasWork = false;
        s.sdkGaps = true;
        CHECK(!decideGameActions(s).nothingNeeded, "пробелы sdk — не «ничего не нужно»");
        s.sdkGaps = false;
        s.zbicUnpack = true;
        a = decideGameActions(s);
        CHECK(!a.nothingNeeded, "ZBIC — не «ничего не нужно»");
        // Прошивка игре подходит, а Atmosphère ZBIC не умеет (HOS 22.1.0 + AMS 1.11.1): нужна установка без подмены sdk.
        CHECK(a.install && !a.installModOnly && !a.installSwapOnly && !a.alsoSwaps && !a.sdkSwap,
              "ZBIC при подходящей прошивке — «Установить» без подмены sdk");
        s.zbicUnpack = false;
        s.swapNotNeeded = false;
        CHECK(!decideGameActions(s).nothingNeeded, "подмена нужна — не «ничего не нужно»");
        s.swapNotNeeded = true;
        s.swapPresent = s.swapOurs = true;
        a = decideGameActions(s);
        CHECK(!a.nothingNeeded && a.sdkRemove && a.install && a.uninstall && a.uninstallSwapOnly,
              "наша подмена стоит — снимает «Удалить установленное», прежние правила");
        s.swapPresent = s.swapOurs = false;
        s.diagReport = true;
        a = decideGameActions(s);
        CHECK(a.nothingNeeded && a.diagReport && a.collectLogs, "ничего не нужно — отчёты по-прежнему видны");
    }
    {   // Прежние случаи не задевает: по умолчанию подмена считается нужной.
        GameActionsInput s;
        const auto a = decideGameActions(s);
        CHECK(a.install && !a.nothingNeeded && !a.installModOnly && a.sdkChoice && a.debugToggle, "по умолчанию — «Установить»");
    }
    {   // Наша подмена стоит — только «Удалить подмену»; чужая — ничего.
        GameActionsInput s;
        s.swapPresent = s.swapOurs = true;
        s.sdkChosen = s.sdkDiffers = true;
        s.moduleHasWork = false;
        auto a = decideGameActions(s);
        CHECK(a.sdkRemove && !a.sdkSwap && a.uninstall, "наша подмена — снимает «Удалить установленное», без «Подменить»");
        s.swapOurs = false;
        a = decideGameActions(s);
        CHECK(!a.sdkRemove && !a.sdkSwap && !a.alsoSwaps && !a.uninstallSwapOnly, "чужая подмена — не трогаем");
    }
    {   // Установлено без причины — «Удалить установленное», без «Установить» и «Переустановить».
        GameActionsInput s;
        s.moduleInstalled = true;
        const auto a = decideGameActions(s);
        CHECK(!a.install && a.uninstall && a.reinstall == Reinstall::None, "установлено — только удалить");
        CHECK(!a.alsoSwaps, "без переустановки — строки «также подменит» нет");
    }
    {   // Причины переустановки и их порядок.
        GameActionsInput s;
        s.moduleInstalled = true;
        s.receiptStale = true;
        s.debugChosen = true;
        CHECK(decideGameActions(s).reinstall == Reinstall::Stale, "устарело — первая причина");
        s.zbicLeft = true;
        CHECK(decideGameActions(s).reinstall == Reinstall::Stale, "устарело важнее оставшегося ZBIC");
        s.receiptStale = false;
        s.partialInstall = true;
        CHECK(decideGameActions(s).reinstall == Reinstall::Zbic, "модуль стоит, ZBIC не снят — «Переустановить»");
        s.partialInstall = false;
        s.zbicLeft = false;
        CHECK(decideGameActions(s).reinstall == Reinstall::ToDebug, "флажок отладки включён — ToDebug");
        s.debugChosen = false;
        s.debugInstalled = true;
        CHECK(decideGameActions(s).reinstall == Reinstall::ToPlain, "флажок снят у отладочной — ToPlain");
        s.debugInstalled = false;
        s.modDiffers = true;
        CHECK(decideGameActions(s).reinstall == Reinstall::OtherMod, "другой мод");
        s.modDiffers = false;
        s.sdkChosen = s.sdkDiffers = true;
        auto a = decideGameActions(s);
        CHECK(a.reinstall == Reinstall::OtherSdk && a.alsoSwaps, "другая sdk — переустановить, подменит");
        s.sdkDiffers = false;
        CHECK(decideGameActions(s).reinstall == Reinstall::None, "та же sdk — без причины");
    }
    {   // Отчёты: кнопка отчёта — по отчёту отладки, логи — по любому отчёту.
        GameActionsInput s;
        auto a = decideGameActions(s);
        CHECK(!a.diagReport && !a.collectLogs, "отчётов нет — кнопок нет");
        s.crashReport = true;
        a = decideGameActions(s);
        CHECK(!a.diagReport && a.collectLogs, "только падение — логи есть, отчёта нет");
        s.crashReport = false;
        s.diagReport = true;
        a = decideGameActions(s);
        CHECK(a.diagReport && a.collectLogs, "отчёт отладки — обе кнопки");
    }
    {   // Игра из нескольких программ: установлено частично — «Переустановить» с причиной.
        GameActionsInput s;
        s.moduleInstalled = true;
        s.partialInstall = true;
        auto a = decideGameActions(s);
        CHECK(a.uninstall && a.reinstall == Reinstall::Partial, "частично — Удалить и Переустановить (частично)");
        s.receiptStale = true;
        a = decideGameActions(s);
        CHECK(a.reinstall == Reinstall::Stale, "устаревшая установка важнее частичной");
    }
    {   // В самой игре нашего нет, в папке её программы — есть: «Удалить» (полное), без «только подмены».
        GameActionsInput s;
        s.othersInstalled = true;
        s.swapPresent = s.swapOurs = true;
        auto a = decideGameActions(s);
        CHECK(a.install && a.uninstall && !a.uninstallSwapOnly, "чужие программы — полное удаление");
        GameActionsInput n;   // «ничего не нужно», но в папке программы наше осталось — удалить можно
        n.swapNotNeeded = true;
        n.moduleHasWork = n.sdkGaps = false;
        n.othersInstalled = true;
        a = decideGameActions(n);
        CHECK(!a.nothingNeeded && a.uninstall, "ничего не нужно, но наше в папке программы — Удалить есть");
    }
    {   // Золотой: без программ (по умолчанию) — те же ответы, что раньше.
        GameActionsInput s;
        s.moduleInstalled = true;
        const auto a = decideGameActions(s);
        CHECK(a.uninstall && a.reinstall == Reinstall::None && !a.install, "однопрограммная: установлено — как раньше");
    }
    // ---------------- игра из нескольких программ (source/programs_logic.hpp)
    using mk::app::ProgramLine;
    auto line = [](uint64_t id, int index, bool installed, bool module, bool swap, int launches) {
        ProgramLine l;
        l.id = id;
        l.index = index;
        l.installed = installed;
        l.module = module;
        l.swap = swap;
        l.target = mk::app::programIsTarget(index, installed, launches);
        return l;
    };
    const uint64_t A = 0x01007A700A87C000ULL;
    {   // Находка 1: основная — модуль и наша подмена, подпрограмма — модуль без подмены — частично.
        const std::vector<ProgramLine> v = {line(A, 0, true, true, true, 1), line(A + 1, 1, true, true, true, 1),
                                            line(A + 2, 2, true, true, false, 1)};
        CHECK(mk::app::partialInstall(v), "подпрограмма без подменённой sdk при подмене в основной — частично");
        std::vector<ProgramLine> ok = v;
        ok[2].swap = true;
        CHECK(!mk::app::partialInstall(ok), "везде модуль и подмена — полностью");
        ok[2].module = false;
        CHECK(mk::app::partialInstall(ok), "подпрограмма без модуля — частично");
        const std::vector<ProgramLine> one = {line(A, 0, true, true, true, 1), line(A + 2, 2, false, false, false, 1)};
        CHECK(mk::app::partialInstall(one), "в подпрограмме ничего — частично");
        const std::vector<ProgramLine> none = {line(A, 0, false, false, false, 1), line(A + 2, 2, false, false, false, 1)};
        CHECK(!mk::app::partialInstall(none), "нигде ничего — не частично (просто не установлено)");
    }
    {   // Находка 1: sdk для подпрограмм.
        const std::string sha = std::string(64, 'a');
        const std::vector<std::pair<std::string, std::string>> found = {{"sdmc:/x/other", std::string(64, 'b')},
                                                                        {"sdmc:/x/same", sha}};
        CHECK(mk::app::subprogramSdk("sdmc:/chosen", sha, found, "", "") == "sdmc:/chosen", "выбранная — она");
        CHECK(mk::app::subprogramSdk("", sha, found, "", "") == "sdmc:/x/same", "не выбрана — найденная с sha квитанции");
        CHECK(mk::app::subprogramSdk("", sha, {}, "sdmc:/main/exefs/sdk", sha) == "sdmc:/main/exefs/sdk",
              "найденной нет — файл подмены основной программы (sha совпал)");
        CHECK(mk::app::subprogramSdk("", sha, {}, "sdmc:/main/exefs/sdk", std::string(64, 'c')).empty(),
              "негатив: файл основной не тот (sha другой) — без подмены");
        CHECK(mk::app::subprogramSdk("", "", found, "sdmc:/main/exefs/sdk", sha).empty(),
              "в основной нашей подмены нет — без подмены (как раньше)");
    }
    {   // Находка 2: цели при неизвестном признаке — подпрограмма с нашей квитанцией остаётся целью.
        CHECK(mk::app::programIsTarget(0, false, 0), "индекс 0 — всегда цель");
        CHECK(mk::app::programIsTarget(2, true, -1) && !mk::app::programIsTarget(1, false, -1),
              "признак не известен: с нашей квитанцией — цель, без — нет");
        CHECK(mk::app::programIsTarget(1, false, 1) && !mk::app::programIsTarget(1, false, 0), "признак известен — по нему");
        CHECK(!mk::app::programIsTarget(-1, true, 1), "программы больше нет в cnmt — не цель установки");
        const std::vector<ProgramLine> v = {line(A, 0, true, true, true, -1), line(A + 1, 1, false, false, false, -1),
                                            line(A + 2, 2, true, true, false, -1)};
        CHECK(mk::app::partialInstall(v), "признак не известен, …C002 без подмены — всё равно частично");
    }
    {   // Признак не известен, наша подпрограмма стоит — игра запускает свои программы.
        std::vector<ProgramLine> v = {line(A, 0, true, true, true, -1), line(A + 1, 1, false, false, false, -1),
                                      line(A + 2, 2, true, true, true, -1)};
        CHECK(mk::app::effectiveLaunches(-1, v) == 1, "стоит наша подпрограмма — признак 1");
        CHECK(mk::app::effectiveLaunches(0, v) == 0 && mk::app::effectiveLaunches(1, v) == 1, "известный признак — как есть");
        CHECK(!v[1].target, "до пересчёта …C001 не цель");
        mk::app::retarget(v, mk::app::effectiveLaunches(-1, v));
        CHECK(v[1].target && mk::app::partialInstall(v), "после пересчёта …C001 — цель, установка частичная");
        const std::vector<ProgramLine> none = {line(A, 0, true, true, true, -1), line(A + 1, 1, false, false, false, -1)};
        CHECK(mk::app::effectiveLaunches(-1, none) == -1, "наших подпрограмм нет — признак не известен");
        const std::vector<ProgramLine> left = {line(A, 0, true, true, true, -1), line(A + 7, -1, true, true, true, -1)};
        CHECK(mk::app::effectiveLaunches(-1, left) == -1, "осталась только папка программы, убранной обновлением, — не считается");
    }
    {   // Код части программ не прочитан — «Установить» не сводится к «только подмене sdk» и к «ничего не нужно».
        GameActionsInput s;
        s.sdkChosen = s.sdkDiffers = true;
        s.moduleHasWork = false;
        s.sdkGaps = false;
        auto a = decideGameActions(s);
        CHECK(a.sdkSwap, "все программы прочитаны, модулю нечего делать — «Подменить sdk» (как раньше)");
        s.programsNotChecked = true;
        a = decideGameActions(s);
        CHECK(a.install && !a.sdkSwap && !a.installSwapOnly && a.alsoSwaps, "непрочитанная программа — полная установка");
        s.sdkGaps = true;
        a = decideGameActions(s);
        CHECK(!a.installSwapOnly, "непрочитанная программа и пробелы — не «только подмена»");
        GameActionsInput n;
        n.swapNotNeeded = true;
        n.moduleHasWork = n.sdkGaps = false;
        n.programsNotChecked = true;
        a = decideGameActions(n);
        CHECK(!a.nothingNeeded && a.install, "непрочитанная программа — не «Игре ничего не нужно»");
    }
    {   // На какие программы операция.
        const std::vector<ProgramLine> none;
        CHECK(mk::app::programTargets(A, none, true, false, -1, none) == std::vector<uint64_t>({A}),
              "золотой: однопрограммная — только она (установка)");
        CHECK(mk::app::programTargets(A, none, false, false, -1, none) == std::vector<uint64_t>({A}),
              "золотой: однопрограммная — только она (снятие)");
        const std::vector<ProgramLine> p = {line(A, 0, false, false, false, 1), line(A + 1, 1, false, false, false, 1),
                                            line(A + 2, 2, false, false, false, 1)};
        CHECK(mk::app::programTargets(A, p, true, false, 1, none) == std::vector<uint64_t>({A, A + 1, A + 2}),
              "запускает — установка во все");
        CHECK(mk::app::programTargets(A, p, true, false, 0, none) == std::vector<uint64_t>({A}), "не запускает — только игра");
        std::vector<ProgramLine> q = p;
        q[2].installed = true;
        CHECK(mk::app::programTargets(A, q, true, false, -1, none) == std::vector<uint64_t>({A, A + 2}),
              "признак не известен — игра и подпрограмма с нашей квитанцией");
        const std::vector<ProgramLine> subs = {line(A + 2, -1, true, true, false, 0), line(A + 5, -1, true, false, true, 0)};
        CHECK(mk::app::programTargets(A, p, false, false, 1, subs) == std::vector<uint64_t>({A, A + 2, A + 5}),
              "снятие — игра и все папки подпрограмм с нашей квитанцией");
        CHECK(mk::app::programTargets(A, p, false, true, 1, subs) == std::vector<uint64_t>({A, A + 5}),
              "снятие подмены — только папки с нашей подменой");
    }
    {   // Р-44 (оператор 06.12.2026): пробелы sdk («не восполнит», в том числе сильные и зовущиеся rtld при запуске)
        // не добавляют шага подтверждения и не меняют кнопки сверх правила Р-40 («Подменить sdk» только без пробелов;
        // при одних пробелах «Установить» = только подмена, кроме отладочной). Сторож: новое поле во входе или в ответе
        // (например «подтвердить пробелы» или «пробел rtld») ломает сборку здесь — его надо сверить с Р-44.
        [[maybe_unused]] auto [i1, i2, i3, i4, i5, i6, i7, i8, i9, i10, i11, i12, i13, i14, i15, i16, i17, i18, i19, i20] =
            GameActionsInput{};
        [[maybe_unused]] auto [o1, o2, o3, o4, o5, o6, o7, o8, o9, o10, o11, o12, o13, o14] = mk::app::GameActions{};
        // Перебор всех 2^19 входов (кроме sdkGaps): с пробелами против того же входа без пробелов.
        int combos = 0, bad = 0;
        for (unsigned m = 0; m < (1u << 19); ++m) {
            GameActionsInput s;
            bool* f[19] = {&s.moduleInstalled, &s.receiptStale, &s.debugInstalled, &s.debugChosen, &s.modChosen,
                           &s.modDiffers, &s.sdkChosen, &s.sdkDiffers, &s.swapPresent, &s.swapOurs, &s.moduleHasWork,
                           &s.swapNotNeeded, &s.zbicUnpack, &s.diagReport, &s.crashReport, &s.partialInstall,
                           &s.othersInstalled, &s.programsNotChecked, &s.zbicLeft};
            for (int k = 0; k < 19; ++k) *f[k] = (m >> k) & 1u;
            s.sdkGaps = false;
            const auto b = decideGameActions(s);
            s.sdkGaps = true;
            const auto g = decideGameActions(s);
            GameActionsInput e = s;
            if (e.programsNotChecked) e.moduleHasWork = true;
            bool ok = true;
            ok &= !(b.install && !g.install);   // пробелы не отнимают «Установить»
            ok &= !g.sdkSwap;                   // Р-40: с пробелами «Подменить sdk» нет
            ok &= !g.nothingNeeded;             // с пробелами игре что-то нужно
            ok &= g.installSwapOnly == (g.install && !e.swapPresent && e.sdkDiffers && mk::app::onlySwapToDo(e) &&
                                        !e.debugChosen);   // Р-40: формула «только подмена»
            if (!b.nothingNeeded && !b.installModOnly) {   // ветвь обычных кнопок — всё, кроме подмены, как без пробелов
                ok &= g.install == b.install && g.uninstall == b.uninstall && g.reinstall == b.reinstall &&
                      g.sdkRemove == b.sdkRemove && g.uninstallSwapOnly == b.uninstallSwapOnly &&
                      g.diagReport == b.diagReport && g.collectLogs == b.collectLogs &&
                      g.sdkChoice == b.sdkChoice && g.debugToggle == b.debugToggle;
            }
            ++combos;
            if (!ok && ++bad <= 3) std::fprintf(stderr, "Р-44: вход 0x%05x — пробелы изменили кнопки сверх Р-40\n", m);
        }
        CHECK(combos == (1 << 19) && bad == 0, "Р-44: пробелы sdk не меняют кнопки сверх Р-40 (все входы)");
        // Сильные пробелы, в том числе зовущиеся rtld (без них игра не запустится), для правила кнопок — тот же sdkGaps:
        // «Установить» есть и выполняется сразу, отдельного шага нет.
        GameActionsInput s;
        s.sdkChosen = s.sdkDiffers = true;
        s.moduleHasWork = true;
        s.sdkGaps = true;
        const auto a = decideGameActions(s);
        CHECK(a.install && a.alsoSwaps && !a.sdkSwap && !a.installSwapOnly,
              "Р-44: модулю есть работа и пробелы — обычная установка, без шага подтверждения");
    }
    std::printf("game_actions: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
