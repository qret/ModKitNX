// SPDX-License-Identifier: GPL-3.0-or-later
// ModKitNX — хост-тесты игр из нескольких программ (The Long Dark: …C000 запускает …C002 через
// nn::oe::ExecuteProgram) и «золотой план» однопрограммной игры: план установки, подмены sdk и снятия побайтно
// тот же, что до поддержки подпрограмм (отпечаток снят на коде до правки, 30.11.2026). Файлов игр здесь нет —
// синтетические NSO и main.npdm.
#include "host_fs.hpp"
#include "mk/cache.hpp"
#include "mk/install.hpp"
#include "mk/logs.hpp"
#include "mk/npdm.hpp"
#include "mk/program.hpp"
#include "mk/sdk.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

using namespace mk;

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, what)                                                                  \
    do {                                                                                   \
        if (cond) {                                                                        \
            ++g_pass;                                                                      \
        } else {                                                                           \
            ++g_fail;                                                                      \
            std::printf("  НЕТ %s (%s:%d)\n", what, __FILE__, __LINE__);                   \
        }                                                                                  \
    } while (0)

template <class F> static std::string error_code(F f) {
    try {
        f();
    } catch (const Error& e) {
        return e.code();
    } catch (...) {
        return "?";
    }
    return "";
}

// ------------------------------------------------------------ синтетика
// main.npdm: ACI0 и ACID с program id pid (как make_npdm в unit_tests.cpp).
static Bytes make_npdm(uint64_t pid) {
    const std::vector<uint32_t> kern = {0x00FFFFEF, (0u << 29) | (0xFFFFFFu << 5) | 0x0F, (1u << 29) | (0x3u << 5) | 0x0F};
    auto sec = [&](bool acid) {
        uint32_t hdr = acid ? 0x240 : 0x40, base = acid ? 0x220 : 0x20;
        Bytes s(hdr, 0);
        if (acid) std::memcpy(&s[0x200], "ACID", 4);
        else { std::memcpy(&s[0], "ACI0", 4); wr64(&s[0x10], pid); }
        if (acid) { wr64(&s[0x210], pid); wr64(&s[0x218], pid); }
        Bytes fs(acid ? 0x2C : 0x1C, 0);
        fs[0] = 1;
        wr64(&fs[4], 0x1);
        uint32_t fo = uint32_t(s.size());
        s.insert(s.end(), fs.begin(), fs.end());
        while (s.size() % 16) s.push_back(0);
        Bytes srv = {'f', 's', 'p', 0};
        uint32_t so = uint32_t(s.size());
        s.insert(s.end(), srv.begin(), srv.end());
        while (s.size() % 16) s.push_back(0);
        uint32_t ko = uint32_t(s.size());
        for (uint32_t v : kern) { s.resize(s.size() + 4); wr32(&s[s.size() - 4], v); }
        wr32(&s[base], fo); wr32(&s[base + 4], uint32_t(fs.size()));
        wr32(&s[base + 8], so); wr32(&s[base + 12], uint32_t(srv.size()));
        wr32(&s[base + 16], ko); wr32(&s[base + 20], uint32_t(kern.size() * 4));
        if (acid) wr32(&s[0x204], uint32_t(s.size() - 0x100));
        return s;
    };
    Bytes acid = sec(true), aci = sec(false);
    Bytes n(0x80, 0);
    std::memcpy(n.data(), "META", 4);
    n.insert(n.end(), aci.begin(), aci.end());
    while (n.size() % 16) n.push_back(0);
    uint32_t acid_off = uint32_t(n.size());
    n.insert(n.end(), acid.begin(), acid.end());
    wr32(&n[0x70], 0x80); wr32(&n[0x74], uint32_t(aci.size()));
    wr32(&n[0x78], acid_off); wr32(&n[0x7C], uint32_t(acid.size()));
    return n;
}

// NSO0 без сжатия: MOD0, .dynamic (STRTAB 0x200, STRSZ 0x100, SYMTAB 0x180), до 4 импортов (st_shndx = 0),
// rodata — имя модуля и строка extra. id — первый байт ModuleId.
static Bytes make_nso(const std::vector<std::string>& imports, const std::string& module, const std::string& extra,
                      uint8_t id) {
    Bytes text(0x400, 0), ro, data(0x10, 0);
    wr32(&text[4], 0x10);
    std::memcpy(&text[0x10], "MOD0", 4);
    wr32(&text[0x14], 0x30);   // .dynamic по 0x40
    const uint64_t tags[] = {5, 0x200, 10, 0x100, 6, 0x180, 11, 24, 0, 0};
    for (int i = 0; i < 10; i++) wr64(&text[0x40 + i * 8], tags[i]);
    uint32_t so = 1;
    for (size_t i = 0; i < imports.size() && i < 4; ++i) {
        const size_t e = 0x180 + (i + 1) * 24;
        wr32(&text[e], so);
        text[e + 4] = 0x12;   // GLOBAL FUNC, st_shndx = 0 — импорт
        std::memcpy(&text[0x200 + so], imports[i].data(), imports[i].size());
        so += uint32_t(imports[i].size()) + 1;
    }
    ro.resize(8, 0);
    wr32(&ro[4], uint32_t(module.size()));
    ro.insert(ro.end(), module.begin(), module.end());
    ro.resize(ro.size() + 8, 0);
    ro.insert(ro.end(), extra.begin(), extra.end());
    ro.resize((ro.size() + 0x10) & ~size_t(0xF), 0);
    Bytes n(0x100, 0);
    std::memcpy(n.data(), "NSO0", 4);
    uint32_t off = 0x100, mem = 0;
    Bytes* segs[3] = {&text, &ro, &data};
    for (int i = 0; i < 3; i++) {
        wr32(&n[0x10 + i * 0x10], off);
        wr32(&n[0x14 + i * 0x10], mem);
        wr32(&n[0x18 + i * 0x10], uint32_t(segs[i]->size()));
        wr32(&n[0x60 + i * 4], uint32_t(segs[i]->size()));
        off += uint32_t(segs[i]->size());
        mem += uint32_t((segs[i]->size() + 0xFFF) & ~size_t(0xFFF));
    }
    n[0x40] = id;
    for (Bytes* s : segs) n.insert(n.end(), s->begin(), s->end());
    return n;
}

static const char* kExec = "_ZN2nn2oe14ExecuteProgramEiPKvm";

struct Fixture {
    std::string root, dest, src;
    mkhost::StdFs fs;
    mkhost::Clock clk;
    Env env{fs, soft_hash(), clk};
    Fixture() {
        char tmpl[] = "/tmp/mk-multi-XXXXXX";
        root = mkdtemp(tmpl);   // временное — остаётся (ничего не удаляем)
        dest = root + "/sd";
        src = root + "/src";
        fs.make_dirs(dest);
        fs.make_dirs(src);
        clk.fixed_iso = "2026-11-30T12:00:00";
        clk.fixed_stamp = "20261130-120000";
        put(src + "/subsdk", make_nso({}, "nxredirect", "sd:/atmosphere/contents/%016lX/files/", 0x77));
        put(src + "/nnSdk19", make_nso({}, "nnSdk", "SDK MW+Nintendo+NintendoSdk_nnSdk-19_3_13-Release", 0x19));
    }
    void put(const std::string& p, const Bytes& b) {
        fs.make_dirs(path_parent(p));
        fs.write_file_replace(p, b.data(), b.size());
    }
    // exefs программы pid: main (с импортом ExecuteProgram или без), rtld, sdk, subsdk0, main.npdm (ACI0 = npdm_pid).
    std::string exefs(uint64_t pid, bool exec, uint64_t npdm_pid = 0) {
        const std::string d = src + "/exefs_" + tid_hex(pid);
        std::vector<std::string> imp = {"_ZN2nn2fs8MountRomEv"};
        if (exec) imp.push_back(kExec);
        put(d + "/main", make_nso(imp, "main", "", uint8_t(pid & 0xFF)));
        put(d + "/rtld", make_nso({}, "rtld", "", 0x01));
        put(d + "/sdk", make_nso({}, "nnSdk", "SDK MW+Nintendo+NintendoSdk_nnSdk-20_5_6-Release", 0x20));
        put(d + "/subsdk0", make_nso({"_ZN2nn2os9SleepThreadEl"}, "multimedia", "", 0x30));
        put(d + "/main.npdm", make_npdm(npdm_pid ? npdm_pid : pid));
        return d;
    }
    InstallOptions opts(const std::string& ex, uint64_t pid) {
        InstallOptions o;
        o.exefs = ex;
        o.dest = dest + "/";
        o.tid = tid_hex(pid);
        o.module.path = src + "/subsdk";
        o.module_early.path = src + "/subsdk";
        o.swapped_sdk = true;
        o.installed_by = "console";
        return o;
    }
    // Текст плана без случайной части (корень временной папки).
    std::string norm(std::string s) const {
        for (size_t p; (p = s.find(root)) != std::string::npos;) s.replace(p, root.size(), "<ROOT>");
        return s;
    }
};

static const char* kind_name(ActKind k) {
    switch (k) {
        case ActKind::MakeDir: return "MakeDir";
        case ActKind::PutFile: return "PutFile";
        case ActKind::PutBytes: return "PutBytes";
        case ActKind::SaveOrig: return "SaveOrig";
        case ActKind::PutReceipt: return "PutReceipt";
        case ActKind::Delete: return "Delete";
        case ActKind::Rename: return "Rename";
        default: return "RemoveEmptyDir";
    }
}

// Всё, что исполнитель берёт из плана, — строкой (для отпечатка «золотого плана»).
static std::string dump_plan(const Fixture& f, const Plan& p) {
    std::string s = "stamp=" + p.stamp + "\ndest=" + p.dest + "\nguard=" + p.guard_dir + "\n";
    for (const auto& [n, sha] : p.foreign_before) s += "foreign " + n + " " + sha + "\n";
    for (size_t i = 0; i < p.lines.size(); ++i) {
        const Msg m = p.lines.msg(i);
        s += "line " + p.lines[i] + " | " + m.key;
        for (const auto& a : m.args) s += " | " + a;
        s += "\n";
    }
    for (size_t i = 0; i < p.warnings.size(); ++i) s += "warn " + p.warnings[i] + " | " + p.warnings.msg(i).key + "\n";
    for (const auto& a : p.actions) {
        s += std::string("act ") + kind_name(a.kind) + " src=" + a.src + " dst=" + a.dst + " what=" + a.what +
             " rel=" + a.rel + " sha=" + a.expect_sha256 + " foreign=" + (a.replaces_foreign ? "1" : "0") +
             " assume=" + (a.assume_ours ? "1" : "0") + " oio=" + a.ours_if_owned + " swap=" + (a.sdk_swap ? "1" : "0") +
             " by=" + a.installed_by + " names=";
        for (const auto& n : a.ours_names) s += n + ",";
        if (a.data) s += " data=" + sha256_hex(soft_hash(), *a.data);
        if (!a.receipt.is_null()) s += "\nreceipt " + a.receipt.dump();
        if (!a.receipt_base.is_null()) s += "\nbase " + a.receipt_base.dump();
        s += "\n";
    }
    return f.norm(s);
}

// ------------------------------------------------------------ золотой план однопрограммной игры
// Отпечаток снят на коде ДО поддержки подпрограмм (30.11.2026): установка → подмена sdk → переустановка → снятие.
// Поменялся — поменялось поведение однопрограммной игры: смотреть /tmp/mk-golden-plan.txt (текст плана).
static const char* kGoldenSha = "f1536d96e34503a6655f98bdb6b085b7ea5641d9b51983e11fc93eba3fec492b";

static void test_golden_single() {
    Fixture f;
    const uint64_t T = 0x0100000000010000ULL;
    const std::string ex = f.exefs(T, false);
    std::string all;
    InstallOptions o = f.opts(ex, T);
    InstallPlan p1 = plan_install(f.env, o);
    all += "== install\n" + dump_plan(f, p1);
    apply_plan(f.env, p1);
    SdkFile sk;
    {
        auto id = identify_sdk(f.env, f.src + "/nnSdk19", "modkit");
        CHECK(id && id->nnsdk, "синтетическая sdk опознана как nnSdk");
        if (id) sk = *id;
    }
    Plan s1 = plan_swap_sdk(f.env, f.dest + "/", tid_hex(T), sk);
    all += "== swap\n" + dump_plan(f, s1);
    apply_plan(f.env, s1);
    f.clk.fixed_stamp = "20261130-120100";
    InstallPlan p2 = plan_install(f.env, o);
    all += "== reinstall\n" + dump_plan(f, p2);
    apply_plan(f.env, p2);
    Plan u = plan_uninstall(f.env, f.dest + "/", tid_hex(T));
    all += "== uninstall\n" + dump_plan(f, u);
    apply_plan(f.env, u);
    CHECK(!f.fs.exists(title_dir_of(f.dest + "/", tid_hex(T))), "золотой: после снятия папки игры нет");
    const Bytes b(all.begin(), all.end());
    const std::string sha = sha256_hex(soft_hash(), b);
    {
        FILE* fp = std::fopen("/tmp/mk-golden-plan.txt", "wb");
        if (fp) {
            std::fwrite(all.data(), 1, all.size(), fp);
            std::fclose(fp);
        }
    }
    std::printf("  золотой план: sha256 %s (%zu байт)\n", sha.c_str(), all.size());
    CHECK(sha == kGoldenSha, "золотой план однопрограммной игры побайтно прежний");
}

// ------------------------------------------------------------ правила mk::program
static void test_rules() {
    namespace P = mk::program;
    const uint64_t app = 0x01007A700A87C000ULL;
    CHECK(P::is_execute_program_symbol(kExec), "nn::oe::ExecuteProgram(int, const void*, ulong) — запуск своей программы");
    CHECK(P::is_execute_program_symbol("_ZN2nn2oe14ExecuteProgramEi"), "nn::oe::ExecuteProgram(int)");
    CHECK(P::is_execute_program_symbol("_ZN2nn6applet14ExecuteProgramEi"), "nn::applet::ExecuteProgram");
    CHECK(!P::is_execute_program_symbol("_ZN2nn2oe26GetPreviousProgramIndexEv"), "негатив: другой символ oe");
    CHECK(!P::is_execute_program_symbol("_ZN2nn2oe15ExecuteProgramXEi"), "негатив: похожее имя другой длины");
    CHECK(!P::is_execute_program_symbol("_ZN3foo2oe14ExecuteProgramEi"), "негатив: не пространство nn");
    CHECK(P::imports_execute_program({"a", kExec}) && !P::imports_execute_program({"a", "b"}), "поиск среди импортов");
    CHECK(P::is_subprogram_of(app, app + 2) && P::is_subprogram_of(app, app + 0xFF), "…C002 и …C0FF — подпрограммы");
    CHECK(!P::is_subprogram_of(app, app) && !P::is_subprogram_of(app, app + 0x100) && !P::is_subprogram_of(app, app | 0x800),
          "негатив: сама игра, +0x100 и патч — не подпрограммы");
    CHECK(P::install_targets({0, 1, 2}, true) == std::vector<uint8_t>({0, 1, 2}), "запускает — подмена на все программы");
    CHECK(P::install_targets({0, 1, 2}, false) == std::vector<uint8_t>({0}), "не запускает — только индекс 0 (как раньше)");
    CHECK(P::install_targets({0}, true) == std::vector<uint8_t>({0}), "одна программа — только она");
    CHECK(P::install_targets({2, 1}, true) == std::vector<uint8_t>({0, 1, 2}), "порядок: 0 первым, дальше по возрастанию");
}

// ------------------------------------------------------------ установка и снятие по программам
static void test_multi() {
    Fixture f;
    const uint64_t A = 0x01007A700A87C000ULL, A2 = A + 2;
    const std::string TA = tid_hex(A), TA2 = tid_hex(A2), D = f.dest + "/";
    const std::string ex0 = f.exefs(A, true), ex2 = f.exefs(A2, true);
    CHECK(exefs_launches_programs(f.env, ex0), "признак: импорт ExecuteProgram в main — игра запускает свои программы");
    const std::string ex1 = f.exefs(A + 1, false);
    CHECK(!exefs_launches_programs(f.env, ex1), "признак: без импорта — нет");
    f.put(ex1 + "/sdk", make_nso({kExec}, "nnSdk", "", 0x21));
    CHECK(!exefs_launches_programs(f.env, ex1), "признак: импорт только в sdk не считается");

    // Установка в саму игру и в программу index 2 — каждая в свою папку, со своим main.npdm и квитанцией.
    InstallOptions o0 = f.opts(ex0, A);
    InstallOptions o2 = f.opts(ex2, A2);
    o2.require_npdm_tid = true;
    apply_plan(f.env, plan_install(f.env, o0));
    InstallPlan p2 = plan_install(f.env, o2);
    apply_plan(f.env, p2);
    const std::string d0 = title_dir_of(D, TA), d2 = title_dir_of(D, TA2);
    const ReceiptRead r0 = read_receipt(f.env, d0), r2 = read_receipt(f.env, d2);
    CHECK(r0.sane() && r0.data["game_tid"] == TA && r2.sane() && r2.data["game_tid"] == TA2,
          "квитанция каждой программы: game_tid = её папка");
    CHECK(Npdm(f.fs.read_file(d2 + "/exefs/main.npdm")).program_id() == A2 &&
              Npdm(f.fs.read_file(d0 + "/exefs/main.npdm")).program_id() == A,
          "main.npdm в папке программы — её собственный (program id свой)");
    bool foreignInMain = false;
    for (const auto& a : p2.actions)
        if (!a.dst.empty() && a.dst.find("/" + TA + "/") != std::string::npos) foreignInMain = true;
    CHECK(!foreignInMain, "план подпрограммы не пишет в папку самой игры");

    // Несовпадение program id в ACI0 подпрограммы — FAIL (иначе файлы одной программы легли бы в папку другой).
    const std::string exBad = f.exefs(A + 3, true, A + 1);
    InstallOptions ob = f.opts(exBad, A + 3);
    ob.require_npdm_tid = true;
    CHECK(error_code([&] { plan_install(f.env, ob); }) == "FAIL_PROGRAM_ID_MISMATCH",
          "негатив: ACI0 подпрограммы не совпал с папкой — FAIL_PROGRAM_ID_MISMATCH");
    CHECK(!f.fs.exists(title_dir_of(D, tid_hex(A + 3))), "негатив: при отказе ничего не записано");
    ob.require_npdm_tid = false;
    InstallPlan pw = plan_install(f.env, ob);
    bool warned = false;
    for (size_t i = 0; i < pw.warnings.size(); ++i) warned |= pw.warnings.msg(i).key == "warn/tid_mismatch";
    CHECK(warned, "однопрограммная (без строгой сверки) — как раньше: только предупреждение warn/tid_mismatch");

    // Подмена в основной программе уже стоит (прежняя установка), sdk для подпрограммы не выбрана — источником
    // служит сам exefs/sdk основной программы (находка независимой проверки 30.11.2026): подпрограмма получает ту же
    // sdk байт в байт, иначе грузила бы родную.
    {
        auto sk = identify_sdk(f.env, f.src + "/nnSdk19", "modkit");
        apply_plan(f.env, plan_swap_sdk(f.env, D, TA, *sk));
        auto fromMain = identify_sdk(f.env, d0 + "/exefs/sdk", "modkit");
        CHECK(fromMain && fromMain->nnsdk && fromMain->sha256 == sk->sha256,
              "exefs/sdk основной программы опознаётся как та же nnSdk (sha256 как в квитанции)");
        if (fromMain) apply_plan(f.env, plan_swap_sdk(f.env, D, TA2, *fromMain));
        const ReceiptRead q = read_receipt(f.env, d2);
        CHECK(f.fs.is_file(d2 + "/exefs/sdk") && file_sha256(f.env, d2 + "/exefs/sdk") == sk->sha256 && q.sane() &&
                  q.data["sdk_swap"].is_object() && q.data["sdk_swap"]["sha256"] == sk->sha256,
              "подпрограмма получила ту же sdk; её квитанция называет подмену");
    }

    // Поиск папок подпрограмм для «Удалить»: только наша квитанция и game_tid = имя папки.
    f.put(title_dir_of(D, tid_hex(A + 1)) + "/exefs/subsdk9", Bytes{1, 2, 3});                // без квитанции
    f.put(title_dir_of(D, tid_hex(A + 4)) + "/nxredirect.json",
          Bytes{'{', '"', 'g', 'a', 'm', 'e', '_', 't', 'i', 'd', '"', ':', '"', '1', '"', '}'});   // чужой game_tid
    {
        const std::string t = tid_hex(A + 0x100);   // вне 1…0xFF
        const std::string j = "{\"game_tid\": \"" + t + "\"}";
        f.put(title_dir_of(D, t) + "/nxredirect.json", Bytes(j.begin(), j.end()));
    }
    const std::vector<std::string> subs = our_subprogram_tids(f.env, D, TA);
    CHECK(subs.size() == 1 && subs[0] == TA2, "папки подпрограмм: только …C002 (наша квитанция, game_tid = папка)");
    CHECK(our_subprogram_tids(f.env, D, "0100000000010000").empty(), "другая игра — пусто");

    // «Удалить»: сама игра и найденные папки подпрограмм; чужая папка …C001 цела.
    apply_plan(f.env, plan_uninstall(f.env, D, TA));
    for (const auto& t : subs) apply_plan(f.env, plan_uninstall(f.env, D, t));
    CHECK(!f.fs.exists(d0) && !f.fs.exists(d2), "снятие: папки игры и подпрограммы убраны");
    CHECK(f.fs.is_file(title_dir_of(D, tid_hex(A + 1)) + "/exefs/subsdk9"), "снятие: папка без нашей квитанции не тронута");
}

// ------------------------------------------------------------ кэш и логи по программам
static void test_cache_logs() {
    Fixture f;
    namespace C = mk::cache;
    const uint64_t A = 0x01007A700A87C000ULL;
    const std::string cd = f.root + "/cache";
    for (const std::string& t : {tid_hex(A), tid_hex(A + 2), tid_hex(A + 0x100), std::string("0100000000020000")})
        f.put(cd + "/game/" + t + ".json", Bytes{'{', '}'});
    const std::set<std::string> keep = {tid_hex(A)};
    const size_t n = C::remove_cache_files(f.env, cd, &keep, false);
    CHECK(n == 2 && f.fs.is_file(cd + "/game/" + tid_hex(A + 2) + ".json") && f.fs.is_file(cd + "/game/" + tid_hex(A) + ".json"),
          "чистка кэша: файл подпрограммы игры из списка остаётся, чужие (в т. ч. база+0x100) убраны");

    C::GameCheck g;
    g.key = "k";
    g.fw = "19.0.1";
    g.ams = "1.9.4";
    const Bytes plain = C::dump_game_check(g, "app");
    CHECK(std::string(plain.begin(), plain.end()).find("launches_programs") == std::string::npos,
          "кэш проверки игры: у однопрограммной поля нет (файл как раньше)");
    auto r1 = C::parse_game_check(plain, "app", "k", "19.0.1", "1.9.4");
    CHECK(r1 && !r1->launches_programs, "кэш без поля читается, признак не задан");
    g.launches_programs = true;
    auto r2 = C::parse_game_check(C::dump_game_check(g, "app"), "app", "k", "19.0.1", "1.9.4");
    CHECK(r2 && r2->launches_programs && *r2->launches_programs, "кэш с признаком — туда и обратно");

    // Логи: отчёты, падение, паспорт модуля и квитанция подпрограммы — в ту же сборку, имена с program id.
    const std::string logs = f.root + "/logs/", crash = f.root + "/crash/", contents = f.root + "/contents/";
    const std::string T = tid_hex(A), T2 = tid_hex(A + 2);
    auto txt = [](const std::string& s) { return Bytes(s.begin(), s.end()); };
    f.put(logs + T + "/diag-0001.txt", txt("TitleID=" + T + " BuildID=? report=diag-0001\n"));
    f.put(logs + T2 + "/diag-0001.txt", txt("TitleID=" + T2 + " BuildID=? report=diag-0001\n"));
    f.put(crash + "01700000000_" + T2 + ".log", txt("Program ID: " + T2 + "\n"));
    f.put(contents + T + "/nxredirect.json", txt("{}"));
    f.put(contents + T2 + "/nxredirect.json", txt("{}"));
    logs::BundleInput in;
    in.tid = T;
    in.game_name = "Game";
    in.game_version = "1.0";
    in.logs_root = logs;
    in.crash_dir = crash;
    in.contents_dir = contents;
    in.stamp = "20261130-120000";
    auto names = [&](const logs::Bundle& b) {
        std::vector<std::string> v;
        for (const auto& it : b.items) v.push_back(it.name);
        return v;
    };
    const logs::Bundle single = logs::plan_logs_bundle(f.env, in, nullptr);
    CHECK(names(single) == std::vector<std::string>({"diag-0001.txt", "nxredirect.json"}) && single.warnings.size() == 1,
          "логи без списка программ — как раньше (отчёт и квитанция игры, нет падения)");
    in.program_tids = {T2};
    const logs::Bundle multi = logs::plan_logs_bundle(f.env, in, nullptr);
    CHECK(names(multi) == std::vector<std::string>({"diag-0001.txt", T2 + "-diag-0001.txt", "crash-01700000000_" + T2 + ".log",
                                                    "nxredirect.json", "nxredirect-" + T2 + ".json"}) &&
              multi.warnings.empty(),
          "логи по программам: отчёт и падение подпрограммы, её квитанция — с program id в имени");
}

// ------------------------------------------------------------ прогноз по всем программам и games.json
static void test_forecast_merge() {
    Fixture f;
    const uint64_t A = 0x01007A700A87C000ULL;
    const std::string X = "_ZN2nn3ldn11SetProtocolENS0_8ProtocolE";   // символ каталога автоисправлений
    // Синтетика: индекс 0 импортирует ExecuteProgram, программа index 2 — ещё и X.
    const std::string ex0 = f.exefs(A, true), ex2 = f.exefs(A + 2, true);
    f.put(ex2 + "/main", make_nso({kExec, X}, "main", "", 0x42));
    ForecastGame g0 = forecast_game(f.env, ex0), g2 = forecast_game(f.env, ex2);
    CHECK(!g0.all_imports.count(X) && !g0.imports.count(X), "индекс 0 символ X не импортирует");
    ForecastGame m = g0;
    merge_forecast_game(m, g2, "C002");
    CHECK(m.all_imports.count(X) && m.all_imports.at(X).importers == std::vector<std::string>({"main@C002"}),
          "объединение: X из программы index 2, импортёр main@C002");
    CHECK(m.imports.count(X) && m.imports.at(X) == std::vector<std::string>({"main@C002"}),
          "объединение: X в символах каталога (то, что видит «Что исправит модуль»)");
    CHECK(m.all_imports.at(kExec).importers.size() == 2, "общий символ — импортёры обеих программ");
    CHECK(m.modules.size() == g0.modules.size() + g2.modules.size(), "модули обеих программ");
    // Экспорт модуля закрывает импорт только в своей программе.
    ForecastGame a, b;
    a.all_imports["s1"].importers = {"main"};
    a.all_imports["s2"].importers = {"main"};
    a.module_exports = {"s1", "s2"};
    b.all_imports["s1"].importers = {"main"};   // s1 импортирует и b, а её модули его не дают
    b.all_imports["s3"].importers = {"main"};
    b.module_exports = {"s3"};
    a.all_imports["s1"].weak = true;
    b.all_imports["s1"].weak = false;
    a.own_sdk_ok = true;
    b.own_sdk_ok = false;
    b.own_sdk_error = "SDK_UNREADABLE";
    merge_forecast_game(a, b, "C001");
    CHECK(!a.module_exports.count("s1") && a.module_exports.count("s2") && a.module_exports.count("s3"),
          "экспорт закрывает импорт только своей программы (s1 у второй не закрыт)");
    CHECK(!a.all_imports.at("s1").weak, "сильный хоть у одной программы — сильный");
    CHECK(!a.own_sdk_ok && a.own_sdk_error == "SDK_UNREADABLE", "своя sdk не прочитана у программы — пробелы не считаются");
    {
        ForecastGame m0, m1;
        m0.own_sdk_ok = true;
        m1.own_sdk_ok = false;
        m1.own_sdk_error = "SDK_ABSENT";
        merge_forecast_game(m0, m1, "C001");
        CHECK(m0.own_sdk_ok && m0.own_sdk_error.empty(),
              "у программы своей sdk нет (SDK_ABSENT) — своя sdk основной остаётся прочитанной");
    }

    // Кэш проверки игры: сведения о программах — туда и обратно; у однопрограммной поля нет.
    namespace C = mk::cache;
    C::GameCheck c;
    c.key = "k";
    c.fw = "19.0.1";
    c.ams = "1.9.4";
    const Bytes plain = C::dump_game_check(c, "app");
    CHECK(std::string(plain.begin(), plain.end()).find("\"programs\"") == std::string::npos, "кэш однопрограммной — без programs");
    C::ProgramCheck pc;
    pc.tid = tid_hex(A + 2);
    pc.index = 2;
    pc.opened = true;
    pc.zbic_files = {"main"};
    c.launches_programs = true;
    c.programs = std::vector<C::ProgramCheck>{pc};
    auto back = C::parse_game_check(C::dump_game_check(c, "app"), "app", "k", "19.0.1", "1.9.4");
    CHECK(back && back->programs && back->programs->size() == 1 && (*back->programs)[0].tid == pc.tid &&
              (*back->programs)[0].opened && (*back->programs)[0].zbic_files == std::vector<std::string>({"main"}),
          "кэш: сведения о программах — туда и обратно");

    // games.json: программы и признак — только при программах больше одной; новый ключ содержимого — сброс.
    C::GamesCache gc;
    C::GameEntry one;
    one.key = "k1";
    one.program_offsets = {0};
    gc.games[tid_hex(0x0100000000010000ULL)] = one;
    C::GameEntry many;
    many.key = "k2";
    many.program_offsets = {0, 1, 2};
    many.launches_programs = true;
    gc.games[tid_hex(A)] = many;
    const Bytes gj = C::dump_games(gc, "app");
    const std::string gs(gj.begin(), gj.end());
    const C::GamesCache gb = C::parse_games(gj, "app");
    CHECK(gb.games.at(tid_hex(A)).program_offsets == std::vector<uint8_t>({0, 1, 2}) &&
              gb.games.at(tid_hex(A)).launches_programs && *gb.games.at(tid_hex(A)).launches_programs,
          "games.json: программы и признак — туда и обратно");
    CHECK(gb.games.at(tid_hex(0x0100000000010000ULL)).program_offsets.empty() &&
              !gb.games.at(tid_hex(0x0100000000010000ULL)).launches_programs,
          "games.json: одна программа — полей нет");
    size_t cnt = 0;
    for (size_t p = 0; (p = gs.find("program_offsets", p)) != std::string::npos; ++p) ++cnt;
    CHECK(cnt == 1, "games.json: поле пишется только у игры с программами больше одной");
    C::GameEntry e = many;
    C::set_entry_key(e, "k2");
    CHECK(e.program_offsets.size() == 3 && e.launches_programs, "тот же ключ содержимого — поля целы");
    C::set_entry_key(e, "k3");
    CHECK(e.key == "k3" && e.program_offsets.empty() && !e.launches_programs, "новый ключ (обновление игры) — поля сброшены");
}

int main() {
    test_rules();
    test_forecast_merge();
    test_multi();
    test_cache_logs();
    test_golden_single();
    std::printf("multiprogram: прошло %d, провалено %d\n", g_pass, g_fail);
    if (g_pass + g_fail < 30) return 2;
    return g_fail ? 1 : 0;
}
