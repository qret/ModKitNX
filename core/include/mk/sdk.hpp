// sdk: опознание nnSdk по содержимому, поиск в двух местах без повторов, профиль игры,
// прогноз автоисправления и детектор заглушек (порт nxredirect/scripts/stubdiff.py), оценка статуса sdk игры,
// план подмены sdk игры (exefs/sdk) и её снятия.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "mk/core.hpp"
#include "mk/nso.hpp"
#include "mk/plan.hpp"

#include <nlohmann/json.hpp>
#include <functional>
#include <map>
#include <optional>
#include <set>

namespace mk {

using Ver3 = std::array<int, 3>;

// ------------------------------------------------------------ каталог автоисправления
// Тот же X-макрос NXR_FIX(...), что компилируется в модуль: core/src/nxr_autofix_catalog.h
// (копия nxredirect/src/nxr_autofix_catalog.h, сверяется с оригиналом хост-тестом).
struct AutofixFix {
    std::string id, symbol, kind /*MISSING|STUB*/, scope /*ANY|NO_VULKAN*/, history, own;
};
const std::vector<AutofixFix>& autofix_catalog();

// ------------------------------------------------------------ опознание
struct SdkFile {
    std::string path, label;            // label — "modkit" | "dbi" | "game" | любая подпись места
    bool nnsdk = false;                 // NSO0 + module_name == "nnSdk"
    std::string module_name;
    std::optional<Ver3> version;        // SDK MW
    std::string module_id, sha256;      // hex
    uint64_t size = 0;
};
// nullopt — не NSO или не разбирается.
std::optional<SdkFile> identify_sdk(Env& env, const std::string& path, const std::string& label);

struct SdkEntry {
    SdkFile file;                                    // первое найденное (порядок мест сохраняется)
    std::vector<std::pair<std::string, std::string>> sources;   // (label, path) — все места
    bool same_version_other_id = false;              // такая же версия MW при другом ModuleId
};
// Обход мест по порядку (подпапки до max_depth уровней), только nnSdk, повторы — по ModuleId и sha256.
// rejected — отбракованные NSO (не nnSdk: OpenGL, movie…; module_name заполнено) для «Подробностей».
// Место поиска — именованные поля, не std::pair: перепутанный порядок (метка, папка) в платформе молча давал
// «sdk не найдены» на консоли.
struct SdkRoot {
    std::string dir;     // папка, например sdmc:/switch/ModKitNX/sdk/
    std::string label;   // метка места (modkit, dbi) — попадает в SdkEntry::sources
};
std::vector<SdkEntry> scan_sdk(Env& env, const std::vector<SdkRoot>& roots, int max_depth = 2,
                               std::vector<SdkFile>* rejected = nullptr);
// То же, но опознание файла — своей функцией (кэш отпечатков mk::cache::scan_sdk_cached: совпал отпечаток — без
// чтения файла целиком). identify(path, label) — как identify_sdk.
using SdkIdentifyFn = std::function<std::optional<SdkFile>(const std::string& path, const std::string& label)>;
std::vector<SdkEntry> scan_sdk_with(Env& env, const std::vector<SdkRoot>& roots, const SdkIdentifyFn& identify,
                                    int max_depth = 2, std::vector<SdkFile>* rejected = nullptr);

// ------------------------------------------------------------ stubdiff
bool is_return_const_stub(uint32_t i0, uint32_t i1);
// Профиль: модули, графика, версия родной sdk, ZBIC, cnmt.
nlohmann::ordered_json sdk_profile(Env& env, const std::string& exefs, const std::string* cnmt);
// Прогноз: что выберет модуль на консоли с этой sdk (own/proxy и почему).
nlohmann::ordered_json sdk_forecast(Env& env, const std::string& console_sdk, const std::string& exefs);
// Импорт игры: модули, которые его импортируют (порядок main, subsdk0…); weak — слабый во всех этих модулях
// (rtld оставит на его месте ноль, а игра со слабой ссылкой обычно сама проверяет, есть ли функция).
struct GameImport {
    bool weak = true;
    std::vector<std::string> importers;
};
// Пробел sdk: нужная игре функция, которой в sdk нет (MISSING) или там заглушка «вернуть константу», а в своей
// sdk игры — настоящая (STUB).
struct SdkGap {
    std::string symbol, kind;             // kind: MISSING | STUB
    bool weak = false;
    // Зовёт rtld игры при запуске без проверки на ноль (список — rtld_calls_unchecked: nn::init::Start): без символа
    // игра не запустится (TotK на sdk 9.3.1: PC = 0 в rtld). Слабость — как в импорте.
    bool at_start = false;
    std::vector<std::string> importers;
    const AutofixFix* fix = nullptr;      // запись каталога; nullptr — модуль эту функцию восполнять не умеет
};
// Чистая функция пробелов (без ввода-вывода). imports — импорты модулей игры; game_exports — экспорты модулей игры
// (закрывают импорт, sdk для него не нужна); old_sdk и own_sdk — символ -> тело — заглушка, для проверяемой sdk и
// своей sdk игры (достаточно нужных игре символов). Символ, которого нет и в своей sdk игры, пропускается (его даёт
// не sdk). Порядок — по имени символа. Ей пользуются и sdk_detect, и экран игры.
// Импорты rtld, которые он зовёт без проверки на ноль (одно место списка, «почему» — в sdk.cpp).
const std::set<std::string>& rtld_calls_unchecked();
std::vector<SdkGap> sdk_gaps(const std::map<std::string, GameImport>& imports, const std::set<std::string>& game_exports,
                             const std::map<std::string, bool>& old_sdk, const std::map<std::string, bool>& own_sdk);

// Прогноз по частям — для экрана «Что исправит модуль» (то же правило decide, что у sdk_forecast).
// Сторона игры читается один раз, сторона sdk — для каждой sdk-кандидата; сам прогноз — без ввода-вывода,
// поэтому его можно считать и по готовым спискам символов (предпросмотр на ПК без файлов игр).
struct ForecastGame {
    std::optional<Ver3> version;          // наибольшая SDK MW среди main/subsdk*
    bool vulkan = false;                  // какой-то модуль игры определяет vkCreateInstance
    std::string vulkan_module;            // первый такой (main/subsdkN)
    bool opengl = false;                  // какой-то модуль определяет eglCreateWindowSurface
    // символ каталога -> модули игры, которые его импортируют (только символы каталога)
    std::map<std::string, std::vector<std::string>> imports;
    // Для пробелов sdk (sdk_gaps) — модули игры читаются один раз, здесь же:
    // все импорты main/subsdk* и rtld (импортёр «rtld»; слабость — как в импорте)
    std::map<std::string, GameImport> all_imports;
    std::set<std::string> module_exports;            // экспорты модулей игры, которые игра же и импортирует
    std::vector<std::string> modules;                // прочитанные модули игры (main, subsdk0…)
    std::vector<std::string> gnu_hash_modules;       // из них с DT_GNU_HASH в .dynamic (для поиска nn::ro)
    bool own_sdk_ok = false;                         // своя sdk игры (exefs/sdk) прочитана
    std::string own_sdk_error;                       // код ошибки, если не прочитана (нет файла — SDK_ABSENT)
    std::map<std::string, bool> own_sdk;             // нужный игре символ, определённый своей sdk -> заглушка
};
struct ForecastSdk {
    std::optional<std::string> name;      // module_name
    bool known = false;                   // name == "nnSdk"
    std::optional<Ver3> version;
    std::map<std::string, bool> exports;  // все экспорты sdk -> тело — заглушка «вернуть константу»
    std::string ro_lookup;                // поиск символов nn::ro (ro_lookup_kind); пусто — не считался
};
struct FixForecast {
    AutofixFix fix;
    std::string choice, why;              // как sdk_forecast: own|proxy и причина (SdkMissing, StubOlderSdk…)
    bool sdk_has = false, sdk_stub = false;
    std::vector<std::string> importers;   // пусто — игра символ не импортирует, модулю тут делать нечего
};
struct ModuleForecast {
    bool swapped = false;                 // sdk старше библиотек игры
    std::vector<FixForecast> fixes;       // порядок каталога
};
// ------------------------------------------------------------ поиск символов nn::ro (прогноз ApplyRoFix модуля)
// Модуль (nxredirect: ApplyRoFix, nxr_rofix.hpp) подменяет внутреннюю функцию поиска символа в модуле F, когда она
// «старая» — знает только DT_HASH; ставит всегда, когда F старая (DT_GNU_HASH может принести и модуль, подгруженный
// позже). Здесь — тот же образец своим кодом (модуль GPL-2.0, приложение GPL-3.0-or-later):
//   F — цель первого `bl` в коде экспорта nn::ro::LookupModuleSymbol, если до него было `ldr x0, [x1]`, а прямо перед
//       ним — `mov x1, x2` (смотрим 16 слов); иначе 0;
//   F старая — в первых 12 словах `ldr x?, [x0, #80]` раньше, чем `ldrb w?, [x0, #195]` (флаг GNU в 20.x).
inline constexpr const char* kRoLookupModuleSymbol = "_ZN2nn2ro18LookupModuleSymbolEPmPKNS0_6ModuleEPKc";
inline constexpr int64_t kDtGnuHash = 0x6ffffef5;
uint64_t ro_internal_lookup(const uint32_t* code, size_t words, uint64_t addr);
bool ro_lookup_sysv_only(const uint32_t* code, size_t words);
// "absent" — экспорта LookupModuleSymbol нет; "unknown" — образец не совпал; "sysv_only" — F знает только DT_HASH;
// "gnu" — F проверяет флаг DT_GNU_HASH (obj+195, как 20.x); "other" — F другого вида (не старая и без флага: так у
// 7.x…16.x). В обоих последних случаях модуль поиск не трогает.
std::string ro_lookup_kind(const NsoImage& sdk);
struct RoFixForecast {
    // "" — не считался; "replace_gnu" — F старая, у модулей игры DT_GNU_HASH (без подмены — падение, Biped 2,
    // Shrek 2); "replace" — F старая, у модулей игры только DT_HASH (модуль всё равно подменит);
    // "not_needed" — sdk знает DT_GNU_HASH; "not_old" — F не старого вида (модуль не трогает); "no_ro" — в sdk нет
    // nn::ro; "unknown" — код LookupModuleSymbol не узнан, модуль не трогает.
    std::string verdict;
    std::vector<std::string> gnu_modules;
    int modules = 0;
};
RoFixForecast forecast_ro_fix(const ForecastGame& game, const ForecastSdk& sdk);

// own_side — не nullptr: сюда же сторона своей sdk игры (как forecast_sdk) из того же прочитанного образа exefs/sdk
// (своя sdk игры читается один раз, а не трижды); не прочиталась — own_side не трогается.
ForecastGame forecast_game(Env& env, const std::string& exefs, ForecastSdk* own_side = nullptr);
// Игра из нескольких программ, которая запускает свои программы (The Long Dark: …C000 → …C002): прогноз по
// объединению — в into добавляется сторона другой программы (её exefs прочитан forecast_game). Модули и
// импортёры другой программы — с меткой («main» → «main@<label>»), чтобы было видно, чей импорт. Версия — наибольшая;
// vulkan/opengl — любая; импорты — объединение (сильный хоть у одной — сильный); экспорт модуля закрывает импорт
// только в своей программе (каждая — свой процесс): символ в module_exports, только если каждая программа, которая
// его импортирует, сама его и даёт; своя sdk у программ общая: own_sdk объединяется, own_sdk_ok сбрасывает только сбой
// чтения sdk другой программы (у неё sdk нет вовсе — SDK_ABSENT — пробелы считаются по sdk основной).
void merge_forecast_game(ForecastGame& into, const ForecastGame& other, const std::string& label);
ForecastSdk forecast_sdk(Env& env, const std::string& sdk_path);
ForecastSdk forecast_sdk_of(const NsoImage& sdk);   // то же по уже прочитанному образу
ModuleForecast forecast_fixes(const ForecastGame& game, const ForecastSdk& sdk);
// Детектор: импорты игры, которых нет / заглушки в старой sdk.
nlohmann::ordered_json sdk_detect(Env& env, const std::string& old_sdk, const std::string& new_sdk,
                                  const std::string& exefs);
std::string hos_version_text(uint32_t v);           // ((v>>26)&0x3F).((v>>20)&0x3F).((v>>16)&0xF)
nlohmann::ordered_json read_cnmt(const Bytes& data, bool xml_hint);

// ------------------------------------------------------------ статус sdk игры
// Таблица «прошивка -> подходящая sdk» (одно место; источник у каждой строки).
struct FwSdkRow { int hos_major; Ver3 sdk; const char* source; };
const std::vector<FwSdkRow>& fw_sdk_table();

struct SdkStatusInput {
    std::optional<Ver3> game_sdk_nca;       // sdk_addon_version из NCA (major.minor.micro)
    std::optional<Ver3> game_sdk_exefs;     // SDK MW библиотеки sdk игры
    std::optional<Ver3> firmware;           // HOS консоли
    bool swapped_present = false;           // есть atmosphere/contents/<TID>/exefs/sdk
    std::optional<Ver3> swapped_version;    // его SDK MW
    std::vector<Ver3> available;            // найденные sdk (scan_sdk)
};
struct SdkStatus {
    std::string verdict;    // "not_needed" | "needed" | "swapped_ok" | "swapped_mismatch" | "unknown"
    std::string text_key;   // i18n-ключ "core/sdk/<...>"
    std::optional<Ver3> game_sdk, recommended, fw_max_sdk;
    std::string recommended_source;   // источник строки таблицы
};
SdkStatus evaluate_sdk_status(const SdkStatusInput& in);

// План подмены: выбранный файл -> <dest>/atmosphere/contents/<TID>/exefs/sdk + квитанция (sdk_swap).
Plan plan_swap_sdk(Env& env, const std::string& dest, const std::string& tid, const SdkFile& sdk,
                   const std::string& installed_by = "console");
// Снять подмену: exefs/sdk -> .removed-<stamp>, только если в квитанции записан sdk_swap
// и sha256 файла совпадает; квитанция дописывается.
Plan plan_unswap_sdk(Env& env, const std::string& dest, const std::string& tid);

}  // namespace mk
