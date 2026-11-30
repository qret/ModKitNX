// SPDX-License-Identifier: GPL-3.0-or-later
// ModKitNX core — выбор программы игры. См. mk/program.hpp.
#include "mk/program.hpp"

#include <algorithm>
#include <cstdio>

namespace mk::program {

std::optional<uint8_t> id_offset_for(uint64_t program_id) {
    const uint64_t off = program_id - application_base(program_id);
    if (off > 0xFF) return std::nullopt;
    return static_cast<uint8_t>(off);
}

Lookup first_lookup(const std::optional<uint8_t>& id_offset, bool hos_5_or_newer) {
    return (id_offset && hos_5_or_newer) ? Lookup::ByIdOffset : Lookup::ByType;
}

bool header_check_needed(Lookup used) { return used == Lookup::ByType; }

Verdict verify(uint64_t expected_program_id, bool header_read, uint64_t header_program_id) {
    if (!header_read || header_program_id == 0) return Verdict::NotChecked;
    return header_program_id == expected_program_id ? Verdict::Match : Verdict::Mismatch;
}

Decision decide(uint64_t expected_program_id, Lookup used, bool header_read, uint64_t header_program_id,
                int program_count) {
    Decision d;
    d.take = true;
    d.program_id = expected_program_id;
    if (!header_check_needed(used)) {
        d.verdict = Verdict::Exact;
        return d;
    }
    d.verdict = verify(expected_program_id, header_read, header_program_id);
    if (d.verdict == Verdict::Mismatch) {
        d.mismatch = true;
        if (program_count > 1) {
            d.take = false;   // другая программа мультипрограммной игры
            return d;
        }
    }
    // Как до сверки: program id из заголовка, если он прочитан и не 0.
    if (header_read && header_program_id != 0) d.program_id = header_program_id;
    return d;
}

const char* lookup_name(Lookup l) { return l == Lookup::ByIdOffset ? "id-offset" : "by-type"; }

const char* verdict_name(Verdict v) {
    switch (v) {
        case Verdict::Exact: return "exact";
        case Verdict::Match: return "match";
        case Verdict::Mismatch: return "MISMATCH";
        default: return "not-checked";
    }
}

std::string note_text(const SelectNote& n) {
    char off[8] = "-";
    if (n.id_offset) std::snprintf(off, sizeof(off), "%u", static_cast<unsigned>(*n.id_offset));
    char hdr[24] = "-";
    if (n.header_read) std::snprintf(hdr, sizeof(hdr), "%016llX", static_cast<unsigned long long>(n.header_program_id));
    char buf[256];
    std::snprintf(buf, sizeof(buf), "select program=%016llX id_offset=%s via=%s%s %s v%u header_program=%s check=%s",
                  static_cast<unsigned long long>(n.expected), off, lookup_name(n.used), n.fell_back ? "(fallback)" : "",
                  n.patch ? "patch" : "base", n.version, hdr, verdict_name(n.decision.verdict));
    std::string s = buf;
    if (n.fell_back) {
        std::snprintf(buf, sizeof(buf), " id_offset_rc=0x%X", n.rc_id_offset);
        s += buf;
    }
    if (n.program_count >= 0) {
        std::snprintf(buf, sizeof(buf), " programs_in_cnmt=%d", n.program_count);
        s += buf;
    }
    if (n.decision.mismatch) {
        s += n.decision.take ? " — program id differs from the game id; single-program game: used as before"
                             : " — program NCA belongs to another program of a multi-program game; not used";
    }
    return s;
}

bool is_execute_program_symbol(const std::string& m) {
    // _ZN2nn2oe14ExecuteProgramE… и _ZN2nn6applet14ExecuteProgramE… — пространство имён и имя целиком, параметры любые.
    for (const char* p : {"_ZN2nn2oe14ExecuteProgramE", "_ZN2nn6applet14ExecuteProgramE"})
        if (m.rfind(p, 0) == 0) return true;
    return false;
}

bool imports_execute_program(const std::vector<std::string>& imports) {
    for (const auto& s : imports)
        if (is_execute_program_symbol(s)) return true;
    return false;
}

bool is_subprogram_of(uint64_t app_id, uint64_t program_id) {
    const uint64_t base = application_base(app_id);
    return program_id > base && program_id - base <= 0xFF;
}

std::vector<uint8_t> install_targets(const std::vector<uint8_t>& program_offsets, bool launches) {
    std::vector<uint8_t> v{0};
    if (launches)
        for (uint8_t o : program_offsets)
            if (o != 0) v.push_back(o);
    std::sort(v.begin() + 1, v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
    return v;
}

}  // namespace mk::program
