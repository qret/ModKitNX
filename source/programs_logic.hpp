// SPDX-License-Identifier: GPL-3.0-or-later
// ModKitNX — игра из нескольких программ (The Long Dark: …C000 запускает …C002 через nn::oe::ExecuteProgram):
// решающие правила одной чистой функцией каждое (без borealis, платформы и ядра) — их проверяют хост-тесты
// (tests/host/game_actions_tests.cpp); модель (source/app_model.cpp) только собирает входы и исполняет ответ.
//
// Правила:
//   - цель подмены: индекс 0 — всегда; программа с индексом > 0 — если игра запускает свои программы ИЛИ в её папке
//     уже стоит наше (квитанция — значит, однажды решили ставить; показ и план не расходятся, даже если признак
//     «запускает» в этот раз не узнан); программа, которой больше нет в cnmt (индекс −1), — не цель установки;
//   - «установлено частично»: среди целей наше стоит не во всех, или в основной программе стоит модуль / наша
//     подмена sdk, а в какой-то цели — нет (подпрограмма без подменённой sdk грузит родную — то же зависание);
//   - на какие программы операция: однопрограммная игра — только она (как раньше); установка и подмена — цели;
//     снятие — сама игра и папки подпрограмм с нашей квитанцией; снятие подмены — те из них, где наша подмена;
//   - sdk для подпрограмм: выбранная на экране; не выбрана, а в основной программе стоит наша подмена — та же sdk
//     (найденный файл с тем же sha256, иначе сам файл exefs/sdk основной программы, если его sha256 совпал с
//     квитанцией); иначе — без подмены.
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace mk::app {

// Строка блока «Программы игры». Подмена ставится в atmosphere/contents/<program id> каждой нужной программы.
struct ProgramLine {
    uint64_t id = 0;
    std::string tid;             // 16 hex
    int index = 0;               // id_offset (0 — сама игра); -1 — записи Program больше нет (папка осталась)
    bool target = false;         // подмена нужна и этой программе (programIsTarget)
    bool installed = false;      // наша квитанция в её папке (game_tid = папка)
    bool module = false;         // в квитанции — модуль (слот)
    bool swap = false;           // в квитанции — наша подмена sdk
};

// launches: 1 — игра запускает свои программы, 0 — нет, -1 — не известно.
inline bool programIsTarget(int index, bool installed, int launches) {
    if (index == 0) return true;
    if (index < 0) return false;
    return launches == 1 || installed;
}

// Признак не известен (код игры не прочитан), а в папке хоть одной подпрограммы стоит наше — игра запускает свои
// программы: ставили мы их только при этом признаке. Иначе — как есть.
inline int effectiveLaunches(int launches, const std::vector<ProgramLine>& v) {
    if (launches >= 0) return launches;
    for (const auto& l : v)
        if (l.index > 0 && l.installed) return 1;
    return launches;
}

// Пересчитать цели строк под признак.
inline void retarget(std::vector<ProgramLine>& v, int launches) {
    for (auto& l : v) l.target = programIsTarget(l.index, l.installed, launches);
}

inline bool partialInstall(const std::vector<ProgramLine>& v) {
    const ProgramLine* main = nullptr;
    for (const auto& l : v)
        if (l.index == 0) main = &l;
    if (!main) return false;
    bool any = false, all = true, gap = false;
    for (const auto& l : v) {
        if (!l.target) continue;
        any |= l.installed;
        all &= l.installed;
        gap |= (main->module && !l.module) || (main->swap && !l.swap);
    }
    return any && (!all || gap);
}

// programs — строки страницы (пусто — однопрограммная игра); subs — папки подпрограмм с нашей квитанцией (живьём).
// needsCode — установка или подмена sdk; swapOnly — снятие подмены. Порядок: сама игра первой.
inline std::vector<uint64_t> programTargets(uint64_t appId, const std::vector<ProgramLine>& programs, bool needsCode,
                                            bool swapOnly, int launches, const std::vector<ProgramLine>& subs) {
    std::vector<uint64_t> v{appId};
    if (programs.empty() && subs.empty()) return v;
    auto add = [&v](uint64_t id) {
        for (uint64_t x : v)
            if (x == id) return;
        v.push_back(id);
    };
    if (needsCode) {
        for (const auto& l : programs)
            if (l.index > 0 && programIsTarget(l.index, l.installed, launches)) add(l.id);
    } else {
        for (const auto& s : subs)
            if (s.id != appId && (!swapOnly || s.swap)) add(s.id);
    }
    return v;
}

// found — найденные sdk {путь, sha256}; mainSwapPath/mainSwapSha — файл exefs/sdk основной программы и его sha256
// (пусто — нет или не читали).
inline std::string subprogramSdk(const std::string& chosen, const std::string& receiptSha,
                                 const std::vector<std::pair<std::string, std::string>>& found,
                                 const std::string& mainSwapPath, const std::string& mainSwapSha) {
    if (!chosen.empty()) return chosen;
    if (receiptSha.empty()) return "";
    for (const auto& [path, sha] : found)
        if (!sha.empty() && sha == receiptSha) return path;
    if (!mainSwapPath.empty() && mainSwapSha == receiptSha) return mainSwapPath;
    return "";
}

}  // namespace mk::app
