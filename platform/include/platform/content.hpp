// SPDX-License-Identifier: GPL-3.0-or-later
// Based on TorrentShopNX by Langegen (GPL-3.0): source/ui/LibraryView.cpp (getInstalledTitleMetadata),
// source/installer/ncz_parser.cpp (deriveNcaHeaderKey, decryptNcaHeader), source/installer/ncz_parser.h (NcaHeader)
//
// Program NCA установленной игры через ncm (патч приоритетнее базы), требуемая прошивка (ncm), заголовок NCA
// и sdk_addon_version @0x21C. Ключ заголовка выводится службой spl на самой консоли — prod.keys не нужен.
// Ключ живёт только в памяти процесса; в журнал/файлы/на экран не попадает.
#pragma once

#include <switch.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "platform/version.hpp"

namespace mk::plat {

struct ProgramNca {
    bool found = false;
    bool fromPatch = false;              // true — program NCA патча (обновления), иначе базы
    NcmStorageId storage = NcmStorageId_None;
    NcmContentMetaKey key{};             // ключ записи, из которой взят NCA
    NcmContentId contentId{};
    std::string path;                    // путь контента для fsOpenFileSystemWithId (@SdCardContent:/…)

    bool baseInstalled = false;
    uint32_t baseVersion = 0;
    bool patchInstalled = false;
    uint32_t patchVersion = 0;           // номер обновления (N << 16)

    bool rsvKnown = false;               // required_system_version из ncm, «как записано при установке»
    uint32_t requiredSystemVersion = 0;

    // Выбор программы (mk/program.hpp): программа appId (с домашнего экрана — индекс 0, program id = id приложения),
    // запись Program по её id_offset; на запасном пути (по типу) program id из заголовка NCA сверяется.
    uint64_t programId = 0;              // с каким program id открывать exefs (mk::program::Decision::program_id)
    bool programChecked = false;         // найдено по id_offset или program id из заголовка совпал
    bool programMismatch = false;        // program id из заголовка ≠ appId (мультипрограммная — found = false)
    uint64_t mismatchProgramId = 0;      // program id из заголовка той NCA
    std::string selectNote;              // строка журнала выбора (mk::program::note_text)
};

// Ищет program NCA программы appId: сначала патч (appId | 0x800 [Г]), потом база; хранилища SdCard → BuiltInUser →
// GameCard. Запись Program — по id_offset (ncm 5.0.0+; заголовок не читается). Отказ или старая прошивка —
// запасной вызов по типу со сверкой program id: другая программа мультипрограммной игры (в cnmt > 1 Program) не
// берётся; у однопрограммной — берётся, как раньше, с флагом programMismatch. Строка — в selectNote/programSelectNote.
bool findProgramNca(uint64_t appId, ProgramNca& out);

// Программы игры appId: id_offset всех записей Program в cnmt записи, из которой берётся код (патч приоритетнее
// базы, как findProgramNca), по возрастанию без повторов. Список ncm читается постранично. false — записи нет или
// ncm отказал (out пуст). У однопрограммной игры — {0}.
bool listProgramOffsets(uint64_t appId, std::vector<uint8_t>& out);

// Последняя строка выбора программы для appId (для exefs-read.txt); не искали — "".
std::string programSelectNote(uint64_t appId);

struct NcaHeaderInfo {
    bool ok = false;
    uint32_t rc = 0;              // код отказа чтения/ключа (0 — ок)
    uint64_t programId = 0;       // @0x210
    uint32_t sdkAddonRaw = 0;     // @0x21C
    Version3 sdkAddon;            // разобранная sdk_addon_version
    uint8_t contentType = 0;      // @0x205 (0 = Program)
    uint8_t keyGeneration = 0;    // max(@0x206, @0x220)
    bool hasRightsId = false;     // @0x230 не нули — титульный ключ из тикета
};

// Читает 0xC00 байт заголовка через ncm и расшифровывает (AES-128-XTS, «Nintendo-tweak», сектор 0x200).
bool readProgramNcaHeader(const ProgramNca& nca, NcaHeaderInfo& out);

// То же, но отдаёт весь расшифрованный заголовок (0xC00) — для чтения exefs из сырого NCA (platform/exefs_raw).
// rc — код отказа (spl или ncm), 0 при успехе. Заголовок не содержит ключей в открытом виде (key area зашифрована).
bool readProgramNcaHeaderDecrypted(const ProgramNca& nca, std::array<uint8_t, 0xC00>& dec, uint32_t& rc);

// Шифрование заголовка NCA (0xC00) на месте ключом заголовка консоли (spl), AES-128-XTS «Nintendo-tweak» —
// для форвардера (platform/forwarder). Ключ не покидает content.cpp. false — spl не дал ключа (rc — код).
bool encryptNcaHeader(uint8_t* header, size_t size, uint32_t& rc);

// Признак содержимого игры: hex(content id program NCA) + ":" + base|patch + ":" + номер версии записи ncm.
// Меняется с каждым обновлением, откатом и переустановкой. Ключ кэшей sdk-scan.json, games.json, game/<TID>.json.
std::string contentKeyOf(const ProgramNca& nca);

// Текст «22.5.0» для required_system_version (major<<26 | minor<<20 | micro<<16).
std::string hosVersionText(uint32_t v);

}  // namespace mk::plat
