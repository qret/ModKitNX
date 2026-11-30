// ModKitNX core — какую программу игры брать: id_offset записи Program в cnmt и сверка program id из заголовка NCA.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// У большинства игр в записи приложения (и патча) одна программа. У мультипрограммных — несколько записей Program
// с разными id_offset (The Long Dark, патч v917504: id_offset 0, 1, 2 → program id …C000, …C001, …C002; у каждой
// своя main и main.npdm). Связь program id с приложением — libnx appletExecuteProgram: «Launches Application
// {current_ApplicationId}+programIndex», индекс 0x0–0xFF, «0 is the same as the current application». С домашнего
// экрана запускается индекс 0 — program id = id приложения из ns.
//
// ncm без id_offset (GetContentIdByType) отдаёт запись с наименьшим id_offset (Atmosphère ncm_content_meta.hpp,
// GetWritableContentInfo(type)); с id_offset (GetContentIdByTypeAndIdOffset, [5.0.0+]) — ровно эту запись, поэтому
// после него заголовок не сверяется (лишнего чтения NCA на каждую игру в списке нет).
// Здесь только правило; вызовы ncm и чтение заголовка — platform/content.cpp (findProgramNca).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace mk::program {

// База приложения: как в platform findProgramNca (id патча = база | 0x800).
inline uint64_t application_base(uint64_t id) { return id & ~0x1FFFULL; }
inline uint64_t patch_id(uint64_t id) { return application_base(id) | 0x800ULL; }

// id_offset записи Program для программы program_id: program_id − база приложения; вне 0x0–0xFF — нет.
std::optional<uint8_t> id_offset_for(uint64_t program_id);

// Каким вызовом ncm искать program NCA.
enum class Lookup {
    ByIdOffset,   // GetContentIdByTypeAndIdOffset(Program, id_offset) — явный выбор
    ByType,       // GetContentIdByType(Program) — запасной: прошивка до 5.0.0, id_offset не вычислен или вызов отказал
};
// Первый вызов: по id_offset, если он вычислен и прошивка 5.0.0+; иначе по типу.
Lookup first_lookup(const std::optional<uint8_t>& id_offset, bool hos_5_or_newer);

// Читать ли заголовок NCA для сверки: только на запасном пути (по типу). По id_offset ncm отдал ровно ту запись.
bool header_check_needed(Lookup used);

// Сверка program id из заголовка найденной NCA с ожидаемым (TID запускаемой программы).
enum class Verdict {
    Exact,        // найдено по id_offset — заголовок не сверялся
    Match,        // по типу, program id совпал
    NotChecked,   // по типу, заголовок не прочитан (spl/ncm отказали) или program id в нём 0
    Mismatch,     // по типу, program id другой
};
Verdict verify(uint64_t expected_program_id, bool header_read, uint64_t header_program_id);

// Итог выбора. program_count — записей Program в cnmt (-1 — не узнали; узнаётся только при Mismatch).
// Mismatch у мультипрограммной игры (program_count > 1) — не брать: это другая программа. У однопрограммной (или
// число не узнали) — как до сверки: брать, program id — из заголовка, флаг mismatch (страница игры и журнал).
struct Decision {
    Verdict verdict = Verdict::NotChecked;
    bool take = false;
    bool mismatch = false;        // program id из заголовка ≠ ожидаемому
    uint64_t program_id = 0;      // с каким program id открывать exefs
};
Decision decide(uint64_t expected_program_id, Lookup used, bool header_read, uint64_t header_program_id,
                int program_count);

const char* lookup_name(Lookup l);    // "id-offset" | "by-type"
const char* verdict_name(Verdict v);  // "exact" | "match" | "not-checked" | "MISMATCH"

// Строка журнала выбора (exefs-read.txt): что искали, каким вызовом, что вышло. Ключей в ней нет.
struct SelectNote {
    uint64_t expected = 0;                 // ожидаемый program id
    std::optional<uint8_t> id_offset;      // вычисленный id_offset
    Lookup used = Lookup::ByType;          // каким вызовом найден program NCA
    uint32_t rc_id_offset = 0;             // код отказа вызова с id_offset (если был отказ)
    bool fell_back = false;                // вызов с id_offset отказал — взят запасной по типу
    bool patch = false;                    // запись патча (иначе базы)
    uint32_t version = 0;                  // версия записи ncm
    bool header_read = false;
    uint64_t header_program_id = 0;
    int program_count = -1;                // записей Program в cnmt (-1 — не узнавали)
    Decision decision;
};
std::string note_text(const SelectNote& n);

// ---------------- игры, которые сами запускают свои программы (30.11.2026)
// The Long Dark: при выборе сюжета …C000 зовёт nn::oe::ExecuteProgram(2) — запускается …C002. Atmosphère кладёт
// exefs из atmosphere/contents/<program id процесса>/exefs (fs_code.cpp), поэтому подмена в папке …C000 до …C002 не
// доходит — нужна своя папка на каждую запускаемую программу (со своим main.npdm и квитанцией).

// Символ импорта — запуск своей программы: nn::oe::ExecuteProgram или nn::applet::ExecuteProgram (любая перегрузка).
bool is_execute_program_symbol(const std::string& mangled);
// Среди импортов есть такой символ.
bool imports_execute_program(const std::vector<std::string>& imports);

// program_id — подпрограмма приложения app_id: та же база, id_offset 1…0xFF (индекс 0 — само приложение).
bool is_subprogram_of(uint64_t app_id, uint64_t program_id);

// На какие программы (id_offset) ставится подмена: индекс 0 — всегда; остальные записи Program — только если игра
// запускает свои программы (launches). Порядок — по возрастанию, без повторов; 0 первым, даже если его нет в списке.
std::vector<uint8_t> install_targets(const std::vector<uint8_t>& program_offsets, bool launches);

}  // namespace mk::program
