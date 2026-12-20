// SPDX-License-Identifier: GPL-3.0-or-later
// ModKitNX — какие кнопки показать на странице игры. Одна чистая функция от состояния (без borealis и платформы),
// её проверяют хост-тесты (tests/host/game_actions_tests.cpp); экран (ui/src/game_activity.cpp) только рисует ответ.
//
// Правила:
//   - «Подменить sdk» — только когда одной подмены достаточно: выбрана sdk, модулю для неё нечего исправлять и
//     нечего «не восполнит», снимать ZBIC не нужно, мод не выбран, и в папке игры sdk ещё не лежит. Иначе подмена
//     выбранной sdk входит в «Установить» — тогда у кнопки строка «Установка также подменит sdk на …».
//   - Делать, кроме подмены, нечего, но у sdk есть пробелы, которые модуль не восполнит («Не восполнит»): модуль их
//     не закроет, поэтому «Установить» выполняет ТОЛЬКО подмену sdk — тот же план, что «Подменить sdk» (без модуля и
//     без main.npdm), строка «Установка подменит sdk на … — больше ничего не нужно». Исключение — отмечена
//     «Отладочная сборка»: тогда ставится модуль (он и пишет отчёт отладки).
//   - Наша подмена уже стоит — «Подменить sdk» нет. Отдельной «Удалить подмену» в блоке sdk НЕТ (решение оператора
//     20.11.2026: две красные кнопки на одно и то же): снимает всё «Удалить установленное» — модуль стоит —
//     удаление по квитанции (подмена в ней), стоит только наша подмена — снятие подмены (uninstallSwapOnly).
//     Нужна снова одна подмена — ставится заново. Чужую подмену не трогаем.
//   - Модуль не установлен — «Установить». Установлен — «Удалить установленное» (опасная), а «Переустановить» —
//     только при причине: установка устарела, осталось сжатие ZBIC (Atmosphère его не умеет), вид сборки (обычная / отладочная) не совпадает с флажком, выбран
//     другой мод или другая sdk, чем в установке.
//   - Игре ничего не нужно: sdk игры не новее прошивки (подмена не нужна), ZBIC снимать не нужно, модулю нечего
//     исправлять из каталога и нет пробелов sdk, которые требуют модуля. Тогда, пока модуль не установлен и наша
//     подмена не стоит:
//       - модов нет или выбрано «Без мода» — ни «Установить», ни выбора sdk, ни флажка «Отладочная сборка»; вместо них строка «Игре ничего
//         не нужно» (nothingNeeded);
//       - мод выбран — «Установить мод»: модуль и мод без подмены sdk, флажок «Отладочная сборка» остаётся, выбора
//         sdk нет (installModOnly); выбрано «Без мода» — как без модов.
//     Модуль или подмена уже стоят — кнопки как обычно (удалить, переустановить с причиной).
//   - «Отчёт отладки» — только если у игры есть отчёт; «Собрать логи для отправки» — если есть отчёт модуля или
//     отчёт Atmosphère о падении этой игры.
//   - Игра из нескольких программ (30.11.2026): подмена стоит не во всех нужных программах — «Переустановить» с
//     причиной «установлено частично» (после устаревшей установки); в самой игре нашего нет, а в папке другой её
//     программы есть — «Удалить установленное» (снимет и папки программ). Без таких программ — всё как раньше.
//   - Код части программ не прочитан (programsNotChecked) — модулю «есть работа»: ни «только подмены sdk», ни «ничего
//     не нужно» (ZBIC и импорты непрочитанной программы не известны).
#pragma once

namespace mk::app {

struct GameActionsInput {
    bool moduleInstalled = false;   // наш модуль стоит (квитанция со слотом модуля)
    bool receiptStale = false;      // модуль на карте не совпадает с квитанцией
    bool debugInstalled = false;    // стоит отладочная сборка
    bool debugChosen = false;       // флажок «Отладочная сборка»
    bool modChosen = false;         // выбран мод
    bool modDiffers = false;        // выбранный мод (или «без мода») не тот, что в установке
    bool sdkChosen = false;         // выбрана sdk для подмены
    bool sdkDiffers = false;        // выбранная sdk не та, что стоит нашей подменой (или подмены нет)
    bool swapPresent = false;       // в папке игры лежит exefs/sdk
    bool swapOurs = false;          // её положили мы (квитанция)
    bool moduleHasWork = true;      // модулю есть что исправлять из каталога для выбранной sdk, а без выбора — для
                                    // текущей (неизвестно — да)
    bool sdkGaps = false;           // у этой sdk есть пробелы, которые модуль не восполнит
    bool swapNotNeeded = false;     // sdk игры не новее прошивки — подмена не нужна
    bool zbicUnpack = false;        // установка снимет ZBIC
    bool diagReport = false;        // у игры есть отчёт отладки
    bool crashReport = false;       // есть отчёт Atmosphère о падении этой игры
    bool partialInstall = false;    // игра из нескольких программ: подмена стоит не во всех нужных программах
    bool othersInstalled = false;   // наша квитанция есть в папке другой программы этой игры
    bool programsNotChecked = false;  // код части программ игры не прочитан: их ZBIC и импорты не известны
    bool zbicLeft = false;          // код игры прочитан: сжатие ZBIC есть, Atmosphère его не умеет, и оно не снято
};

enum class Reinstall { None, Stale, Zbic, ToDebug, ToPlain, OtherMod, OtherSdk, Partial };

struct GameActions {
    bool install = false;           // «Установить»
    bool uninstall = false;         // «Удалить установленное» (опасная)
    Reinstall reinstall = Reinstall::None;   // «Переустановить» и почему; None — кнопки нет
    bool sdkSwap = false;           // «Подменить sdk»
    bool sdkRemove = false;         // стоит наша подмена (своей кнопки нет — снимает «Удалить установленное»)
    bool uninstallSwapOnly = false; // «Удалить установленное» = снять нашу подмену (модуля нет)
    bool alsoSwaps = false;         // строка «Установка также подменит sdk на …»
    bool installSwapOnly = false;   // «Установить» = только подмена sdk (план «Подменить sdk»), строка «больше ничего»
    bool nothingNeeded = false;     // игре ничего не нужно и модов нет: строка вместо «Установить»
    bool installModOnly = false;    // «Установить мод»: модуль и мод, без подмены sdk
    bool sdkChoice = true;          // показывать выбор sdk
    bool debugToggle = true;        // показывать флажок «Отладочная сборка»
    bool diagReport = false;        // «Отчёт отладки»
    bool collectLogs = false;       // «Собрать логи для отправки»
};

// Кроме подмены sdk, делать нечего: модулю нечего исправлять из каталога, ZBIC не снимается, мод не выбран.
inline bool onlySwapToDo(const GameActionsInput& s) {
    return s.sdkChosen && !s.moduleHasWork && !s.zbicUnpack && !s.modChosen;
}

// Одной подмены sdk достаточно — модулю делать нечего и пробелов, которые он не восполнит, нет.
inline bool swapIsEnough(const GameActionsInput& s) { return onlySwapToDo(s) && !s.sdkGaps; }

// Игре ничего не нужно: подмена sdk не нужна и не стоит, ZBIC не снимается, модулю нечего исправлять и нечего
// восполнять.
inline bool gameNeedsNothing(const GameActionsInput& s) {
    return s.swapNotNeeded && !s.swapPresent && !s.zbicUnpack && !s.moduleHasWork && !s.sdkGaps;
}

inline GameActions decideGameActions(const GameActionsInput& in) {
    // Код части программ не прочитан — их ZBIC и импорты не известны: считаем, что модулю есть работа (как «не
    // посчитано» у одной программы). Тогда нет ни «только подмены sdk», ни «Игре ничего не нужно» — «Установить»
    // строит план по живым файлам каждой программы и снимет ZBIC там, где он есть. Лишний модуль безвреден, не
    // снятый ZBIC — игра не запустится на старой Atmosphère.
    GameActionsInput s = in;
    if (s.programsNotChecked) s.moduleHasWork = true;
    GameActions a;
    if (!s.moduleInstalled && !s.othersInstalled && gameNeedsNothing(s)) {
        a.nothingNeeded = !s.modChosen;
        a.installModOnly = s.modChosen;
        a.install = s.modChosen;
        a.sdkChoice = false;
        a.debugToggle = s.modChosen;
        a.diagReport = s.diagReport;
        a.collectLogs = s.diagReport || s.crashReport;
        return a;
    }
    const bool foreignSwap = s.swapPresent && !s.swapOurs;
    a.sdkRemove = s.swapPresent && s.swapOurs;
    a.sdkSwap = !s.swapPresent && swapIsEnough(s);
    if (!s.moduleInstalled) {
        a.install = true;
        if (a.sdkRemove) {
            a.uninstall = true;           // стоит только наша подмена — её снимает «Удалить установленное»
            a.uninstallSwapOnly = true;
        }
        if (s.othersInstalled) {
            a.uninstall = true;           // наше стоит в папке другой программы игры — снимает полное удаление
            a.uninstallSwapOnly = false;
        }
    } else {
        a.uninstall = true;
        if (s.receiptStale) a.reinstall = Reinstall::Stale;
        else if (s.zbicLeft) a.reinstall = Reinstall::Zbic;   // без снятия игра не запустится
        else if (s.partialInstall) a.reinstall = Reinstall::Partial;
        else if (s.debugChosen && !s.debugInstalled) a.reinstall = Reinstall::ToDebug;
        else if (!s.debugChosen && s.debugInstalled) a.reinstall = Reinstall::ToPlain;
        else if (s.modDiffers) a.reinstall = Reinstall::OtherMod;
        else if (s.sdkChosen && s.sdkDiffers && !foreignSwap) a.reinstall = Reinstall::OtherSdk;
    }
    a.installSwapOnly = a.install && !s.swapPresent && s.sdkDiffers && onlySwapToDo(s) && s.sdkGaps && !s.debugChosen;
    a.alsoSwaps = (a.install || a.reinstall != Reinstall::None) && s.sdkChosen && s.sdkDiffers && !foreignSwap &&
                  !a.sdkSwap && !a.installSwapOnly;
    a.diagReport = s.diagReport;
    a.collectLogs = s.diagReport || s.crashReport;
    return a;
}

}  // namespace mk::app
