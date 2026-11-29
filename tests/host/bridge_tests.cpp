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

    std::printf("bridge: %d прошло, %d нет\n", g_pass, g_fail);
    return g_fail == 0 && g_pass > 0 ? 0 : 1;
}
