// SPDX-License-Identifier: GPL-3.0-or-later
// ModKitNX — хост-тест моста source/core_bridge.cpp: кэш проверки игры переживает операцию (29.11.2026).
// Настоящие мост и ядро; платформа — подставная (tests/host/bridge_shim: тома sdmc:/, mkexefs:/, romfs:/ — папки во
// временном каталоге, счётчик чтений). Сценарий: страница игры (промах — exefs читается) → подмена sdk (план и
// запись ядра) → страница снова: из кэша, exefs не открывается и не читается, квитанция и подмена видны живьём →
// снятие подмены → страница снова из кэша.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

#include <nlohmann/json.hpp>

#include "core_bridge.hpp"
#include "host_fs.hpp"
#include "mk/core.hpp"
#include "platform/core_fs.hpp"
#include "platform/paths.hpp"

namespace shim {
extern std::string g_root;
extern std::map<std::string, int> g_reads;   // том ("mkexefs", "sdk") -> число чтений (read_file/read_range)
}

using namespace mk;

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, what)                                                                 \
    do {                                                                                  \
        if (cond) { g_pass++; }                                                           \
        else { g_fail++; std::printf("  НЕТ %s (%s:%d)\n", what, __FILE__, __LINE__); } \
    } while (0)

// Синтетический NSO0 без сжатия: MOD0 + .dynamic, имя модуля и строка SDK MW (как make_sdk_nso в unit_tests.cpp).
// NSO0 с импортами (st_shndx = 0): MOD0, .dynamic (STRTAB 0x200, STRSZ 0x100, SYMTAB 0x180), до 4 символов.
static Bytes make_import_nso(const std::vector<std::string>& imports, uint8_t id) {
    Bytes text(0x400, 0), ro(0x20, 0), data(0x10, 0);
    wr32(&text[4], 0x10);
    std::memcpy(&text[0x10], "MOD0", 4);
    wr32(&text[0x14], 0x30);
    const uint64_t tags[] = {5, 0x200, 10, 0x100, 6, 0x180, 11, 24, 0, 0};
    for (int i = 0; i < 10; i++) wr64(&text[0x40 + i * 8], tags[i]);
    uint32_t so = 1;
    for (size_t i = 0; i < imports.size() && i < 4; ++i) {
        const size_t e = 0x180 + (i + 1) * 24;
        wr32(&text[e], so);
        text[e + 4] = 0x12;
        std::memcpy(&text[0x200 + so], imports[i].data(), imports[i].size());
        so += uint32_t(imports[i].size()) + 1;
    }
    wr32(&ro[4], 4);
    std::memcpy(&ro[8], "main", 4);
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

static Bytes make_sdk_nso(const std::string& module, const std::string& ver_us, uint8_t id) {
    Bytes text(0x100, 0), ro, data(0x10, 0);
    wr32(&text[4], 0x10);
    std::memcpy(&text[0x10], "MOD0", 4);
    wr32(&text[0x14], 0x30);
    const uint64_t tags[] = {5, 0, 10, 0, 6, 0, 11, 24, 0, 0};
    for (int i = 0; i < 10; i++) wr64(&text[0x40 + i * 8], tags[i]);
    ro.resize(8, 0);
    wr32(&ro[4], uint32_t(module.size()));
    ro.insert(ro.end(), module.begin(), module.end());
    ro.resize(ro.size() + 8, 0);
    std::string mw = "SDK MW+Nintendo+NintendoSdk_" + module + "-" + ver_us + "-Release";
    ro.insert(ro.end(), mw.begin(), mw.end());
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

int main() {
    char tmpl[] = "/tmp/mk-bridge-XXXXXX";
    shim::g_root = mkdtemp(tmpl);   // временное — остаётся (ничего не удаляем)
    mkhost::StdFs sfs;
    auto put = [&](const std::string& p, const Bytes& b) {
        sfs.make_dirs(path_parent(p));
        sfs.write_file_replace(p, b.data(), b.size());
    };
    // Код игры (exefs по пути program NCA) и найденная sdk 19.3.13 в своей папке приложения.
    put(shim::g_root + "/ex/main", make_sdk_nso("main", "22_5_0", 4));
    put(shim::g_root + "/ex/sdk", make_sdk_nso("nnSdk", "22_5_0", 7));
    const std::string sdkName = "nnSdk-19.3.13.nso";
    put(shim::g_root + "/sd/switch/" + std::string(MK_APP_NAME) + "/sdk/" + sdkName, make_sdk_nso("nnSdk", "19_3_13", 9));
    const std::string sdkPath = plat::paths::kSdkDirOwn + sdkName;
    bridge::SdkProbe probe;
    CHECK(bridge::identifySdk(sdkPath, probe) && probe.isNnSdk && probe.mwVersion == "19.3.13",
          "подставная sdk опознана как nnSdk 19.3.13");
    const std::vector<std::pair<std::string, std::string>> cand = {{sdkPath, probe.sha256}};

    bridge::GameCtx g;
    g.titleId = 0x0100A6B01F2D4000ull;
    g.tid = "0100A6B01F2D4000";
    g.displayVersion = "1.0.3";
    bridge::CheckKeys keys;
    keys.key = "content-id:patch:196608";
    keys.fw = "19.0.1";
    keys.ams = "1.9.4";
    int opens = 0;
    auto opener = [&opens](plat::ExefsReport& rep) {
        ++opens;
        rep.via = plat::ExefsVia::CodeWithId;
        return true;
    };
    const std::string swapPath = std::string("sdmc:/atmosphere/contents/") + g.tid + "/exefs/sdk";

    // 1. Первый вход: промах — exefs открывается и читается, кэш записан.
    app::GameDetails d1;
    bridge::checkGame(g, keys, opener, "", "", cand, d1);
    const int exefsReads1 = shim::g_reads["mkexefs"];
    CHECK(!d1.checkFromCache && opens == 1 && exefsReads1 > 0 && d1.coreOk && d1.fixes.gameOk && !d1.ourInstalled,
          "первый вход: промах, exefs открыта и прочитана");
    CHECK(d1.fixes.bySdk.size() == 1 && d1.fixes.bySdk[0].ok && d1.fixes.bySdk[0].sdkVersion == "19.3.13",
          "первый вход: сторона найденной sdk посчитана");
    CHECK(sfs.is_file(shim::g_root + "/sd/switch/" + std::string(MK_APP_NAME) + "/cache/game/" + g.tid + ".json"),
          "первый вход: game/<TID>.json записан");
    {
        // «Золотой кэш» однопрограммной игры: файл проверки игры побайтно тот же, что до прогноза по всем программам
        // (отпечаток снят на коде 18ad27b; меняется вместе с APP_VERSION и каталогом автоисправлений — тогда снять заново;
        // 06.12.2026 снят заново для 1.1.6: от прежнего отличается только поле app, «1.1.5/f588d98e2c10efc8» -> «1.1.6/782d6c5dbd64f299»).
        const Bytes cb = sfs.read_file(shim::g_root + "/sd/switch/" + std::string(MK_APP_NAME) + "/cache/game/" + g.tid + ".json");
        const std::string csha = sha256_hex(soft_hash(), cb);
        std::printf("  кэш однопрограммной игры: sha256 %s (%zu байт)\n", csha.c_str(), cb.size());
        CHECK(csha == "9429ef41218369b6e92f22163fbecc8f1f9b2a0a8a416b45d5aa2777838dc588", "золотой кэш: game/<TID>.json однопрограммной игры побайтно прежний");
    }

    // 2. Второй вход без операции: из кэша.
    app::GameDetails d2;
    bridge::checkGame(g, keys, opener, "", "", cand, d2);
    CHECK(d2.checkFromCache && opens == 1 && shim::g_reads["mkexefs"] == exefsReads1, "второй вход: из кэша, exefs не читается");

    // 3. Операция: подмена sdk (план и запись ядра, как Model::plan + Model::apply).
    const app::PlanView pv = bridge::makePlan(app::OpKind::SdkSwap, g, "", sdkPath, false, false);
    bridge::SdkProbe swapped;
    const app::ApplyView av = pv.ok ? bridge::applyPending(g, nullptr, &swapped) : app::ApplyView{};
    CHECK(pv.ok && av.ok && av.problems.empty() && sfs.is_file(shim::g_root + "/sd/atmosphere/contents/" + g.tid + "/exefs/sdk"),
          "подмена sdk: план и запись прошли, exefs/sdk лёг");
    CHECK(swapped.isNso && swapped.isNnSdk && swapped.sha256 == probe.sha256 && swapped.mwVersion == "19.3.13",
          "подмена sdk: applyPending назвал положенный файл (sha256 и версия — как у источника)");

    // 4. Вход после операции: сторона игры — из кэша (exefs не открывается и не читается), сторона подмены — из кэша
    //    по sha256 (файл sdk не читается), квитанция — живьём.
    const int sdkReads = shim::g_reads["sdk"];
    app::GameDetails d3;
    bridge::checkGame(g, keys, opener, swapPath, swapped.sha256, cand, d3);
    CHECK(d3.checkFromCache && opens == 1 && shim::g_reads["mkexefs"] == exefsReads1,
          "после подмены: проверка игры из кэша — exefs не открывается и не читается");
    CHECK(shim::g_reads["sdk"] == sdkReads, "после подмены: стороны sdk — из кэша по sha256, файлы sdk не читаются");
    CHECK(d3.ourInstalled && d3.sdk.swapOurs && d3.fixes.currentIsSwap && d3.fixes.current.ok &&
              d3.fixes.current.sdkVersion == "19.3.13",
          "после подмены: квитанция и подмена видны живьём, «Что исправит модуль» — для подменённой 19.3.13");
    CHECK(d3.zbic == d1.zbic && d3.sdk.exefsSdk == d1.sdk.exefsSdk && d3.fixes.gameVersion == d1.fixes.gameVersion,
          "после подмены: сторона игры та же, что живьём");

    // 5. Снятие подмены — и снова из кэша, квитанции больше нет.
    const app::PlanView pu = bridge::makePlan(app::OpKind::SdkUnswap, g, "", "", false, false);
    bridge::SdkProbe none;
    const app::ApplyView au = pu.ok ? bridge::applyPending(g, nullptr, &none) : app::ApplyView{};
    app::GameDetails d4;
    bridge::checkGame(g, keys, opener, "", "", cand, d4);
    CHECK(pu.ok && au.ok && !none.isNso && !sfs.is_file(shim::g_root + "/sd/atmosphere/contents/" + g.tid + "/exefs/sdk"),
          "снятие подмены: прошло, applyPending подмену не называет");
    CHECK(d4.checkFromCache && opens == 1 && shim::g_reads["mkexefs"] == exefsReads1 && !d4.ourInstalled &&
              !d4.sdk.swapOurs && !d4.fixes.currentIsSwap,
          "после снятия: из кэша, exefs не читается, квитанции и подмены нет");

    // 6. Негатив: мимо кэша (Y «Обновить») — exefs читается снова.
    keys.useCache = false;
    app::GameDetails d5;
    bridge::checkGame(g, keys, opener, "", "", cand, d5);
    CHECK(!d5.checkFromCache && opens == 2 && shim::g_reads["mkexefs"] > exefsReads1, "мимо кэша: exefs открыта и прочитана заново");

    // 7. Игра из нескольких программ (30.11.2026). Кэш: запись без признака «запускает свои программы» — промах,
    //    живьём признак узнан и записан; следующий вход — из кэша с признаком.
    keys.useCache = true;
    keys.programCount = 3;
    app::GameDetails m1;
    bridge::checkGame(g, keys, opener, "", "", cand, m1);
    CHECK(!m1.checkFromCache && opens == 3 && m1.launchesPrograms == 0,
          "мультипрограммная: кэш без признака — промах, признак узнан живьём (импорта ExecuteProgram нет)");
    app::GameDetails m2;
    bridge::checkGame(g, keys, opener, "", "", cand, m2);
    CHECK(m2.checkFromCache && opens == 3 && m2.launchesPrograms == 0, "мультипрограммная: второй вход — из кэша с признаком");
    keys.programCount = 1;
    app::GameDetails m3;
    bridge::checkGame(g, keys, opener, "", "", cand, m3);
    CHECK(m3.checkFromCache && m3.launchesPrograms == 0, "однопрограммная: тот же кэш читается как раньше");

    //    Набор планов: подмена sdk в саму игру и в её программу index 2 — по папке на программу; план подпрограммы не
    //    держится в памяти (строится заново при записи и сверяется).
    bridge::GameCtx g2 = g;
    g2.titleId = g.titleId + 2;
    g2.tid = "0100A6B01F2D4002";
    bridge::PlanOpts sub;
    sub.append = true;
    sub.keepPlan = false;
    sub.subprogram = true;
    const app::PlanView q0 = bridge::makePlan(app::OpKind::SdkSwap, g, "", sdkPath, false, false);
    const app::PlanView q2 = bridge::makePlan(app::OpKind::SdkSwap, g2, "", sdkPath, false, false, sub);
    const std::vector<uint64_t> order = bridge::pendingPrograms();
    CHECK(q0.ok && q2.ok && order.size() == 2 && order[0] == g.titleId && order[1] == g2.titleId,
          "набор планов: две программы по порядку");
    const app::ApplyView a0 = bridge::applyPending(g, nullptr);
    const app::ApplyView a2 = bridge::applyPending(g2, nullptr);
    const std::string c0 = shim::g_root + "/sd/atmosphere/contents/" + g.tid, c2 = shim::g_root + "/sd/atmosphere/contents/" + g2.tid;
    CHECK(a0.ok && a2.ok && sfs.is_file(c0 + "/exefs/sdk") && sfs.is_file(c2 + "/exefs/sdk") &&
              bridge::pendingPrograms().empty(),
          "набор планов: подмена легла в папку каждой программы, набор пуст");
    const bridge::ReceiptBrief rb2 = bridge::receiptBrief(g2.tid);
    const std::vector<std::string> subs = bridge::ourSubprograms(g);
    CHECK(rb2.ours && rb2.swap && !rb2.module && subs.size() == 1 && subs[0] == g2.tid,
          "квитанция подпрограммы: game_tid = её папка; поиск папок подпрограмм её находит");
    {
        const std::vector<std::string> fromSub = bridge::ourSubprograms(g2);
        CHECK(fromSub.size() == 1 && fromSub[0] == g2.tid,
              "поиск папок подпрограмм от самой подпрограммы — те же папки той же игры (база одна)");
        bridge::GameCtx other = g;
        other.tid = "0100A6B01F2D6000";   // соседняя игра (база + 0x2000) — чужие папки не видит
        CHECK(bridge::ourSubprograms(other).empty(), "поиск папок подпрограмм соседней игры — пусто");
        const bridge::ReceiptBrief none = bridge::receiptBrief("0100A6B01F2D4001");
        CHECK(!none.dirExists && !none.ours, "квитанция папки, которой нет, — не наша");
    }

    //    Негатив: файл sdk поменялся между планом и записью — план подпрограммы пересобран, строки другие — отказ,
    //    ничего не записано.
    {
        const app::PlanView un = bridge::makePlan(app::OpKind::SdkUnswap, g2, "", "", false, false);
        const app::ApplyView ua = un.ok ? bridge::applyPending(g2, nullptr) : app::ApplyView{};
        CHECK(un.ok && ua.ok && !sfs.is_file(c2 + "/exefs/sdk"), "снятие подмены в подпрограмме");
        const std::string sdkFile = shim::g_root + "/sd/switch/" + std::string(MK_APP_NAME) + "/sdk/" + sdkName;
        const app::PlanView pp = bridge::makePlan(app::OpKind::SdkSwap, g2, "", sdkPath, false, false, sub);
        put(sdkFile, make_sdk_nso("nnSdk", "19_3_14", 10));
        const app::ApplyView pa = pp.ok ? bridge::applyPending(g2, nullptr) : app::ApplyView{};
        CHECK(pp.ok && !pa.ok && pa.error.key == "app/error/plan_changed" && !sfs.is_file(c2 + "/exefs/sdk"),
              "негатив: файлы изменились после плана подпрограммы — отказ app/error/plan_changed, ничего не легло");
        put(sdkFile, make_sdk_nso("nnSdk", "19_3_13", 9));
    }

    //    Снятие: сама игра и папка подпрограммы — по их квитанциям; папки не остаётся.
    {
        const app::PlanView p2 = bridge::makePlan(app::OpKind::SdkSwap, g2, "", sdkPath, false, false, sub);
        const app::ApplyView x2 = p2.ok ? bridge::applyPending(g2, nullptr) : app::ApplyView{};
        bridge::PlanOpts more;
        more.append = true;
        const app::PlanView u0 = bridge::makePlan(app::OpKind::Uninstall, g, "", "", false, false);
        const app::PlanView u2 = bridge::makePlan(app::OpKind::Uninstall, g2, "", "", false, false, more);
        const app::ApplyView y0 = u0.ok ? bridge::applyPending(g, nullptr) : app::ApplyView{};
        const app::ApplyView y2 = u2.ok ? bridge::applyPending(g2, nullptr) : app::ApplyView{};
        CHECK(x2.ok && u0.ok && u2.ok && y0.ok && y2.ok && !sfs.exists(c0) && !sfs.exists(c2) &&
                  bridge::ourSubprograms(g).empty(),
              "снятие: папки игры и подпрограммы убраны целиком");
    }

    // 8. Прогноз по всем программам (игра запускает свои программы): символ каталога, который импортирует только
    //    программа index 1, виден на странице (импортёр «main@<4 hex>»); повторный вход — из кэша; программа, чей код
    //    не открылся, — «не проверено», в кэш — с отметкой; при следующем входе перечитывается только она.
    {
        const std::string X = "_ZN2nn3ldn11SetProtocolENS0_8ProtocolE";
        const std::string execp = "_ZN2nn2oe14ExecuteProgramEiPKvm";
        bridge::GameCtx gm = g;
        gm.titleId = 0x0100A6B01F2D8000ull;
        gm.tid = "0100A6B01F2D8000";
        auto mainExefs = [&] {
            put(shim::g_root + "/ex/main", make_import_nso({execp}, 0x51));
            put(shim::g_root + "/ex/sdk", make_sdk_nso("nnSdk", "22_5_0", 7));
        };
        mainExefs();
        bridge::CheckKeys km;
        km.key = "content-id:patch:917504";
        km.fw = "19.0.1";
        km.ams = "1.9.4";
        km.programCount = 2;
        int mainOpens = 0, subOpens = 0, closes = 0;
        bool subOk = true;
        auto openMain = [&](plat::ExefsReport& rep) {
            ++mainOpens;
            mainExefs();
            rep.via = plat::ExefsVia::RawNcaWithKeys;
            return true;
        };
        bridge::CheckKeys::Program pr;
        pr.id = gm.titleId + 1;
        pr.tid = "0100A6B01F2D8001";
        pr.index = 1;
        pr.open = [&](plat::ExefsReport& rep) {
            ++subOpens;
            if (!subOk) return false;
            put(shim::g_root + "/ex/main", make_import_nso({X, execp}, 0x52));   // код программы index 1
            rep.via = plat::ExefsVia::RawNcaWithKeys;
            return true;
        };
        km.programs.push_back(pr);
        km.closeMain = [&] { ++closes; };
        km.closeProgram = [&] { ++closes; };
        auto importersOfX = [&](const app::GameDetails& d) {
            for (const auto& f : d.fixes.current.fixes)
                if (f.symbol == X) return f.importers;
            return std::vector<std::string>{};
        };
        // Только индекс 0 (программ не передано) — символа нет.
        bridge::CheckKeys k0 = km;
        k0.programs.clear();
        k0.key = "content-id:index0-only";
        app::GameDetails o0;
        bridge::checkGame(gm, k0, openMain, "", "", cand, o0);
        CHECK(o0.launchesPrograms == 1 && importersOfX(o0).empty() && o0.forecastPrograms.empty(),
              "прогноз по индексу 0: символа программы index 1 нет");
        app::GameDetails p1;
        bridge::checkGame(gm, km, openMain, "", "", cand, p1);
        const std::vector<std::string> who = importersOfX(p1);
        CHECK(!p1.checkFromCache && subOpens == 1 && closes == 2 && p1.forecastPrograms.size() == 1 &&
                  p1.forecastNotChecked.empty() && who.size() == 1 && who[0] == "main@8001",
              "прогноз по всем программам: символ из программы index 1 виден, импортёр main@8001");
        const std::string cfile = shim::g_root + "/sd/switch/" + std::string(MK_APP_NAME) + "/cache/game/" + gm.tid + ".json";
        const Bytes cb = sfs.read_file(cfile);
        CHECK(std::string(cb.begin(), cb.end()).find("\"programs\"") != std::string::npos, "кэш: сведения о программах записаны");
        app::GameDetails p2;
        const int opensBefore = mainOpens + subOpens;
        bridge::checkGame(gm, km, openMain, "", "", cand, p2);
        CHECK(p2.checkFromCache && mainOpens + subOpens == opensBefore && importersOfX(p2) == who && p2.forecastPrograms.size() == 1,
              "повторный вход — из кэша, ни одна exefs не открывается, прогноз тот же");
        // Кэш прежней версии (без сведений о программах) у игры, которая запускает свои программы, — промах.
        {
            nlohmann::json j = nlohmann::json::parse(std::string(cb.begin(), cb.end()));
            CHECK(j.contains("programs") && j["launches_programs"] == true, "кэш: поля programs и launches_programs есть");
            j.erase("programs");
            const std::string t = j.dump(1);
            put(cfile, Bytes(t.begin(), t.end()));
            app::GameDetails p3;
            bridge::checkGame(gm, km, openMain, "", "", cand, p3);
            CHECK(!p3.checkFromCache && p3.forecastPrograms.size() == 1, "кэш без сведений о программах — промах, прочитано заново");
        }
        // Код программы не открылся — «не проверено» на странице; в кэш — с отметкой opened = false.
        subOk = false;
        km.key = "content-id:sub-fails";
        app::GameDetails p4;
        bridge::checkGame(gm, km, openMain, "", "", cand, p4);
        bool noted = false;
        for (const auto& n : p4.notes) noted |= n.key == "app/programs/forecast_not_checked";
        CHECK(p4.forecastNotChecked.size() == 1 && p4.forecastNotChecked[0] == pr.tid && noted && importersOfX(p4).empty(),
              "код программы не прочитан — «не проверено» и строка на странице");
        app::GameDetails p5;
        const int subBefore = subOpens, mainBefore = mainOpens;
        bridge::checkGame(gm, km, openMain, "", "", cand, p5);
        bool noted5 = false;
        for (const auto& n : p5.notes) noted5 |= n.key == "app/programs/forecast_not_checked";
        CHECK(p5.checkFromCache && subOpens == subBefore + 1 && mainOpens == mainBefore && p5.forecastNotChecked.size() == 1 &&
                  noted5,
              "повторный вход: основная из кэша (не открывается), непрочитанная — пробуется снова; не открылась — «не проверено»");
        subOk = true;   // разовый отказ прошёл
        app::GameDetails p6;
        bridge::checkGame(gm, km, openMain, "", "", cand, p6);
        CHECK(p6.checkFromCache && subOpens == subBefore + 2 && mainOpens == mainBefore && p6.forecastNotChecked.empty() &&
                  p6.forecastPrograms.size() == 1 && importersOfX(p6) == std::vector<std::string>({"main@8001"}) &&
                  p6.fixes.ownSdkOk && p6.fixes.current.ok,
              "непрочитанная прочиталась: перечитана только она (основная — из кэша), символ X вошёл в прогноз");
        app::GameDetails p7;
        bridge::checkGame(gm, km, openMain, "", "", cand, p7);
        CHECK(p7.checkFromCache && subOpens == subBefore + 2 && mainOpens == mainBefore && p7.forecastNotChecked.empty() &&
                  importersOfX(p7) == std::vector<std::string>({"main@8001"}),
              "запись кэша обновлена: следующий вход ничего не открывает");
        // Повторная попытка: своя sdk программы есть, но не читается — не сливается, остаётся «не прочитана», в следующий
        // раз — снова; прочиталась — в прогнозе.
        {
            bridge::CheckKeys kr = km;
            kr.key = "content-id:retry-bad-sdk";
            int mode = 0;   // 0 — не открывается, 1 — sdk битая, 2 — всё в порядке
            int tries = 0;
            kr.programs[0].open = [&](plat::ExefsReport& rep) {
                ++tries;
                if (mode == 0) return false;
                put(shim::g_root + "/ex/main", make_import_nso({X, execp}, 0x54));
                if (mode == 1) put(shim::g_root + "/ex/sdk", Bytes{'N', 'S', 'O', '0', 1, 2, 3});
                rep.via = plat::ExefsVia::RawNcaWithKeys;
                return true;
            };
            kr.closeProgram = [&] { put(shim::g_root + "/ex/sdk", make_sdk_nso("nnSdk", "22_5_0", 7)); };
            app::GameDetails r1, r2, r3, r4;
            bridge::checkGame(gm, kr, openMain, "", "", cand, r1);
            mode = 1;
            bridge::checkGame(gm, kr, openMain, "", "", cand, r2);
            CHECK(r2.checkFromCache && tries == 2 && r2.forecastNotChecked.size() == 1 && importersOfX(r2).empty() &&
                      r2.fixes.ownSdkOk,
                  "повтор: своя sdk программы не читается — не слито, «не проверено», своя sdk основной цела");
            bridge::checkGame(gm, kr, openMain, "", "", cand, r3);
            CHECK(r3.checkFromCache && tries == 3 && r3.forecastNotChecked.size() == 1,
                  "сбой чтения sdk в кэше не закреплён — следующий вход пробует снова");
            mode = 2;
            bridge::checkGame(gm, kr, openMain, "", "", cand, r4);
            CHECK(tries == 4 && r4.forecastNotChecked.empty() && !importersOfX(r4).empty(), "прочиталась — в прогнозе");
        }
        // Повторная попытка у игры, у основной программы которой своей sdk нет (SDK_ABSENT): сторона своей sdk не
        // ставится — как в полном пути.
        {
            bridge::CheckKeys kn = km;
            kn.key = "content-id:main-no-sdk";
            bool ok = false;
            auto openMainNoSdk = [&](plat::ExefsReport& rep) {
                put(shim::g_root + "/ex/main", make_import_nso({execp}, 0x55));
                sfs.rename(shim::g_root + "/ex/sdk", shim::g_root + "/ex/sdk.away");
                rep.via = plat::ExefsVia::RawNcaWithKeys;
                return true;
            };
            kn.closeMain = [&] { sfs.rename(shim::g_root + "/ex/sdk.away", shim::g_root + "/ex/sdk"); };
            kn.programs[0].open = [&](plat::ExefsReport& rep) {
                if (!ok) return false;
                put(shim::g_root + "/ex/main", make_import_nso({X, execp}, 0x56));   // у программы sdk есть
                rep.via = plat::ExefsVia::RawNcaWithKeys;
                return true;
            };
            kn.closeProgram = [] {};
            app::GameDetails n1, n2, n3;
            bridge::checkGame(gm, kn, openMainNoSdk, "", "", cand, n1);
            CHECK(!n1.checkFromCache && n1.forecastNotChecked.size() == 1 && n1.sdk.exefsSdk.empty(),
                  "основная без своей sdk, программа не прочиталась — записано с отметкой");
            ok = true;
            bridge::checkGame(gm, kn, openMainNoSdk, "", "", cand, n2);
            kn.useCache = false;
            bridge::checkGame(gm, kn, openMainNoSdk, "", "", cand, n3);
            CHECK(n2.checkFromCache && n2.forecastNotChecked.empty() && n2.forecastPrograms.size() == 1 && n2.sdk.exefsSdk.empty() &&
                      !n2.fixes.ownSdkOk && n2.sdk.exefsSdk == n3.sdk.exefsSdk && n2.fixes.ownSdkOk == n3.fixes.ownSdkOk,
                  "повтор при SDK_ABSENT основной — программа вошла, стороны своей sdk нет (как в полном пути)");
        }
        // Своей sdk у программы нет (SDK_ABSENT) — «Сейчас у игры» (своя sdk основной) не пропадает.
        {
            bridge::CheckKeys ka = km;
            ka.key = "content-id:sub-no-sdk";
            ka.programs[0].open = [&](plat::ExefsReport& rep) {
                ++subOpens;
                put(shim::g_root + "/ex/main", make_import_nso({X, execp}, 0x53));
                sfs.rename(shim::g_root + "/ex/sdk", shim::g_root + "/ex/sdk.away");   // у этой программы sdk нет
                rep.via = plat::ExefsVia::RawNcaWithKeys;
                return true;
            };
            ka.closeProgram = [&] { sfs.rename(shim::g_root + "/ex/sdk.away", shim::g_root + "/ex/sdk"); };
            app::GameDetails a1, a2;
            bridge::checkGame(gm, ka, openMain, "", "", cand, a1);
            bridge::checkGame(gm, ka, openMain, "", "", cand, a2);
            CHECK(a1.fixes.ownSdkOk && a1.fixes.current.ok && !a1.sdk.exefsSdk.empty() && a2.checkFromCache &&
                      a2.fixes.ownSdkOk && a2.fixes.current.ok && !importersOfX(a1).empty(),
                  "у программы sdk нет — своя sdk основной и «Сейчас у игры» остаются (и из кэша)");
        }
        // Однопрограммная игра с теми же файлами: путь прежний — программы не открываются, полей нет.
        bridge::CheckKeys k1 = km;
        k1.programCount = 1;
        k1.key = "content-id:single";
        subOk = true;
        const int subB = subOpens;
        app::GameDetails s1;
        bridge::checkGame(gm, k1, openMain, "", "", cand, s1);
        CHECK(subOpens == subB && s1.launchesPrograms == -1 && s1.forecastPrograms.empty() && importersOfX(s1).empty(),
              "однопрограммная: другие программы не читаются, прогноз прежний");
    }

    std::printf("bridge: %d прошло, %d нет\n", g_pass, g_fail);
    return g_fail == 0 && g_pass > 0 ? 0 : 1;
}
