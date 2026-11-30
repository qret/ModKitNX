// SPDX-License-Identifier: GPL-3.0-or-later
// ModKitNX — экран игры. Сверху вниз, один вопрос за раз:
//   1. «Что есть» — версия, обновление, требуемая прошивка, ZBIC, установлено ли наше, как прочитан код игры;
//   2. «sdk» — что требует игра (NCA и своя sdk из exefs), что у неё сейчас на консоли, прошивка и Atmosphère,
//      вывод простыми словами и выбор sdk прямо под вопросом; кнопки «Подменить sdk» / «Убрать подмену»;
//   2а. «Что исправит модуль» — прогноз ядра для пары «код игры × sdk, которая будет у игры» (выбранная для
//      подмены, иначе текущая); меняется вместе с выбором sdk;
//   3. «Моды» — выбор мода прямо под вопросом;
//   4. «Установить» / «Удалить установленное».
#pragma once

#include <borealis.hpp>

#include <functional>
#include <vector>

#include "app_types.hpp"
#include "game_actions.hpp"
#include "ui/diag_activity.hpp"
#include "ui/common.hpp"

namespace mk::ui {

class GameActivity : public brls::Activity {
public:
    CONTENT_FROM_XML_RES("game_activity.xml");
    // onRowChanged(row, focus) — метки строки для списка: при открытии страницы (focus = false) и после операции
    // (focus = true: вернуть фокус списка на эту игру).
    using RowChanged = std::function<void(const mk::app::GameRow&, bool focus)>;
    GameActivity(const mk::app::GameRow& row, RowChanged onRowChanged);
    ~GameActivity() override;
    void onContentAvailable() override;

private:
    void reload();
    void build();
    // Очистить тело экрана, не удаляя вид с фокусом: фокус сначала переводится на опору anchor_ (она не удаляется).
    // Деструктор вида Borealis при удалении сфокусированного вида зовёт giveFocus(nullptr), а тот ничего не делает —
    // указатель фокуса оставался бы на удалённой кнопке (та же ловушка, что вылет после выбора языка).
    void clearBody();
    // Успешная операция: к списку игр на ту же игру. Перечитывается только её строка (Model::refreshRow: квитанция,
    // моды, подмена sdk — без exefs и скана sdk), список применяет её при возврате и ставит фокус на эту игру.
    void returnToList(bool removal);
    void buildHeader(brls::Box* body);
    void buildState(brls::Box* body);
    void buildPrograms(brls::Box* body);   // «Программы игры» — только у игры из нескольких программ
    void buildSdk(brls::Box* body);
    void buildFixes(brls::Box* body);
    void refreshFixes();
    void addGaps(const mk::app::FixForecastView& f);   // чего модуль не восполнит в выбранной sdk
    void buildMods(brls::Box* body);
    void buildActions(brls::Box* body);
    // Кнопки «Подменить sdk» / «Удалить подмену», «Установить» / «Удалить установленное» / «Переустановить»,
    // «Отчёт отладки», «Собрать логи» — по mk::app::decideGameActions; перестраиваются при выборе sdk, мода и флажка.
    void refreshActions();
    mk::app::GameActionsInput actionsInput() const;
    // Строки выбора sdk: видны и ловят фокус только когда выбор показан (decideGameActions) и — при свёрнутом
    // списке — только выбранная строка. Переключатель «Показать все sdk (N)» / «Свернуть список» — при sdk > 2.
    void applySdkRows();
    void startOperation(mk::app::OpKind op, bool withSdk = true);   // withSdk = false — без подмены sdk
    std::string selectedSdkPath() const;
    std::string selectedModPath() const;

    BRLS_BIND(brls::Box, body, "body");
    BRLS_BIND(brls::ScrollingFrame, scroll, "scroll");

    mk::app::GameRow row_;
    mk::app::GameDetails d_;
    std::vector<mk::app::SdkLine> sdk_;
    bool loaded_ = false;
    int sdkChoice_ = -1;   // -1 — «не подменять»
    int modChoice_ = -1;   // -1 — «без мода»
    bool debug_ = false;   // «Отладочная сборка»: ставить диагностический вариант модуля
    std::vector<ChoiceRow*> sdkRows_;     // [0] — «Не подменять», [i + 1] — sdk_[i]
    brls::Button* sdkToggle_ = nullptr;   // «Показать все sdk (N)» / «Свернуть список» (только при sdk > 2)
    bool sdkListOpen_ = false;            // список sdk развёрнут (по умолчанию свёрнут до выбранной строки)
    bool sdkChoiceShown_ = false;         // выбор sdk показан (последнее решение decideGameActions)
    std::vector<ChoiceRow*> modRows_;
    brls::Box* fixesBox_ = nullptr;
    brls::Box* sdkButtons_ = nullptr;   // «Подменить sdk» / «Удалить подмену» в блоке sdk
    brls::Box* sdkChoiceBox_ = nullptr;   // вопрос и выбор sdk (скрывается, когда подмена не нужна)
    brls::View* debugRow_ = nullptr;      // флажок «Отладочная сборка»
    brls::Box* actionsBox_ = nullptr;   // кнопки действий внизу страницы
    ReportsInfo reports_;               // отчёты этой игры на карте (findReports, в фоне)   // содержимое блока «Что исправит модуль» (перестраивается при выборе sdk)
    brls::View* firstFocus_ = nullptr;
    brls::Box* anchor_ = nullptr;   // невидимая фокусируемая опора — всегда первый ребёнок body
    RowChanged onRowChanged_;
    AliveToken alive_ = makeAlive();
};

}  // namespace mk::ui
