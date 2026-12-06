# ModKitNX — хост-тесты ядра (ПК): библиотека core, core_cli, юнит-тесты.
# Зависимости — cmake/ModkitDeps.cmake: закреплённые архивы с SHA-256 (скачиваются в папку сборки) или уже лежащие
# в third_party/ / -DMODKIT_DEPS_DIR=<папка> (тогда без сети).
#   cmake -S tests/host -B build-host && cmake --build build-host -j && ctest --test-dir build-host
cmake_minimum_required(VERSION 3.16)
project(modkit_core_host C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

get_filename_component(REPO "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
include("${REPO}/cmake/ModkitDeps.cmake")
modkit_deps()
set(ZSTD "${MODKIT_ZSTD_LIB}")
set(LZ4 "${MODKIT_LZ4_LIB}")
set(JSON "${MODKIT_JSON_INCLUDE}")

# --- upstream zstd: только распаковка; entropy_common.c входит в core/src/zstd_bic_glue.c
set(ZSTD_SRC
  ${ZSTD}/common/debug.c ${ZSTD}/common/error_private.c ${ZSTD}/common/fse_decompress.c
  ${ZSTD}/common/xxhash.c ${ZSTD}/common/zstd_common.c
  ${ZSTD}/decompress/huf_decompress.c ${ZSTD}/decompress/zstd_ddict.c
  ${ZSTD}/decompress/zstd_decompress.c ${ZSTD}/decompress/zstd_decompress_block.c)

set(CORE "${REPO}/core")
add_library(mkcore STATIC
  ${CORE}/src/core.cpp ${CORE}/src/nso.cpp ${CORE}/src/zbic.cpp ${CORE}/src/zstd_bic_glue.c
  ${CORE}/src/npdm.cpp ${CORE}/src/receipt.cpp ${CORE}/src/plan.cpp ${CORE}/src/mod.cpp
  ${CORE}/src/install.cpp ${CORE}/src/sdk.cpp ${CORE}/src/nacp.cpp ${CORE}/src/logs.cpp ${CORE}/src/sdk_harvest.cpp
  ${CORE}/src/aes128.cpp ${CORE}/src/nca.cpp ${CORE}/src/cache.cpp ${CORE}/src/forwarder.cpp ${CORE}/src/program.cpp
  ${ZSTD_SRC} ${LZ4}/lz4.c)
target_include_directories(mkcore PUBLIC ${CORE}/include ${JSON} ${ZSTD} ${LZ4}
                           PRIVATE ${ZSTD}/common ${CORE}/src)
target_compile_definitions(mkcore PUBLIC ZSTD_DISABLE_ASM=1 PRIVATE ZSTD_LEGACY_SUPPORT=0)
target_compile_options(mkcore PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -Wno-unused-parameter>)
# каталог автоисправления: по умолчанию копия в core/src; NXR_CATALOG — взять файл эталона (nxredirect/src)
if(NXR_CATALOG)
  target_compile_definitions(mkcore PRIVATE MK_CATALOG_PATH="${NXR_CATALOG}")
endif()

add_library(mkhost STATIC host_fs.cpp)
target_link_libraries(mkhost PUBLIC mkcore)

add_executable(core_cli core_cli.cpp)
target_link_libraries(core_cli PRIVATE mkhost)

add_executable(unit_tests unit_tests.cpp)
target_link_libraries(unit_tests PRIVATE mkhost)

# Чтение exefs из сырого NCA (mk::nca, mk::aes): синтетический NCA с выдуманными ключами.
add_executable(nca_tests nca_tests.cpp)
target_link_libraries(nca_tests PRIVATE mkcore)

# Построитель форвардера (mk::forwarder, Р-43): TitleID, NPDM, NACP, три NCA с выдуманным ключом заголовка.
add_executable(forwarder_tests forwarder_tests.cpp)
target_link_libraries(forwarder_tests PRIVATE mkcore)
target_compile_options(forwarder_tests PRIVATE -Wall -Wextra)

# Выбор программы игры (mk::program): id_offset, вызов ncm, сверка program id (мультипрограммные игры).
add_executable(program_tests program_tests.cpp)
target_link_libraries(program_tests PRIVATE mkcore)
target_compile_options(program_tests PRIVATE -Wall -Wextra)

# Игры из нескольких программ (подмена на каждую программу, снятие по папкам программ) и «золотой план»
# однопрограммной игры (план побайтно прежний) — синтетические exefs, без файлов игр.
add_executable(multiprogram_tests multiprogram_tests.cpp)
target_link_libraries(multiprogram_tests PRIVATE mkhost)
target_compile_options(multiprogram_tests PRIVATE -Wall -Wextra -Wno-unused-parameter)

enable_testing()
add_test(NAME unit COMMAND unit_tests)
add_test(NAME program COMMAND program_tests)
add_test(NAME multiprogram COMMAND multiprogram_tests)
add_test(NAME nca COMMAND nca_tests)
add_test(NAME forwarder COMMAND forwarder_tests)

# Обновление приложения и настройки (переносимая часть platform/: app_update, app_config) — подставные ответы GitHub
# и собранные в памяти .nro, без сети (app_update_tests.cpp).
include("${REPO}/project.cmake")
add_executable(app_update_tests app_update_tests.cpp
  ${REPO}/platform/src/app_update.cpp ${REPO}/platform/src/app_config.cpp
  ${REPO}/platform/src/log.cpp ${REPO}/platform/src/paths.cpp)
target_include_directories(app_update_tests PRIVATE ${REPO}/platform/include)
target_compile_definitions(app_update_tests PRIVATE APP_NAME="${APP_NAME}" APP_VERSION="${APP_VERSION}")
target_compile_options(app_update_tests PRIVATE -Wall -Wextra -Wformat -Werror=format)
target_link_libraries(app_update_tests PRIVATE mkcore)
add_test(NAME app_update COMMAND app_update_tests)

# Правило кнопок страницы игры (source/game_actions.hpp) — чистая функция, без borealis и платформы.
add_executable(game_actions_tests game_actions_tests.cpp)
target_include_directories(game_actions_tests PRIVATE ${REPO}/source)
target_compile_options(game_actions_tests PRIVATE -Wall -Wextra)
add_test(NAME game_actions COMMAND game_actions_tests)

# Сторож решения Р-44 (оператор 06.12.2026): пробелы sdk на странице игры — жёлтые, без красного и без подтверждения
# (tools/gaps_guard.py, с приманками). Нет Python — тест красный, а не пропущен: сторож обязан работать.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME gaps_guard COMMAND Python3::Interpreter -I ${REPO}/tools/gaps_guard.py --self-test)
else()
  add_test(NAME gaps_guard COMMAND ${CMAKE_COMMAND} -E false)
endif()

# Читаемые имена функций sdk и онлайн-службы (source/symbol_names.hpp) — чистые функции.
add_executable(symbol_names_tests symbol_names_tests.cpp)
target_include_directories(symbol_names_tests PRIVATE ${REPO}/source)
target_compile_options(symbol_names_tests PRIVATE -Wall -Wextra)
add_test(NAME symbol_names COMMAND symbol_names_tests)

# Мост к ядру (source/core_bridge.cpp) с подставной платформой (bridge_shim.cpp, <switch.h> из preview/shim):
# кэш проверки игры переживает операцию — после подмены sdk страница игры не открывает и не читает exefs.
add_executable(bridge_tests bridge_tests.cpp bridge_shim.cpp ${REPO}/source/core_bridge.cpp
  ${REPO}/platform/src/log.cpp ${REPO}/platform/src/paths.cpp ${REPO}/platform/src/app_config.cpp
  ${REPO}/platform/src/diag_report.cpp)
target_include_directories(bridge_tests PRIVATE ${REPO}/preview/shim ${REPO}/platform/include ${REPO}/source)
target_compile_definitions(bridge_tests PRIVATE APP_NAME="${APP_NAME}" APP_VERSION="${APP_VERSION}")
target_compile_options(bridge_tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(bridge_tests PRIVATE mkhost)
add_test(NAME bridge COMMAND bridge_tests)
