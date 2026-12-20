// SPDX-License-Identifier: GPL-3.0-or-later
// ModKitNX — нужно ли снимать сжатие ZBIC. ПРАВИЛО — ОДНО МЕСТО, в ядре: mk::zbic_need (core/include/mk/zbic.hpp):
//   Atmosphère ≥ 1.12.0 → не нужно; Atmosphère < 1.12.0 или не известна → нужно, делается по умолчанию. Прошивка не
//   участвует: игру загружает loader Atmosphère. Вопроса пользователю нет — версию консоль знает сама (spl
//   ExosphereApiVersion). Здесь — только перевод ответа ядра для экрана.
#pragma once

#include "platform/version.hpp"

namespace mk::plat {

enum class ZbicNeed {
    NotNeededAms112,  // Atmosphère ≥ 1.12.0
    Needed,           // Atmosphère < 1.12.0
    NeededAmsUnknown  // версия Atmosphère не прочитана
};

ZbicNeed zbicPolicy(bool amsKnown, const Version3& atmosphere);
inline bool zbicUnpackNeeded(ZbicNeed n) { return n == ZbicNeed::Needed || n == ZbicNeed::NeededAmsUnknown; }

}  // namespace mk::plat
