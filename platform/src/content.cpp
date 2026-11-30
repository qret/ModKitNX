// SPDX-License-Identifier: GPL-3.0-or-later
// Based on TorrentShopNX by Langegen (GPL-3.0): source/ui/LibraryView.cpp (getInstalledTitleMetadata),
// source/installer/ncz_parser.cpp (deriveNcaHeaderKey, decryptNcaHeader), source/utils/switch_utils.cpp
// (queryInstalledGame)
//
// Переделано: ищем ещё и на картридже; запоминаем путь контента и required_system_version; ключ заголовка
// выводится один раз и держится в памяти; из заголовка берём также program id, тип контента, поколение ключа и
// наличие rights id.
#include "platform/content.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <map>
#include <mk/program.hpp>

#include "platform/log.hpp"
#include "platform/service_lock.hpp"

namespace mk::plat {

namespace {

constexpr uint32_t kNca3Magic = 0x3341434E;  // "NCA3"
constexpr size_t kHeaderSize = 0xC00;

// header_kek_source и header_key_source — общеизвестные источники (как в Awoo, nxdumptool, TorrentShopNX).
// Это не ключ: сам ключ из них выводит spl внутри консоли и наружу не отдаёт.
constexpr uint8_t kHeaderKekSource[0x10] = {
    0x1F, 0x12, 0x91, 0x3A, 0x4A, 0xCB, 0xF0, 0x0D, 0x4C, 0xDE, 0x3A, 0xF6, 0xD5, 0x23, 0x88, 0x2A};
constexpr uint8_t kHeaderKeySource[0x20] = {
    0x5A, 0x3E, 0xD8, 0x4F, 0xDE, 0xC0, 0xD8, 0x26, 0x31, 0xF7, 0xE2, 0x5D, 0x19, 0x7B, 0xF5, 0xD0,
    0x1C, 0x9B, 0x7B, 0xFA, 0xF6, 0x28, 0x18, 0x3D, 0x71, 0xF6, 0x4D, 0x73, 0xF1, 0x50, 0xB9, 0xD2};

struct HeaderKeyCache {
    bool tried = false;
    bool ok = false;
    uint32_t rc = 0;
    std::array<uint8_t, 0x20> key{};
};
HeaderKeyCache g_key;  // под serviceMutex()

bool headerKey(const uint8_t*& outKey, uint32_t& outRc) {
    ServiceLock lock(serviceMutex());
    if (!g_key.tried) {
        g_key.tried = true;
        Result rc = splCryptoInitialize();
        if (R_SUCCEEDED(rc)) {
            uint8_t sealedKek[0x10] = {};
            rc = splCryptoGenerateAesKek(kHeaderKekSource, 0, 0, sealedKek);
            if (R_SUCCEEDED(rc)) rc = splCryptoGenerateAesKey(sealedKek, kHeaderKeySource, g_key.key.data());
            if (R_SUCCEEDED(rc)) {
                rc = splCryptoGenerateAesKey(sealedKek, kHeaderKeySource + 0x10, g_key.key.data() + 0x10);
            }
            std::memset(sealedKek, 0, sizeof(sealedKek));
            splCryptoExit();
        }
        g_key.ok = R_SUCCEEDED(rc);
        g_key.rc = rc;
        if (!g_key.ok) g_key.key.fill(0);
        MK_LOG("content: NCA header key via spl: %s (rc=0x%X)", g_key.ok ? "ok" : "FAILED", rc);  // сам ключ — нет
    }
    outKey = g_key.ok ? g_key.key.data() : nullptr;
    outRc = g_key.rc;
    return g_key.ok;
}

bool latestKey(NcmContentMetaDatabase* db, uint64_t id, NcmContentMetaKey& key) {
    return R_SUCCEEDED(ncmContentMetaDatabaseGetLatestContentMetaKey(db, &key, id));
}

constexpr NcmStorageId kStorages[] = {NcmStorageId_SdCard, NcmStorageId_BuiltInUser, NcmStorageId_GameCard};

}  // namespace

std::string contentKeyOf(const ProgramNca& nca) {
    char buf[64];
    std::string id;
    for (int i = 0; i < 0x10; ++i) {
        std::snprintf(buf, sizeof(buf), "%02x", nca.contentId.c[i]);
        id += buf;
    }
    std::snprintf(buf, sizeof(buf), ":%s:%u", nca.fromPatch ? "patch" : "base",
                  nca.fromPatch ? nca.patchVersion : nca.baseVersion);
    return id + buf;
}

std::string hosVersionText(uint32_t v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%u.%u.%u", (v >> 26) & 0x3F, (v >> 20) & 0x3F, (v >> 16) & 0xF);
    return buf;
}

namespace {

// program id из заголовка по content id — чтобы список игр не читал заголовок при каждом проходе (под serviceMutex).
std::map<std::string, uint64_t> g_headerProgramId;
// Последняя строка выбора программы по appId — для exefs-read.txt (под serviceMutex).
std::map<uint64_t, std::string> g_selectNote;

std::string contentIdHex(const NcmContentId& cid) {
    char buf[3];
    std::string s;
    for (int i = 0; i < 0x10; ++i) {
        std::snprintf(buf, sizeof(buf), "%02x", cid.c[i]);
        s += buf;
    }
    return s;
}

// program id из заголовка NCA (кэш по content id). false — заголовок не прочитан.
bool headerProgramId(NcmStorageId storage, const NcmContentId& cid, uint64_t& pid) {
    const std::string k = contentIdHex(cid);
    auto it = g_headerProgramId.find(k);
    if (it != g_headerProgramId.end()) {
        pid = it->second;
        return true;
    }
    ProgramNca probe;
    probe.found = true;
    probe.storage = storage;
    probe.contentId = cid;
    NcaHeaderInfo hdr;
    if (!readProgramNcaHeader(probe, hdr)) return false;
    pid = hdr.programId;
    g_headerProgramId[k] = pid;
    return true;
}

// Записей Program в cnmt записи key (мультипрограммная игра — больше одной). -1 — не узнали.
int countPrograms(NcmStorageId storage, const NcmContentMetaKey& key) {
    NcmContentMetaDatabase db;
    if (R_FAILED(ncmOpenContentMetaDatabase(&db, storage))) return -1;
    int n = 0;
    NcmContentInfo infos[16];
    for (s32 start = 0;; start += 16) {
        s32 written = 0;
        if (R_FAILED(ncmContentMetaDatabaseListContentInfo(&db, &written, infos, 16, &key, start))) {
            n = -1;
            break;
        }
        for (s32 i = 0; i < written; ++i)
            if (infos[i].content_type == NcmContentType_Program) ++n;
        if (written < 16) break;
    }
    ncmContentMetaDatabaseClose(&db);
    return n;
}

}  // namespace

bool listProgramOffsets(uint64_t appId, std::vector<uint8_t>& out) {
    out.clear();
    const uint64_t baseId = mk::program::application_base(appId);
    const uint64_t patchId = mk::program::patch_id(appId);
    ServiceLock lock(serviceMutex());
    struct Hit {
        bool found = false;
        NcmStorageId storage = NcmStorageId_None;
        NcmContentMetaKey key{};
    };
    Hit patch, base;   // как в findProgramNca: последняя версия патча, иначе база
    for (NcmStorageId sid : kStorages) {
        NcmContentMetaDatabase db;
        if (R_FAILED(ncmOpenContentMetaDatabase(&db, sid))) continue;
        NcmContentMetaKey k{};
        if (latestKey(&db, patchId, k) && (!patch.found || k.version > patch.key.version)) patch = {true, sid, k};
        if (!base.found && latestKey(&db, baseId, k)) base = {true, sid, k};
        ncmContentMetaDatabaseClose(&db);
    }
    for (const Hit* h : {&patch, &base}) {
        if (!h->found) continue;
        NcmContentMetaDatabase db;
        if (R_FAILED(ncmOpenContentMetaDatabase(&db, h->storage))) continue;
        NcmContentInfo infos[16];
        bool ok = true;
        std::vector<uint8_t> v;
        for (s32 start = 0;; start += 16) {
            s32 written = 0;
            if (R_FAILED(ncmContentMetaDatabaseListContentInfo(&db, &written, infos, 16, &h->key, start))) {
                ok = false;
                break;
            }
            for (s32 i = 0; i < written; ++i)
                if (infos[i].content_type == NcmContentType_Program) v.push_back(infos[i].id_offset);
            if (written < 16) break;
        }
        ncmContentMetaDatabaseClose(&db);
        if (!ok || v.empty()) continue;
        std::sort(v.begin(), v.end());
        v.erase(std::unique(v.begin(), v.end()), v.end());
        out = std::move(v);
        MK_LOG("content: %016lX programs in %s v%u: %zu", appId, h == &patch ? "patch" : "base", h->key.version,
               out.size());
        return true;
    }
    return false;
}

std::string programSelectNote(uint64_t appId) {
    ServiceLock lock(serviceMutex());
    auto it = g_selectNote.find(appId);
    return it != g_selectNote.end() ? it->second : std::string();
}

bool findProgramNca(uint64_t appId, ProgramNca& out) {
    out = ProgramNca{};
    const uint64_t baseId = mk::program::application_base(appId);
    const uint64_t patchId = mk::program::patch_id(appId);  // [Г] id патча = id приложения + 0x800 (так же у TorrentShopNX)
    // Запускаемая программа — appId (индекс 0: program id = id приложения); её запись Program — по id_offset.
    const std::optional<uint8_t> idOffset = mk::program::id_offset_for(appId);
    const mk::program::Lookup first = mk::program::first_lookup(idOffset, hosversionAtLeast(5, 0, 0));

    ServiceLock lock(serviceMutex());

    struct Hit {
        bool found = false;
        NcmStorageId storage = NcmStorageId_None;
        NcmContentMetaKey key{};
    };
    Hit patch, base;
    for (NcmStorageId sid : kStorages) {
        NcmContentMetaDatabase db;
        if (R_FAILED(ncmOpenContentMetaDatabase(&db, sid))) continue;
        NcmContentMetaKey k{};
        if (latestKey(&db, patchId, k) && (!patch.found || k.version > patch.key.version)) {
            patch = {true, sid, k};
        }
        if (!base.found && latestKey(&db, baseId, k)) base = {true, sid, k};
        ncmContentMetaDatabaseClose(&db);
    }
    out.patchInstalled = patch.found;
    out.patchVersion = patch.found ? patch.key.version : 0;
    out.baseInstalled = base.found;
    out.baseVersion = base.found ? base.key.version : 0;

    // Патч приоритетнее базы: exefs патча полный, читается без базы.
    for (const Hit* h : {&patch, &base}) {
        if (!h->found) continue;
        NcmContentMetaDatabase db;
        if (R_FAILED(ncmOpenContentMetaDatabase(&db, h->storage))) continue;
        mk::program::SelectNote note;
        note.expected = appId;
        note.id_offset = idOffset;
        note.patch = (h == &patch);
        note.version = h->key.version;
        NcmContentId cid{};
        Result rc = 1;
        if (first == mk::program::Lookup::ByIdOffset) {
            rc = ncmContentMetaDatabaseGetContentIdByTypeAndIdOffset(&db, &cid, &h->key, NcmContentType_Program,
                                                                     *idOffset);
            note.used = mk::program::Lookup::ByIdOffset;
            if (R_FAILED(rc)) {
                // Запасной путь — прежний вызов по типу (ncm отдаёт Program с наименьшим id_offset); сверка ниже.
                MK_LOG("content: %016lX GetContentIdByTypeAndIdOffset(%u) rc=0x%X — fallback by type", appId,
                       static_cast<unsigned>(*idOffset), rc);
                note.rc_id_offset = rc;
                note.fell_back = true;
            }
        }
        if (first == mk::program::Lookup::ByType || R_FAILED(rc)) {
            rc = ncmContentMetaDatabaseGetContentIdByType(&db, &cid, &h->key, NcmContentType_Program);
            note.used = mk::program::Lookup::ByType;
        }
        u32 rsv = 0;
        const bool rsvOk = R_SUCCEEDED(ncmContentMetaDatabaseGetRequiredSystemVersion(&db, &rsv, &h->key));
        ncmContentMetaDatabaseClose(&db);
        if (R_FAILED(rc)) {
            MK_LOG("content: %016lX no Program content in meta %016lX v%u rc=0x%X", appId, h->key.id, h->key.version,
                   rc);
            continue;
        }

        // Контент обычно в том же хранилище, что и запись; на всякий случай — смотрим и другие.
        bool located = false;
        for (NcmStorageId sid : {h->storage, NcmStorageId_SdCard, NcmStorageId_BuiltInUser, NcmStorageId_GameCard}) {
            NcmContentStorage cs;
            if (R_FAILED(ncmOpenContentStorage(&cs, sid))) continue;
            bool has = false;
            if (R_SUCCEEDED(ncmContentStorageHas(&cs, &has, &cid)) && has) {
                char path[FS_MAX_PATH] = {};
                if (R_SUCCEEDED(ncmContentStorageGetPath(&cs, path, sizeof(path), &cid))) {
                    out.path = path;
                    out.storage = sid;
                    located = true;
                }
            }
            ncmContentStorageClose(&cs);
            if (located) break;
        }
        if (!located) continue;

        // Сверка program id из заголовка — только на запасном пути (по типу): по id_offset ncm отдал ровно ту запись,
        // и список игр не читает заголовок лишний раз. Другая программа мультипрограммной игры — не берём (ни патч,
        // ни базу: база при установленном патче — не то, что запускается); у однопрограммной — как до сверки.
        uint64_t hdrPid = 0;
        if (mk::program::header_check_needed(note.used)) {
            note.header_read = headerProgramId(out.storage, cid, hdrPid);
            note.header_program_id = hdrPid;
            if (mk::program::verify(appId, note.header_read, hdrPid) == mk::program::Verdict::Mismatch)
                note.program_count = countPrograms(h->storage, h->key);
        }
        note.decision = mk::program::decide(appId, note.used, note.header_read, hdrPid, note.program_count);
        out.selectNote = mk::program::note_text(note);
        g_selectNote[appId] = out.selectNote;
        MK_LOG("content: %016lX %s", appId, out.selectNote.c_str());
        out.programMismatch = note.decision.mismatch;
        out.mismatchProgramId = note.decision.mismatch ? hdrPid : 0;
        if (!note.decision.take) {
            out.path.clear();
            out.storage = NcmStorageId_None;
            return false;
        }

        out.found = true;
        out.fromPatch = (h == &patch);
        out.key = h->key;
        out.contentId = cid;
        out.rsvKnown = rsvOk;
        out.requiredSystemVersion = rsv;
        out.programId = note.decision.program_id;
        out.programChecked = (note.decision.verdict == mk::program::Verdict::Exact ||
                              note.decision.verdict == mk::program::Verdict::Match);
        MK_LOG("content: %016lX program NCA from %s v%u storage=%d rsv=%s", appId, out.fromPatch ? "patch" : "base",
               h->key.version, static_cast<int>(out.storage), rsvOk ? hosVersionText(rsv).c_str() : "?");
        return true;
    }
    MK_LOG("content: %016lX program NCA not found (base=%d patch=%d)", appId, base.found, patch.found);
    char buf[112];
    std::snprintf(buf, sizeof(buf), "select program=%016lX: program NCA not found (base=%d patch=%d)", appId,
                  base.found, patch.found);
    out.selectNote = buf;
    g_selectNote[appId] = out.selectNote;
    return false;
}

bool readProgramNcaHeaderDecrypted(const ProgramNca& nca, std::array<uint8_t, 0xC00>& dec, uint32_t& rcOut) {
    rcOut = 0;
    if (!nca.found) return false;

    const uint8_t* key = nullptr;
    uint32_t keyRc = 0;
    if (!headerKey(key, keyRc)) {
        rcOut = keyRc;
        return false;
    }

    std::array<uint8_t, kHeaderSize> raw{};
    {
        ServiceLock lock(serviceMutex());
        NcmContentStorage cs;
        Result rc = ncmOpenContentStorage(&cs, nca.storage);
        if (R_SUCCEEDED(rc)) {
            rc = ncmContentStorageReadContentIdFile(&cs, raw.data(), raw.size(), &nca.contentId, 0);
            ncmContentStorageClose(&cs);
        }
        if (R_FAILED(rc)) {
            rcOut = rc;
            MK_LOG("content: read NCA header rc=0x%X", rc);
            return false;
        }
    }

    Aes128XtsContext xts;
    aes128XtsContextCreate(&xts, key, key + 0x10, false);
    for (size_t off = 0; off < kHeaderSize; off += 0x200) {
        aes128XtsContextResetSector(&xts, off / 0x200, true);
        aes128XtsDecrypt(&xts, dec.data() + off, raw.data() + off, 0x200);
    }
    std::memset(&xts, 0, sizeof(xts));
    return true;
}

bool encryptNcaHeader(uint8_t* header, size_t size, uint32_t& rc) {
    const uint8_t* key = nullptr;
    if (size != kHeaderSize || !headerKey(key, rc)) return false;
    Aes128XtsContext xts;
    aes128XtsContextCreate(&xts, key, key + 0x10, true);
    for (size_t off = 0; off < kHeaderSize; off += 0x200) {
        aes128XtsContextResetSector(&xts, off / 0x200, true);
        aes128XtsEncrypt(&xts, header + off, header + off, 0x200);
    }
    std::memset(&xts, 0, sizeof(xts));
    rc = 0;
    return true;
}

bool readProgramNcaHeader(const ProgramNca& nca, NcaHeaderInfo& out) {
    out = NcaHeaderInfo{};
    std::array<uint8_t, kHeaderSize> dec{};
    if (!readProgramNcaHeaderDecrypted(nca, dec, out.rc)) return false;

    auto rd32 = [&](size_t o) {
        uint32_t v;
        std::memcpy(&v, dec.data() + o, 4);
        return v;
    };
    auto rd64 = [&](size_t o) {
        uint64_t v;
        std::memcpy(&v, dec.data() + o, 8);
        return v;
    };
    if (rd32(0x200) != kNca3Magic || rd64(0x208) < kHeaderSize) {
        MK_LOG("content: NCA header magic mismatch");
        out.rc = 1;
        return false;
    }
    out.contentType = dec[0x205];
    out.keyGeneration = dec[0x220] > dec[0x206] ? dec[0x220] : dec[0x206];
    out.programId = rd64(0x210);
    out.sdkAddonRaw = rd32(0x21C);
    out.sdkAddon = Version3::fromSdkAddon(out.sdkAddonRaw);
    for (size_t i = 0x230; i < 0x240; ++i) {
        if (dec[i] != 0) {
            out.hasRightsId = true;
            break;
        }
    }
    out.ok = true;
    MK_LOG("content: NCA header ok: program %016lX sdk %s type %u keygen %u rights=%d", out.programId,
           out.sdkAddon.toString().c_str(), out.contentType, out.keyGeneration, out.hasRightsId);
    return true;
}

}  // namespace mk::plat
