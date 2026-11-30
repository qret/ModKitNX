// SPDX-License-Identifier: GPL-3.0-or-later
// ModKitNX — хост-тесты выбора программы игры (mk/program.hpp): id_offset, вызов ncm, сверка program id, итог.
// Числа — как у The Long Dark (патч: Program с id_offset 0, 1, 2 → …C000, …C001, …C002); файлов игр здесь нет.
#include <cstdio>
#include <string>

#include "mk/program.hpp"

namespace P = mk::program;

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

static bool has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

int main() {
    const uint64_t app = 0x01007A700A87C000ULL;   // мультипрограммная (TLD)
    const uint64_t one = 0x0100000000010000ULL;   // однопрограммная

    {   // База приложения и патч — как прежде в findProgramNca (& ~0x1FFF, | 0x800).
        CHECK(P::application_base(app) == app, "база приложения = id игры");
        CHECK(P::patch_id(app) == 0x01007A700A87C800ULL, "id патча = база | 0x800");
        CHECK(P::application_base(app + 2) == app, "база программы index 2 = id игры");
        CHECK(P::application_base(one) == one && P::patch_id(one) == (one | 0x800), "обычная игра — база и патч прежние");
    }
    {   // id_offset = program id − база (libnx appletExecuteProgram: ApplicationId + programIndex, 0..0xFF).
        CHECK(P::id_offset_for(app) && *P::id_offset_for(app) == 0, "index 0 → id_offset 0");
        CHECK(P::id_offset_for(app + 1) && *P::id_offset_for(app + 1) == 1, "…C001 → id_offset 1");
        CHECK(P::id_offset_for(app + 2) && *P::id_offset_for(app + 2) == 2, "…C002 → id_offset 2");
        CHECK(P::id_offset_for(app + 0xFF) && *P::id_offset_for(app + 0xFF) == 0xFF, "0xFF — последний индекс");
        CHECK(!P::id_offset_for(app + 0x100), "вне 0..0xFF — id_offset не вычислен");
        CHECK(!P::id_offset_for(P::patch_id(app)), "id патча — не программа");
    }
    {   // Первый вызов ncm и нужна ли сверка заголовка.
        CHECK(P::first_lookup(P::id_offset_for(app), true) == P::Lookup::ByIdOffset, "5.0.0+ — по id_offset");
        CHECK(P::first_lookup(P::id_offset_for(app), false) == P::Lookup::ByType, "до 5.0.0 — по типу");
        CHECK(P::first_lookup(std::nullopt, true) == P::Lookup::ByType, "id_offset не вычислен — по типу");
        CHECK(!P::header_check_needed(P::Lookup::ByIdOffset), "по id_offset — заголовок не читаем");
        CHECK(P::header_check_needed(P::Lookup::ByType), "по типу — сверяем заголовок");
    }
    {   // Сверка program id из заголовка.
        CHECK(P::verify(app, true, app) == P::Verdict::Match, "совпал");
        CHECK(P::verify(app, true, app + 1) == P::Verdict::Mismatch, "…C001 вместо …C000");
        CHECK(P::verify(app, false, 0) == P::Verdict::NotChecked, "заголовок не прочитан");
        CHECK(P::verify(app, true, 0) == P::Verdict::NotChecked, "program id 0 — не проверен");
    }
    {   // Золотой путь: однопрограммная игра — выбор и результат как до правки.
        // До правки: запись Program — по типу (= наименьший id_offset = 0 = id_offset_for(one)); exefs открывалась
        // с program id из заголовка (если прочитан и не 0), иначе с id игры; несовпадение — только флаг.
        const auto off = P::id_offset_for(one);
        CHECK(off && *off == 0, "золотой: id_offset 0 — та же запись, что по типу (наименьший id_offset)");
        auto d = P::decide(one, P::first_lookup(off, true), false, 0, -1);
        CHECK(d.take && !d.mismatch && d.program_id == one && d.verdict == P::Verdict::Exact,
              "золотой 5.0.0+: берём, program id = id игры, заголовок не читали");
        d = P::decide(one, P::first_lookup(off, false), true, one, -1);
        CHECK(d.take && !d.mismatch && d.program_id == one && d.verdict == P::Verdict::Match,
              "золотой до 5.0.0: по типу, совпал — берём");
        d = P::decide(one, P::Lookup::ByType, false, 0, -1);
        CHECK(d.take && !d.mismatch && d.program_id == one, "золотой: заголовок не прочитан — берём с id игры");
        d = P::decide(one, P::Lookup::ByType, true, one + 5, 1);
        CHECK(d.take && d.mismatch && d.program_id == one + 5,
              "золотой: одна Program, program id другой — берём, как раньше (id из заголовка + флаг)");
        d = P::decide(one, P::Lookup::ByType, true, one + 5, -1);
        CHECK(d.take && d.mismatch, "число программ не узнали — как раньше, берём");
    }
    {   // Мультипрограммная игра.
        auto d = P::decide(app, P::Lookup::ByIdOffset, false, 0, -1);
        CHECK(d.take && d.program_id == app && d.verdict == P::Verdict::Exact, "TLD 5.0.0+: index 0 по id_offset");
        d = P::decide(app, P::Lookup::ByType, true, app, 3);
        CHECK(d.take && !d.mismatch && d.program_id == app, "TLD по типу: index 0 — берём");
        d = P::decide(app, P::Lookup::ByType, true, app + 1, 3);
        CHECK(!d.take && d.mismatch, "TLD по типу: NCA …C001 — не брать");
    }
    {   // Строки журнала.
        P::SelectNote n;
        n.expected = app;
        n.id_offset = 0;
        n.used = P::Lookup::ByIdOffset;
        n.patch = true;
        n.version = 917504;
        n.decision = P::decide(app, n.used, false, 0, -1);
        std::string s = P::note_text(n);
        CHECK(has(s, "program=01007A700A87C000 id_offset=0 via=id-offset patch v917504 header_program=- check=exact"),
              "журнал: точный выбор по id_offset");
        CHECK(!has(s, "not used") && !has(s, "programs_in_cnmt"), "журнал: без отказа и без подсчёта");

        n.used = P::Lookup::ByType;
        n.fell_back = true;
        n.rc_id_offset = 0x1805;
        n.header_read = true;
        n.header_program_id = app + 1;
        n.program_count = 3;
        n.decision = P::decide(app, n.used, true, app + 1, 3);
        s = P::note_text(n);
        CHECK(has(s, "via=by-type(fallback)") && has(s, "id_offset_rc=0x1805"), "журнал: запасной путь и код");
        CHECK(has(s, "header_program=01007A700A87C001 check=MISMATCH") && has(s, "programs_in_cnmt=3"),
              "журнал: чужой program id, число программ");
        CHECK(has(s, "not used"), "журнал: причина отказа");

        n.expected = one;
        n.header_program_id = one + 5;
        n.program_count = 1;
        n.decision = P::decide(one, n.used, true, one + 5, 1);
        s = P::note_text(n);
        CHECK(has(s, "single-program game: used as before") && !has(s, "not used"), "журнал: однопрограммная — взята");
    }

    std::printf("program_tests: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0 && g_pass > 0) ? 0 : 1;
}
