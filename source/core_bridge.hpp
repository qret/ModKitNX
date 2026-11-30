// SPDX-License-Identifier: GPL-3.0-or-later
// ModKitNX — ЕДИНСТВЕННАЯ точка вызова операций ядра (core/include/mk/*.hpp) для экранов.
// Этот заголовок от ядра не зависит: экраны и модель видят только типы mk::app. Исключения mk::Error
// ловятся внутри и превращаются в коды/тексты ошибок.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "app_types.hpp"

namespace mk::bridge {

struct GameCtx {
    uint64_t titleId = 0;
    std::string tid;          // 16 hex заглавными
    std::string displayVersion;
    bool exefsOpen = false;   // exefs игры смонтирована как mkexefs:/
};

struct SdkProbe {
    bool isNso = false;
    bool isNnSdk = false;
    std::string moduleName;
    std::string mwVersion;    // «19.3.13» или ""
    std::string sha256;       // содержимое файла (hex)
};

// Опознание NSO по содержимому (подменённая sdk) — mk::identify_sdk.
bool identifySdk(const std::string& path, SdkProbe& out);

// Ключи кэша проверки игры sdmc:/switch/<APP>/cache/game/<TID>.json (mk::cache::GameCheck).
struct CheckKeys {
    std::string key;          // признак содержимого игры (plat::contentKeyOf); пусто — кэш не читается и не пишется
    std::string fw, ams;      // прошивка и Atmosphère — от них зависит, как открывается exefs
    bool useCache = true;     // false — мимо кэша (Y «Обновить»); свежий результат перезаписывает кэш
    // Записей Program у игры (ncm). Больше одной — проверка узнаёт и «игра запускает свои программы» (импорт
    // ExecuteProgram) и пишет это в кэш; запись кэша без этого поля тогда — промах. 1 — всё как раньше.
    size_t programCount = 1;
    // Другие программы игры (индекс > 0; только при programCount > 1). Игра запускает свои программы — прогноз
    // строится по объединению их кода с индексом 0: exefs каждой открывается по очереди (одна в памяти; устройство
    // mkexefs: одно — перед первой закрывается exefs индекса 0). Не открылась — «не проверено» (на странице), в кэш не
    // пишется. Пусто — прогноз только по индексу 0 (как раньше).
    struct Program {
        uint64_t id = 0;
        std::string tid;
        int index = 0;
        std::function<bool(plat::ExefsReport&)> open;
    };
    std::vector<Program> programs;
    std::function<void()> closeMain;      // закрыть exefs индекса 0
    std::function<void()> closeProgram;   // закрыть exefs программы после чтения
};

// Проверка игры для экрана (ТОЛЬКО показ; план и запись кэш не читают). Квитанция — живьём; ZBIC, своя sdk игры и
// импорты — из кэша или из exefs: openExefs монтирует её как mkexefs:/ только при промахе (закрывает вызывающий).
// «Что исправит модуль»: текущая sdk — подмена swapPath (sha256 swapSha) или, без подмены, своя sdk игры (из того
// же чтения, что импорты); кандидаты — найденные sdk (путь, sha256) по порядку SdkLine. Стороны sdk — по sha256
// (в кэше игры и в памяти). Ошибки и временные сбои в кэш не пишутся. Заполняет d: exefsOpened, exefs, coreOk,
// zbic, zbicFiles, sdk.exefsSdk, квитанцию, fixes, checkFromCache.
void checkGame(const GameCtx& g, const CheckKeys& k, const std::function<bool(plat::ExefsReport&)>& openExefs,
               const std::string& swapPath, const std::string& swapSha,
               const std::vector<std::pair<std::string, std::string>>& candidates, app::GameDetails& d);
// Кэш проверки игры ОПЕРАЦИЮ ПЕРЕЖИВАЕТ (29.11.2026): в нём только сторона игры — exefs, открытая по пути program
// NCA (Code FS или сырой NCA; LayeredFS из atmosphere/contents/<TID> её не подменяет): ZBIC игры, ModuleId, импорты,
// своя sdk, стороны sdk по sha256. Операция меняет только atmosphere/contents/<TID> (квитанция, exefs/sdk, subsdkN,
// main.npdm, несжатые файлы) — это читается живьём: квитанция, «ZBIC снят нами» (по ModuleId из кэша), подмена (по
// отпечатку файла и sha256).
// «Сбросить кэш»: стороны sdk в памяти моста.
void clearMemoryCache();

// Моды к игре: папки в sdmc:/switch/<APP>/mods/ (дерево мода опознаёт ядро) + то, что уже лежит в
// atmosphere/contents/<TID> (только для показа).
std::vector<app::ModLine> findMods(const GameCtx& g);

// Игра из нескольких программ (The Long Dark: …C000 запускает …C002): план — на каждую программу, g — её program id
// и папка atmosphere/contents/<program id>.
struct PlanOpts {
    bool append = false;       // добавить к набору планов (следующая программа); false — набор = этот план
    bool keepPlan = true;      // держать план до записи; false — запомнить входы и строки, при записи построить заново
                               // и сверить строки (план подпрограммы с несжатым ZBIC не держится в памяти)
    bool subprogram = false;   // подпрограмма (индекс 1…0xFF): program id в main.npdm обязан совпасть с папкой
                               // (FAIL), ZBIC — только если сжата она сама, строки «мод не задан» нет
};

// План операции (ничего не пишет). План запоминается внутри моста (набор планов по программам) и исполняется
// applyPending. unpackZbic — решение mk::zbic_need (у подпрограммы — правило, сжатие проверяется по её коду);
// debugBuild — диагностический вариант модуля из описи romfs.
app::PlanView makePlan(app::OpKind op, const GameCtx& g, const std::string& modPath, const std::string& sdkPath,
                       bool unpackZbic, bool debugBuild, const PlanOpts& po = {});
// Сбросить набор планов; program id в наборе — в порядке записи.
void clearPending();
std::vector<uint64_t> pendingPrograms();
// План программы будет строиться заново при записи (keepPlan = false) — нужна её смонтированная exefs.
bool pendingNeedsExefs(uint64_t programId);

using ProgressFn = std::function<void(size_t index, size_t total, const app::PlanItem& item)>;
// swapped (необязательно): запись прошла без замечаний и положила подмену sdk — какой файл лёг в exefs/sdk (опознан
// при плане; исполнитель сверяет, что лёг байт в байт). Модель кладёт это в кэш показа подмены (games.json), чтобы
// страница игры после операции не читала только что записанный файл целиком. Иначе swapped->isNso = false.
// Исполняет план программы g.titleId из набора (и убирает его оттуда); план подпрограммы сначала строится заново
// (exefs программы смонтирована) — строки разошлись с показанными — ошибка app/error/plan_changed, ничего не пишется.
app::ApplyView applyPending(const GameCtx& g, const ProgressFn& progress, SdkProbe* swapped = nullptr);

// «Собрать логи для отправки» (mk::logs): отчёты diag/gfx игры, последний отчёт Atmosphère о падении, паспорт,
// квитанция -> sdmc:/switch/<APP>/logs/<Игра> v<версия>/ и .zip рядом. write=false — только список (предпросмотр).
// appTexts — тексты приложения в сборку ({имя, текст}: журнал чтения exefs «exefs-read.txt»).
// programTids — другие программы игры (их отчёты, падения, паспорта модуля и квитанции — в ту же сборку).
app::LogsView collectLogs(const GameCtx& g, const std::string& gameName, const std::string& passportText, bool write,
                          const std::vector<std::pair<std::string, std::string>>& appTexts = {},
                          const std::vector<std::string>& programTids = {});

// Игра запускает свои программы: импорт ExecuteProgram в NSO смонтированной exefs (кроме sdk). Читает модули целиком.
bool exefsLaunchesPrograms();
// Папки подпрограмм игры g (atmosphere/contents/<база+1…база+0xFF>) с нашей квитанцией (game_tid = имя папки).
std::vector<std::string> ourSubprograms(const GameCtx& g);
// Квитанция в atmosphere/contents/<tid>: есть ли папка, наша ли (game_tid = tid), стоит ли модуль и наша подмена.
struct ReceiptBrief {
    bool dirExists = false, ours = false, module = false, swap = false;
};
ReceiptBrief receiptBrief(const std::string& tid);

}  // namespace mk::bridge
