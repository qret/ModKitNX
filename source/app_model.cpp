// SPDX-License-Identifier: GPL-3.0-or-later
// ModKitNX — модель приложения. См. app_model.hpp.
#include "app_model.hpp"

#include <sys/stat.h>

#include <mk/cache.hpp>
#include <mk/program.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <set>

#include "core_bridge.hpp"
#include "harvest_view.hpp"
#include "sdk_check_text.hpp"
#include "platform/content.hpp"
#include "platform/core_fs.hpp"
#include "platform/exefs.hpp"
#include "platform/file_time.hpp"
#include "platform/forwarder.hpp"
#include "platform/log.hpp"
#include "platform/paths.hpp"
#include "platform/sdk_harvest.hpp"
#include "platform/sdk_scan.hpp"
#include "platform/services.hpp"
#include "platform/timing.hpp"
#include "platform/titles.hpp"

namespace mk::app {

namespace {

namespace C = mk::cache;

bool fileExists(const std::string& p) {
    struct stat st;
    return ::stat(p.c_str(), &st) == 0;
}

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string swapPathFor(uint64_t tid) { return plat::paths::contentsDirFor(tid) + "exefs/sdk"; }
std::string receiptPathFor(uint64_t tid) { return plat::paths::contentsDirFor(tid) + "nxredirect.json"; }
std::string iconPathFor(const std::string& tid) { return plat::paths::kIconsCacheDir + tid + ".jpg"; }

mk::Env env() { return mk::Env{plat::posixFs(), plat::nxHash(), plat::nxClock()}; }
const std::string& appKey() {
    static const std::string k = C::app_key(MK_APP_VERSION);
    return k;
}

// Кэш списка игр в памяти (games.json): один на процесс, под своим мьютексом. Только показ.
std::mutex g_gamesMtx;
bool g_gamesLoaded = false;
C::GamesCache g_games;
// После Y «Обновить» (полный проход мимо кэша) страница каждой игры один раз проверяется живьём и перезаписывает
// game/<TID>.json. Под g_gamesMtx.
std::set<std::string> g_liveCheckOnce;

void loadGamesCacheLocked() {
    if (g_gamesLoaded) return;
    mk::Env e = env();
    g_games = C::parse_games(C::read_cache_file(e, plat::paths::kGamesCache), appKey());
    g_gamesLoaded = true;
}

void saveGamesCacheLocked() {
    mk::Env e = env();
    try {
        C::write_cache_file(e, plat::paths::kGamesCache, C::dump_games(g_games, appKey()));
    } catch (const std::exception& ex) {
        MK_LOG("model: games cache not saved: %s", ex.what());   // кэш — только ускорение
    }
}

// Подмена exefs/sdk игры: лежит ли, nnSdk ли, версия, sha256. По отпечатку файла (размер, mtime, начало) — из кэша
// записи игры; другой файл или bypass — опознание целиком (и запись в кэш). Ошибка чтения в кэш не идёт.
struct SwapState {
    bool present = false, nn = false;
    std::string version, sha;
};
SwapState swapState(uint64_t id, C::GameEntry* entry, bool bypass, bool& dirty) {
    SwapState s;
    const std::string path = swapPathFor(id);
    s.present = fileExists(path);
    if (!s.present) {
        if (entry && entry->swap) {
            entry->swap.reset();
            dirty = true;
        }
        return s;
    }
    mk::Env e = env();
    std::optional<C::FileStamp> stamp;
    try {
        stamp = C::stamp_file(e, path, plat::fileMtime);
    } catch (const std::exception&) {
    }
    if (!bypass && entry && entry->swap && stamp && C::same_stamp(entry->swap->stamp, *stamp)) {
        s.nn = entry->swap->nnsdk;
        s.version = entry->swap->version;
        s.sha = entry->swap->sha256;
        return s;
    }
    bridge::SdkProbe p;
    if (bridge::identifySdk(path, p)) {
        s.nn = p.isNnSdk;
        s.version = p.isNnSdk ? p.mwVersion : "";
        s.sha = p.sha256;
        if (entry && stamp) {
            entry->swap = C::SwapInfo{*stamp, s.nn, s.version, s.sha};
            dirty = true;
        }
    } else if (entry && entry->swap) {
        entry->swap.reset();
        dirty = true;
    }
    return s;
}

// Метки строки — ОДИН способ для списка, строки после операции и страницы игры: квитанция (stat), моды (stat),
// подмена (swapState), значок sdk (adviseSdk по sdk игры из NCA и подмене, без списка найденных).
ProgramLine programLineOf(uint64_t pid, int index, int launches) {
    ProgramLine l;
    l.id = pid;
    l.tid = plat::paths::tidHex(pid);
    l.index = index;
    const bridge::ReceiptBrief rb = bridge::receiptBrief(l.tid);
    l.installed = rb.ours;
    l.module = rb.ours && rb.module;
    l.swap = rb.ours && rb.swap;
    l.target = programIsTarget(index, l.installed, launches);
    return l;
}

// Строки программ по id_offset записей Program (индекс 0 — сама игра, первой).
std::vector<ProgramLine> programLinesOf(uint64_t appId, const std::vector<uint8_t>& offs, int launches) {
    std::vector<ProgramLine> v;
    v.push_back(programLineOf(appId, 0, launches));
    const uint64_t base = mk::program::application_base(appId);
    for (uint8_t o : offs)
        if (o != 0) v.push_back(programLineOf(base + o, o, launches));
    return v;
}

SwapState fillRowLabels(GameRow& r, const plat::Version3& fw, C::GameEntry* entry, bool bypass, bool& dirty) {
    r.ourInstalled = fileExists(receiptPathFor(r.id));
    // Игра из нескольких программ (известна по записи games.json со страницы игры — ncm здесь не зовётся): частичная
    // установка — по квитанциям папок её программ.
    r.partialInstall = false;
    if (entry && entry->program_offsets.size() > 1) {
        const int launches = entry->launches_programs ? (*entry->launches_programs ? 1 : 0) : -1;
        std::vector<ProgramLine> lines = programLinesOf(r.id, entry->program_offsets, launches);
        const int eff = effectiveLaunches(launches, lines);
        if (eff != launches) retarget(lines, eff);
        r.partialInstall = partialInstall(lines);
    }
    r.modsAvailable = fileExists(plat::paths::kModsDir + r.tid);
    const SwapState s = swapState(r.id, entry, bypass, dirty);
    const plat::SdkAdvice a = plat::adviseSdk(plat::Version3::fromString(r.gameSdk), plat::Version3{}, fw, s.present,
                                              s.nn, plat::Version3::fromString(s.version), {});
    r.sdkNeed = a.need;
    return s;
}

bridge::GameCtx ctxFor(const GameRow& row, bool exefsOpen) {
    bridge::GameCtx g;
    g.titleId = row.id;
    g.tid = row.tid;
    g.displayVersion = row.version;
    g.exefsOpen = exefsOpen;
    return g;
}

// Открыть exefs игры заново (для плана и записи): program NCA → заголовок → Code FS.
bool openExefs(const GameDetails& d, plat::ExefsMount& mount) {
    plat::ProgramNca nca;
    if (!plat::findProgramNca(d.row.id, nca)) return false;
    plat::ExefsReport rep;
    return mount.open(d.programId, nca, rep);
}

// ---------------- игра из нескольких программ (30.11.2026)

// Строки блока «Программы игры»: записи Program (ncm) и папки подпрограмм с нашей квитанцией. Однопрограммная игра
// без таких папок — пусто (всё как раньше).
void fillPrograms(GameDetails& d, const std::vector<uint8_t>& offs) {
    const std::vector<std::string> subs = bridge::ourSubprograms(ctxFor(d.row, false));
    if (offs.size() <= 1 && subs.empty()) return;
    d.programs = programLinesOf(d.row.id, offs, d.launchesPrograms);
    std::set<std::string> seen;
    for (const auto& l : d.programs) seen.insert(l.tid);
    for (const auto& t : subs)
        if (!seen.count(t)) d.programs.push_back(programLineOf(std::stoull(t, nullptr, 16), -1, d.launchesPrograms));
    // Признак не известен, а наше в подпрограмме стоит — игра запускает свои программы (ставили мы их только так).
    const int eff = effectiveLaunches(d.launchesPrograms, d.programs);
    if (eff != d.launchesPrograms) {
        MK_LOG("model: programs %s: launches unknown, our subprogram installed - treated as launching", d.row.tid.c_str());
        d.launchesPrograms = eff;
        retarget(d.programs, eff);
    }
    for (const auto& l : d.programs)
        if (l.index != 0 && l.installed) d.otherProgramsInstalled = true;
    d.partialInstall = partialInstall(d.programs);
    MK_LOG("model: programs %s: %zu (launches=%d partial=%d others=%d)", d.row.tid.c_str(), d.programs.size(),
           d.launchesPrograms, d.partialInstall, d.otherProgramsInstalled);
}

// Папки подпрограмм с нашей квитанцией (живьём) — строками.
std::vector<ProgramLine> ourSubLines(const GameDetails& d) {
    std::vector<ProgramLine> v;
    for (const auto& t : bridge::ourSubprograms(ctxFor(d.row, false))) v.push_back(programLineOf(std::stoull(t, nullptr, 16), -1, 0));
    return v;
}

// На какие программы идёт операция (правило — programTargets). Признак «запускает» не известен — по коду игры сейчас.
std::vector<uint64_t> planTargets(OpKind op, const GameDetails& d, int& launches) {
    const bool needsCode = (op == OpKind::Install || op == OpKind::SdkSwap);
    launches = d.launchesPrograms;
    if (needsCode && launches < 0) {
        bool multi = false;
        for (const auto& l : d.programs) multi |= l.index > 0;
        if (multi) {
            plat::ExefsMount m;
            if (openExefs(d, m)) launches = bridge::exefsLaunchesPrograms() ? 1 : 0;
            m.close();
            MK_LOG("model: %s launches programs (live): %d", d.row.tid.c_str(), launches);
        }
    }
    return programTargets(d.row.id, d.programs, needsCode, op == OpKind::SdkUnswap, launches,
                          (d.programs.empty() || needsCode) ? std::vector<ProgramLine>{} : ourSubLines(d));
}

// Записать в games.json, какие у игры программы и запускает ли она их (для метки «Установлено частично» в списке без
// ncm). launches < 0 — прежнее значение не затирается. Только у игр с программами больше одной.
void rememberPrograms(const GameDetails& d, int launches) {
    std::vector<uint8_t> offs;
    for (const auto& l : d.programs)
        if (l.index >= 0) offs.push_back(static_cast<uint8_t>(l.index));
    if (offs.size() <= 1) return;
    std::lock_guard<std::mutex> lock(g_gamesMtx);
    loadGamesCacheLocked();
    auto it = g_games.games.find(d.row.tid);
    if (it == g_games.games.end()) return;
    C::GameEntry& e = it->second;
    std::optional<bool> l = e.launches_programs;
    if (launches >= 0) l = launches == 1;
    if (e.program_offsets == offs && e.launches_programs == l) return;
    e.program_offsets = offs;
    e.launches_programs = l;
    saveGamesCacheLocked();
}

// Подмена легла: её отпечаток и опознание — сразу в games.json (файл тот же, что в плане, — без чтения целиком).
void rememberSwap(const GameDetails& d, const bridge::SdkProbe& swapped) {
    if (!swapped.isNso) return;
    mk::Env e = env();
    const std::string path = swapPathFor(d.row.id);
    try {
        const C::FileStamp stamp = C::stamp_file(e, path, plat::fileMtime);
        std::lock_guard<std::mutex> lock(g_gamesMtx);
        loadGamesCacheLocked();
        auto it = g_games.games.find(d.row.tid);
        if (it != g_games.games.end()) {
            it->second.swap = C::SwapInfo{stamp, swapped.isNnSdk, swapped.isNnSdk ? swapped.mwVersion : "",
                                          swapped.sha256};
            saveGamesCacheLocked();
        }
    } catch (const std::exception& ex) {
        MK_LOG("model: swap stamp %s: %s", path.c_str(), ex.what());   // кэш — только ускорение
    }
}

Text programText(const char* key, const std::string& tid, const Text& inner) {
    Text t = textOf(key, {tid});
    t.sub.push_back(inner);
    t.fallback = tid + ": " + (inner.fallback.empty() ? inner.key : inner.fallback);
    return t;
}

int indexOf(const GameDetails& d, uint64_t pid) {
    for (const auto& l : d.programs)
        if (l.id == pid) return l.index;
    return -1;
}

}  // namespace

Model& Model::instance() {
    static Model m;
    return m;
}

void Model::startup() {
    servicesOk_ = plat::initServices();
    (void)console();
}

void Model::shutdown() { plat::exitServices(); }

plat::ConsoleInfo Model::console() { return plat::queryConsole(); }

std::vector<GameRow> Model::loadGames(bool bypassCache) {
    const uint64_t t0 = plat::nowMs();
    std::vector<GameRow> rows;
    std::vector<uint64_t> ids;
    if (!plat::listApplicationIds(ids)) return rows;
    const plat::Version3 fw = console().firmware;
    mk::Env e = env();
    uint64_t tNs = 0, tNcm = 0, tHdr = 0, tLabels = 0;
    size_t hits = 0, misses = 0;

    std::lock_guard<std::mutex> lock(g_gamesMtx);
    loadGamesCacheLocked();
    bool dirty = bypassCache;   // Y — перезаписать кэш свежим проходом
    std::set<std::string> present;
    for (uint64_t id : ids) {
        GameRow r;
        r.id = id;
        r.tid = plat::paths::tidHex(id);
        present.insert(r.tid);

        uint64_t t = plat::nowMs();
        plat::ProgramNca nca;
        const bool hasNca = plat::findProgramNca(id, nca);
        const std::string key = hasNca ? plat::contentKeyOf(nca) : std::string();
        tNcm += plat::nowMs() - t;

        C::GameEntry* entry = nullptr;
        auto it = g_games.games.find(r.tid);
        if (it != g_games.games.end()) entry = &it->second;
        bool hit = false;
        if (!bypassCache && entry && !key.empty() && entry->key == key) {
            hit = true;
            r.name = entry->name;
            r.version = entry->version;
            r.gameSdk = entry->game_sdk;
            if (entry->icon) {
                try {
                    r.icon = e.fs.read_file(iconPathFor(r.tid));
                } catch (const std::exception&) {
                    hit = false;   // иконки нет на карте — перечитать игру
                }
            }
        }
        if (hit) {
            ++hits;
        } else {
            ++misses;
            t = plat::nowMs();
            plat::TitleControl tc;
            const bool ok = plat::readTitleControl(id, tc);
            tNs += plat::nowMs() - t;
            if (!ok) continue;  // запись без установленного контента
            r.name = tc.name.empty() ? r.tid : tc.name;
            r.version = tc.displayVersion;
            r.icon = std::move(tc.iconJpeg);
            r.gameSdk.clear();
            t = plat::nowMs();
            plat::NcaHeaderInfo hdr;
            if (hasNca && plat::readProgramNcaHeader(nca, hdr)) r.gameSdk = hdr.sdkAddon.toString();
            tHdr += plat::nowMs() - t;
            if (!key.empty()) {
                C::GameEntry& ne = g_games.games[r.tid];   // подмену (по отпечатку) из прежней записи не теряем
                C::set_entry_key(ne, key);   // другое содержимое — набор программ узнает страница игры заново
                ne.name = r.name;
                ne.version = r.version;
                ne.game_sdk = r.gameSdk;
                ne.icon = false;
                if (!r.icon.empty()) {
                    try {
                        C::write_cache_file(e, iconPathFor(r.tid), Bytes(r.icon.begin(), r.icon.end()));
                        ne.icon = true;
                    } catch (const std::exception& ex) {
                        MK_LOG("model: icon cache %s not saved: %s", r.tid.c_str(), ex.what());
                    }
                }
                entry = &ne;
                dirty = true;
            } else {
                entry = nullptr;   // без program NCA (картридж вынут) — без кэша
            }
        }
        t = plat::nowMs();
        (void)fillRowLabels(r, fw, entry, bypassCache, dirty);
        tLabels += plat::nowMs() - t;
        rows.push_back(std::move(r));
    }
    // Игр, которых больше нет, — из кэша вон (запись, иконка, проверка игры). Это кэш приложения, не данные
    // пользователя.
    for (auto it = g_games.games.begin(); it != g_games.games.end();) {
        if (!present.count(it->first)) {
            it = g_games.games.erase(it);
            dirty = true;
        } else {
            ++it;
        }
    }
    const size_t pruned = C::remove_cache_files(e, plat::paths::kCacheDir, &present, false);
    if (dirty) saveGamesCacheLocked();
    if (bypassCache) g_liveCheckOnce = present;
    std::sort(rows.begin(), rows.end(), [](const GameRow& a, const GameRow& b) { return lower(a.name) < lower(b.name); });
    MK_LOG("model: %zu games listed; cache %s: %zu hit, %zu read, %zu stale files removed", rows.size(),
           bypassCache ? "bypass" : "on", hits, misses, pruned);
    MK_LOG("model: step list ns=%llu ms ncm=%llu ms nca-header=%llu ms labels=%llu ms total=%llu ms",
           (unsigned long long)tNs, (unsigned long long)tNcm, (unsigned long long)tHdr, (unsigned long long)tLabels,
           plat::msSince(t0));
    return rows;
}

GameRow Model::refreshRow(const GameRow& base) {
    GameRow r = base;
    const plat::Version3 fw = console().firmware;
    std::lock_guard<std::mutex> lock(g_gamesMtx);
    loadGamesCacheLocked();
    auto it = g_games.games.find(r.tid);
    bool dirty = false;
    (void)fillRowLabels(r, fw, it != g_games.games.end() ? &it->second : nullptr, false, dirty);
    if (dirty) saveGamesCacheLocked();
    MK_LOG("model: row %s ours=%d mods=%d sdkNeed=%d", r.tid.c_str(), r.ourInstalled, r.modsAvailable,
           static_cast<int>(r.sdkNeed));
    return r;
}

void Model::scanSdkLocked(bool useCache) {
    plat::SdkScanStats stats;
    sdk_ = plat::scanSdk(stats, useCache);  // опознание и склейка повторов — ядро (mk::scan_sdk)
    sdkScanned_ = true;
}

std::vector<SdkLine> Model::sdkList(bool reload, bool bypassCache) {
    std::lock_guard<std::mutex> lock(sdkMtx_);
    if (reload || !sdkScanned_) scanSdkLocked(!bypassCache);
    std::vector<SdkLine> out;
    for (const auto& f : sdk_) {
        SdkLine l;
        l.fileName = f.fileName;
        l.version = f.versionText;
        l.path = f.path;
        l.inOwn = f.inOwn;
        l.inDbi = f.inDbi;
        l.sameVersionOtherBuild = f.sameVersionOtherBuild;
        l.allPaths = f.allPaths;
        l.fromGame = f.fromGame;
        l.fromGameVersion = f.fromGameVersion;
        l.sha256 = f.sha256Hex;
        out.push_back(std::move(l));
    }
    return out;
}

GameDetails Model::loadDetails(const GameRow& row, bool bypassCache) {
    const uint64_t t0 = plat::nowMs();
    GameDetails d;
    d.row = row;
    const plat::ConsoleInfo ci = console();
    d.sdk.firmware = ci.firmware.valid ? ci.firmwareDisplay : "";
    d.sdk.atmosphere = ci.amsKnown ? ci.atmosphere.toString() : "";
    d.zbicNeed = plat::zbicPolicy(ci.firmware, ci.amsKnown, ci.atmosphere);

    plat::ProgramNca nca;
    plat::NcaHeaderInfo hdr;
    d.programFound = plat::findProgramNca(row.id, nca);
    d.fromPatch = nca.fromPatch;
    d.patchVersion = nca.patchVersion;
    d.rsvKnown = nca.rsvKnown;
    if (nca.rsvKnown) d.requiredFirmware = plat::hosVersionText(nca.requiredSystemVersion);
    d.programId = row.id;
    if (d.programFound && plat::readProgramNcaHeader(nca, hdr)) {
        d.sdk.ncaSdk = hdr.sdkAddon.toString();
        d.row.gameSdk = d.sdk.ncaSdk;
        if ((!d.rsvKnown || nca.requiredSystemVersion == 0) && hdr.sdkAddon.major > 0)
            d.requiredFwBySdkMajor = hdr.sdkAddon.major;
        d.hasRightsId = hdr.hasRightsId;
        // Как до выбора по id_offset: program id — из заголовка (заголовок здесь всё равно читается ради sdk).
        if (hdr.programId != 0) d.programId = hdr.programId;
        d.programIdMismatch = (hdr.programId != 0 && hdr.programId != row.id);
    }
    // Программы игры (ncm): больше одной — проверка узнаёт и «запускает ли игра свои программы».
    std::vector<uint8_t> offs;
    (void)plat::listProgramOffsets(row.id, offs);
    // NCA другой программы мультипрограммной игры findProgramNca не берёт (programFound = false), причина — в
    // журнале выбора (exefs-read.txt); у однопрограммной — флаг, как раньше.
    if (nca.programMismatch) d.programIdMismatch = true;

    // Метки строки (то, что увидит список) и подмена sdk — тем же способом, что в списке.
    SwapState sw;
    {
        std::lock_guard<std::mutex> lock(g_gamesMtx);
        if (g_liveCheckOnce.erase(row.tid)) bypassCache = true;
        loadGamesCacheLocked();
        auto it = g_games.games.find(row.tid);
        bool dirty = false;
        sw = fillRowLabels(d.row, ci.firmware, it != g_games.games.end() ? &it->second : nullptr, bypassCache, dirty);
        if (dirty) saveGamesCacheLocked();
    }
    d.sdk.swapPresent = sw.present;
    d.sdk.swapIsNnSdk = sw.nn;
    d.sdk.swapVersion = sw.version;
    d.ourInstalled = d.row.ourInstalled;   // уточняет checkGame по квитанции

    std::vector<plat::FoundSdk> found;
    {
        std::lock_guard<std::mutex> lock(sdkMtx_);
        if (!sdkScanned_) scanSdkLocked();
        found = sdk_;
    }
    std::vector<std::pair<std::string, std::string>> cand;
    for (const auto& f : found) cand.emplace_back(f.path, f.sha256Hex);

    // Проверка игры: данные ядра по exefs — из кэша game/<TID>.json или из exefs (откроется только при промахе);
    // квитанция — живьём; «Что исправит модуль» — для текущей sdk и каждой найденной.
    bridge::CheckKeys keys;
    keys.key = d.programFound ? plat::contentKeyOf(nca) : std::string();
    keys.fw = ci.firmware.valid ? ci.firmware.toString() : "?";
    keys.ams = ci.amsKnown ? ci.atmosphere.toString() : "?";
    keys.useCache = !bypassCache;
    keys.programCount = offs.size() > 1 ? offs.size() : 1;
    plat::ExefsMount mount;
    auto opener = [&](plat::ExefsReport& rep) { return d.programFound && mount.open(d.programId, nca, rep); };
    // Другие программы — для прогноза по всем программам (если игра их запускает; решает проверка): exefs каждой —
    // по очереди, после закрытия индекса 0.
    plat::ExefsMount subMount;
    if (offs.size() > 1) {
        const uint64_t base = mk::program::application_base(row.id);
        for (uint8_t o : offs) {
            if (o == 0) continue;
            bridge::CheckKeys::Program pr;
            pr.id = base + o;
            pr.tid = plat::paths::tidHex(pr.id);
            pr.index = o;
            const uint64_t pid = pr.id;
            pr.open = [&subMount, pid](plat::ExefsReport& rep) {
                plat::ProgramNca pn;
                return plat::findProgramNca(pid, pn) && subMount.open(pid, pn, rep);
            };
            keys.programs.push_back(std::move(pr));
        }
        keys.closeMain = [&mount] { mount.close(); };
        keys.closeProgram = [&subMount] { subMount.close(); };
    }
    bridge::checkGame(ctxFor(row, false), keys, opener, sw.present ? swapPathFor(row.id) : std::string(), sw.sha, cand, d);
    mount.close();
    subMount.close();
    d.mods = bridge::findMods(ctxFor(row, false));
    fillPrograms(d, offs);
    if (!d.programs.empty()) {
        d.row.partialInstall = d.partialInstall;   // список получит ту же метку (onRowChanged)
        rememberPrograms(d, d.launchesPrograms);
    }

    // Блок sdk: вывод простыми словами.
    d.sdk.advice = plat::adviseSdk(hdr.sdkAddon, plat::Version3::fromString(d.sdk.exefsSdk), ci.firmware,
                                   d.sdk.swapPresent, d.sdk.swapIsNnSdk, plat::Version3::fromString(d.sdk.swapVersion),
                                   found);
    // ZBIC снимается только если игра сжата И правило говорит «нужно». Если ядро не ответило — решает правило.
    d.zbicUnpack = plat::zbicUnpackNeeded(d.zbicNeed) && (d.coreOk ? d.zbic : true);
    d.ok = true;
    MK_LOG("model: details %s exefs=%s cache=%d core=%d zbic=%d ours=%d sdkNeed=%d rowSdkNeed=%d %llu ms", row.tid.c_str(),
           plat::exefsViaName(d.exefs.via), d.checkFromCache, d.coreOk, d.zbic, d.ourInstalled,
           static_cast<int>(d.sdk.advice.need), static_cast<int>(d.row.sdkNeed), plat::msSince(t0));
    return d;
}

PlanView Model::plan(OpKind op, const GameDetails& d, const std::string& modPath, const std::string& sdkPath,
                     bool debugBuild) {
    int launches = -1;
    const std::vector<uint64_t> targets = planTargets(op, d, launches);
    if (d.launchesPrograms < 0 && launches >= 0) rememberPrograms(d, launches);
    if (targets.size() <= 1) {
        // Одна программа — как раньше.
        // Установке нужна exefs игры; снятию и подмене sdk — нет, но открыть не вредно. Кэш здесь не участвует:
        // план строится по живым файлам.
        plat::ExefsMount mount;
        const bool open = openExefs(d, mount);
        PlanView v = bridge::makePlan(op, ctxFor(d.row, open), modPath, sdkPath, d.zbicUnpack, debugBuild);
        mount.close();
        return v;
    }
    // Игра запускает свои программы (или остались папки подпрограмм): план — на каждую программу по очереди, каждая
    // в свою atmosphere/contents/<program id>. exefs открывается одна за раз (устройство mkexefs: одно на процесс).
    bridge::clearPending();
    PlanView agg;
    agg.op = op;
    const bool needsCode = (op == OpKind::Install || op == OpKind::SdkSwap);
    // sdk для подпрограмм: выбранная; не выбрана, а в основной программе стоит наша подмена — та же sdk (иначе
    // подпрограмма грузила бы родную sdk — то же зависание).
    // В папке основной программы — ЧУЖАЯ exefs/sdk (не наша, Р-09): её не трогаем и не копируем; подпрограммам —
    // только sdk, которую пользователь выбрал сам (индексу 0 она не ставится), иначе без подмены — с предупреждением.
    const bool foreignMain = d.sdk.swapPresent && !d.sdk.swapOurs;
    std::string subSdk = sdkPath;
    if (op == OpKind::Install && sdkPath.empty() && !d.installedSdkSha.empty()) {
        std::vector<std::pair<std::string, std::string>> found;
        for (const auto& l : sdkList(false)) found.emplace_back(l.path, l.sha256);
        subSdk = subprogramSdk("", d.installedSdkSha, found, "", "");
        if (subSdk.empty()) {
            bridge::SdkProbe pr;
            const std::string mainSwap = swapPathFor(d.row.id);
            if (bridge::identifySdk(mainSwap, pr) && pr.isNnSdk) subSdk = subprogramSdk("", d.installedSdkSha, {}, mainSwap, pr.sha256);
        }
        MK_LOG("model: plan %s: subprograms sdk %s", d.row.tid.c_str(), subSdk.empty() ? "-" : subSdk.c_str());
    }
    std::set<std::string> seenWarn;   // одинаковое предупреждение — один раз на весь план
    auto warnSig = [](const Text& t) {
        std::string s = t.key + "|" + t.fallback;
        for (const auto& a : t.args) s += "|" + a;
        return s;
    };
    size_t planned = 0, subsPlanned = 0;
    for (const uint64_t pid : targets) {
        const bool sub = pid != d.row.id;
        GameRow r = d.row;
        r.id = pid;
        r.tid = plat::paths::tidHex(pid);
        if (!sub && !needsCode) {
            // Снятие: в папке самой игры нашего нет — снимаются только папки подпрограмм.
            const bridge::ReceiptBrief rb = bridge::receiptBrief(r.tid);
            if (op == OpKind::Uninstall ? !rb.ours : !rb.swap) {
                agg.items.push_back(PlanItem{textOf("app/programs/plan_skip_main", {r.tid})});
                continue;
            }
        }
        plat::ExefsMount mount;
        bool open = false;
        if (!sub) {
            open = openExefs(d, mount);
        } else if (needsCode) {
            plat::ProgramNca nca;
            plat::ExefsReport rep;
            open = plat::findProgramNca(pid, nca) && mount.open(pid, nca, rep);
        }
        if (sub && needsCode && !open) {
            // Код программы не открылся — она «не проверена»: в её папку ничего не пишется.
            mount.close();
            agg.warnings.push_back(textOf("app/programs/not_checked", {r.tid}));
            MK_LOG("model: plan %s: program %s exefs not opened - skipped", d.row.tid.c_str(), r.tid.c_str());
            continue;
        }
        bridge::PlanOpts po;
        po.append = planned > 0;
        po.subprogram = sub;
        po.keepPlan = !(sub && op == OpKind::Install);
        const std::string mainSdk = (foreignMain && op == OpKind::Install) ? std::string() : sdkPath;
        PlanView v = bridge::makePlan(op, ctxFor(r, open), sub ? std::string() : modPath, sub ? subSdk : mainSdk,
                                      sub ? plat::zbicUnpackNeeded(d.zbicNeed) : d.zbicUnpack, debugBuild, po);
        mount.close();
        if (!v.ok) {
            bridge::clearPending();
            v.error = programText("app/programs/error_in", r.tid, v.error);
            return v;
        }
        const int index = sub ? indexOf(d, pid) : 0;
        agg.items.push_back(PlanItem{index >= 0 ? textOf("app/programs/plan_header", {r.tid, std::to_string(index)})
                                                : textOf("app/programs/plan_header_left", {r.tid})});
        for (auto& it : v.items) agg.items.push_back(std::move(it));
        for (auto& w : v.warnings) {
            if (!seenWarn.insert(warnSig(w)).second) continue;
            agg.warnings.push_back(sub ? programText("app/programs/warn_in", r.tid, w) : std::move(w));
        }
        ++planned;
        if (sub) ++subsPlanned;
    }
    if (planned == 0) {
        bridge::clearPending();
        agg.error = textOf("app/programs/nothing");
        return agg;
    }
    if (op == OpKind::Install && !modPath.empty() && subsPlanned > 0)
        agg.warnings.push_back(textOf("app/programs/mod_main_only"));
    if (op == OpKind::Install && foreignMain && subsPlanned > 0)
        agg.warnings.push_back(textOf(subSdk.empty() ? "app/programs/foreign_swap_no_sdk" : "app/programs/foreign_swap_chosen"));
    agg.ok = true;
    MK_LOG("model: plan %s op=%d programs=%zu", d.row.tid.c_str(), static_cast<int>(op), planned);
    return agg;
}

ApplyView Model::apply(const GameDetails& d, const std::function<void(size_t, size_t, const PlanItem&)>& progress) {
    plat::ScopedNoSleep noSleep;  // не уснуть посреди записи 80 МБ
    const std::vector<uint64_t> programs = bridge::pendingPrograms();
    if (programs.size() > 1 || (programs.size() == 1 && programs[0] != d.row.id))
        return applyPrograms(d, programs, progress);
    plat::ExefsMount mount;
    const bool open = openExefs(d, mount);
    bridge::SdkProbe swapped;
    ApplyView v = bridge::applyPending(ctxFor(d.row, open), progress, &swapped);
    mount.close();
    // Кэш проверки игры (game/<TID>.json) и список найденных sdk операцию переживают (29.11.2026): операция пишет
    // только в atmosphere/contents/<TID>, а в кэше игры — сторона игры (exefs по пути program NCA) и стороны sdk по
    // sha256; папки sdk операция не трогает. Раньше здесь кэш игры сбрасывался и sdk пересканировались — вход в ту
    // же игру после операции снова открывал exefs и читал всё (секунды). Квитанция и наше в папке игры — живьём.
    rememberSwap(d, swapped);
    return v;
}

ApplyView Model::applyPrograms(const GameDetails& d, const std::vector<uint64_t>& programs,
                               const std::function<void(size_t, size_t, const PlanItem&)>& progress) {
    // По одной программе: открыть её exefs → (план подпрограммы — заново) → запись → закрыть. Ошибка — стоп: записанное
    // в предыдущие программы остаётся (страница покажет «установлено частично»).
    ApplyView all;
    all.logPath = plat::log::currentPath();
    all.ok = true;
    const size_t n = programs.size();
    for (const uint64_t pid : programs)
        if (mk::program::application_base(pid) != mk::program::application_base(d.row.id)) {
            // Набор планов не от этой игры (не должно быть) — ничего не пишем.
            bridge::clearPending();
            all.ok = false;
            all.error = textOf("app/error/no_pending_plan");
            MK_LOG("model: apply %s: pending program %016llX is not of this game", d.row.tid.c_str(),
                   static_cast<unsigned long long>(pid));
            return all;
        }
    for (size_t k = 0; k < n; ++k) {
        const uint64_t pid = programs[k];
        const bool sub = pid != d.row.id;
        GameRow r = d.row;
        r.id = pid;
        r.tid = plat::paths::tidHex(pid);
        plat::ExefsMount mount;
        bool open = false;
        if (!sub) {
            open = openExefs(d, mount);
        } else if (bridge::pendingNeedsExefs(pid)) {
            // Код подпрограммы нужен только плану, который строится заново (установка); снятию и подмене — нет.
            plat::ProgramNca nca;
            plat::ExefsReport rep;
            open = plat::findProgramNca(pid, nca) && mount.open(pid, nca, rep);
        }
        auto step = [&](size_t i, size_t t, const PlanItem& it) {
            if (progress) progress(k * t + i, n * t, it);
        };
        bridge::SdkProbe swapped;
        ApplyView v = bridge::applyPending(ctxFor(r, open), step, &swapped);
        mount.close();
        all.done.push_back(textOf("app/programs/apply_header", {r.tid}));
        for (auto& t : v.done) all.done.push_back(std::move(t));
        for (auto& t : v.skipped) all.skipped.push_back(sub ? programText("app/programs/warn_in", r.tid, t) : std::move(t));
        for (auto& t : v.problems)
            all.problems.push_back(sub ? programText("app/programs/warn_in", r.tid, t) : std::move(t));
        if (!sub) {
            all.receiptPath = v.receiptPath;
            if (v.ok) rememberSwap(d, swapped);
        }
        if (!v.ok) {
            all.ok = false;
            all.error = programText("app/programs/error_in", r.tid, v.error);
            bridge::clearPending();   // остальные программы не пишутся
            MK_LOG("model: apply %s: program %s failed - stop", d.row.tid.c_str(), r.tid.c_str());
            break;
        }
    }
    MK_LOG("model: apply %s programs=%zu ok=%d", d.row.tid.c_str(), n, all.ok);
    return all;
}

size_t Model::resetCache() {
    mk::Env e = env();
    size_t n = 0;
    {
        std::lock_guard<std::mutex> lock(g_gamesMtx);
        n = C::remove_cache_files(e, plat::paths::kCacheDir, nullptr, true);
        g_games = C::GamesCache{};
        g_gamesLoaded = true;   // файлов больше нет — пустой кэш, следующий список заполнит его заново
        g_liveCheckOnce.clear();
    }
    bridge::clearMemoryCache();
    {
        std::lock_guard<std::mutex> lock(sdkMtx_);
        sdkScanned_ = false;
    }
    MK_LOG("model: cache reset, %zu files removed", n);
    return n;
}

bool Model::writeConsolePassport(size_t gameCount) {
    const size_t sdkCount = sdkList(false).size();
    return plat::writePassport(plat::passportText(console(), sdkCount, gameCount));
}

LogsView Model::collectLogs(const GameDetails& d) {
    // Паспорт приложения — запасной: модуль кладёт свой (atmosphere/contents/<TID>/nxredirect-passport.txt).
    const std::string passport = plat::passportText(console(), sdkList(false).size(), 0);
    // Журнал чтения кода игры (шаги exefs с кодами) — отдельным файлом; ключей в нём нет.
    // Страница из кэша — только журнал этой программы: запасной «журнал последней попытки» был бы чужой игры.
    std::string journal = plat::exefsJournalFor(d.programId ? d.programId : d.row.id, d.checkFromCache);
    // Выбор программы (id_offset, сверка program id) — первой строкой, если exefs не открывалась (отказ сверки,
    // program NCA не найдена): иначе он уже в журнале попытки (platform/exefs jBegin).
    // Страница показана из кэша проверки игры — exefs в этот раз не открывалась, шагов чтения нет.
    // Проверка — ДО записки выбора: та есть у каждой игры после списка, и пояснение про кэш иначе не выводилось
    // бы никогда (замечание независимой проверки 29.11.2026).
    if (journal.empty() && d.checkFromCache)
        journal = "exefs was not opened this time: the game check was shown from the cache (" +
                  plat::paths::kGameCheckCacheDir + d.row.tid + ".json); via=" + plat::exefsViaName(d.exefs.via) + "\n";
    const std::string select = plat::programSelectNote(d.row.id);
    if (!select.empty() && journal.find(select) == std::string::npos) journal = select + "\n" + journal;
    // Другие программы игры: их выбор и шаги чтения (страница их читала для прогноза или план — для записи).
    for (const auto& l : d.programs) {
        if (l.id == d.row.id) continue;
        std::string part = plat::exefsJournalFor(l.id, true);
        const std::string sel = plat::programSelectNote(l.id);
        if (!sel.empty() && part.find(sel) == std::string::npos) part = sel + "\n" + part;
        if (part.empty()) part = "not read this time\n";
        journal += "\n--- program " + l.tid + " (index " + std::to_string(l.index) + ")\n" + part;
    }
    std::vector<std::pair<std::string, std::string>> texts;
    texts.emplace_back("exefs-read.txt", journal);
    // Проверка sdk со страницы игры, со списком «не восполнит» (раньше — только в выключенный журнал приложения).
    texts.emplace_back("sdk-check.txt", sdkCheckText(d.fixes));
    std::vector<std::string> others;   // другие программы игры — их отчёты и квитанции в ту же сборку
    for (const auto& l : d.programs)
        if (l.id != d.row.id) others.push_back(l.tid);
    LogsView v = bridge::collectLogs(ctxFor(d.row, false), d.row.name, passport, true, texts, others);
    MK_LOG("model: logs %s ok=%d files=%zu zip=%s", d.row.tid.c_str(), v.ok, v.files, v.zip.c_str());
    return v;
}

HarvestView Model::findSdkInGames(const std::function<void(size_t, size_t, const std::string&)>& progress,
                                  const std::atomic<bool>* cancel) {
    const plat::HarvestScan scan = plat::scanInstalledGamesSdk(progress, cancel);
    std::vector<std::pair<std::string, std::string>> present;
    {
        std::lock_guard<std::mutex> lock(sdkMtx_);
        if (!sdkScanned_) scanSdkLocked();
        for (const auto& f : sdk_) present.emplace_back(f.sha256Hex, f.moduleIdHex);
    }
    const plat::ConsoleInfo ci = console();
    std::optional<mk::Ver3> fw;
    if (ci.firmware.valid) fw = mk::Ver3{ci.firmware.major, ci.firmware.minor, ci.firmware.micro};
    mk::Env env{plat::posixFs(), plat::nxHash(), plat::nxClock()};
    HarvestView v = harvestView(mk::harvest::select_candidates(scan.games, fw, present),
                                [&env](const mk::harvest::Candidate& c) {
                                    try {
                                        return mk::harvest::save_target(env, plat::paths::kSdkDirOwn, c);
                                    } catch (const mk::Error&) {
                                        return mk::harvest::SaveTarget{};
                                    }
                                });
    if (ci.firmware.valid) v.firmware = ci.firmwareDisplay;
    v.total = scan.total;
    v.checked = scan.checked;
    v.fromCache = scan.fromCache;
    v.failed = scan.failed;
    v.cancelled = scan.cancelled;
    if (scan.total == 0) {
        v.ok = false;
        v.error = textOf("sdkscan/err/no_games");
    }
    {
        std::lock_guard<std::mutex> lock(harvestMtx_);
        harvest_ = v.lines;
    }
    MK_LOG("model: sdk from games: %zu lines, checked %zu/%zu", v.lines.size(), v.checked, v.total);
    return v;
}

HarvestSaveView Model::saveSdkFromGames(size_t index) {
    HarvestLine line;
    {
        std::lock_guard<std::mutex> lock(harvestMtx_);
        if (index >= harvest_.size()) {
            HarvestSaveView v;
            v.error = textOf("sdkscan/err/no_exefs");
            return v;
        }
        line = harvest_[index];
    }
    const mk::harvest::Candidate c = candidateOf(line);
    const mk::harvest::SaveResult r = plat::saveHarvested(c);
    // Источником могла стать не первая игра строки (первая не открылась) — подпись по фактической папке.
    mk::harvest::Candidate shown = c;
    if (r.ok) {
        mk::Env env{plat::posixFs(), plat::nxHash(), plat::nxClock()};
        if (const auto src = mk::harvest::read_source(env, r.target.sdk_path, c.sha256)) {
            shown.games.front().name = src->game;
            shown.games.front().version = src->game_version;
        }
    }
    {
        std::lock_guard<std::mutex> lock(sdkMtx_);
        sdkScanned_ = false;   // новая sdk в папке — пересканировать при следующем показе
    }
    return harvestSaveView(r, shown);
}

// ---------------- ярлык на домашнем экране (Р-43) ----------------

namespace {
ForwarderResult forwarderResultOf(const plat::forwarder::Outcome& o) {
    ForwarderResult r;
    r.ok = o.ok;
    r.code = o.code;
    if (o.rc) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "0x%X", o.rc);
        r.rc = buf;
    }
    return r;
}
}  // namespace

ForwarderView Model::forwarderStatus() {
    const plat::forwarder::Status s = plat::forwarder::status();
    ForwarderView v;
    v.known = servicesOk_;
    v.installed = s.installed;
    v.runningFromIt = s.runningFromIt;
    v.nroPresent = s.nroPresent;
    v.tid = plat::paths::tidHex(s.tid);
    return v;
}

ForwarderResult Model::createForwarder() { return forwarderResultOf(plat::forwarder::install()); }

ForwarderResult Model::removeForwarder() { return forwarderResultOf(plat::forwarder::remove()); }

}  // namespace mk::app
