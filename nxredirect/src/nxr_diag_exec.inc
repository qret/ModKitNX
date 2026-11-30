/*
 * nxr_diag_exec.inc — часть src/main.cpp (namespace diag, только -DNXR_DIAG):
 * перехват nn::oe::ExecuteProgram и право писать в файл отчёта.
 *
 * Copyright (c) 2026, участники проекта nxredirect. GNU GPL версии 2.
 *
 * ЗАЧЕМ ОТДЕЛЬНЫЙ ФАЙЛ. GNU build-id модуля (ModuleId в заголовке NSO) считается по
 * всему ELF, вместе с номерами строк отладочной информации. Новые строки внутри
 * `#ifdef NXR_DIAG` в main.cpp сдвинули бы номера строк обычного кода после них — и
 * обычные варианты модуля перестали бы совпадать с romfs/modules побайтно (проверено
 * 29.11.2026: .text/.rodata/.data те же, build-id другой). Этот файл подключается
 * одной строкой внутри diag-блока и в обычную сборку не попадает вовсе.
 *
 * ЗАЧЕМ ПЕРЕХВАТ. The Long Dark импортирует nn::oe::ExecuteProgram(int, const void*,
 * size_t): по гипотезе разбора, при выборе сюжета игра запускает ДРУГУЮ свою программу
 * (index N), а на ней нашей подмены нет. После вызова процесс игры завершается, и поток
 * отчёта (раз в ~2 с) может не успеть — поэтому событие пишется в файл сразу, из хука,
 * ДО передачи вызова дальше. Перехват ставится, только если игра этот символ
 * импортирует и он есть в загруженных модулях (иначе ничего не делаем, трамплин не
 * тратим; бюджет — nxr_gfx.hpp, HooksOutsideGfx).
 *
 * ПРАВО ПИСАТЬ В ФАЙЛ (g_FileTok). Писатель в файл по-прежнему один в каждый момент:
 * 0 — не готов (шапку пишет Run), 1 — свободно, 2 — занято. Поток отчёта берёт право на
 * весь цикл (Cycle), занято — пропускает цикл. Хук ExecuteProgram берёт его
 * compare_exchange и ждёт не дольше 1 с по тикам, засыпая по 200 мкс через nn::os::SleepThread
 * игры (без своих svc и без замков: урок 1.0.7, К28 — в хуке ядро напрямую не зовём;
 * nn::os::SleepThread, nn::fs::WriteFile/FlushFile — вызовы nnSdk, как Orig в хуке OpenFile). Не дождался — в файл не пишет, событие остаётся в кольце (и в живой части,
 * если поток отчёта ещё успеет). Вечного ожидания нет: поток игры повыше приоритетом не
 * может бесконечно держать поток отчёта, только 1 с.
 *
 * Куда пишет хук: строкой ЗА текущей живой частью (g_Offset + g_LivePrevLen) и сброс
 * (FlushFile). Если поток отчёта после этого ещё раз перепишет живую часть, строка
 * войдёт в неё (ComposeLive печатает её по g_ExecCount) — не потеряется.
 */

        std::atomic<int> g_FileTok { 0 };

        inline bool TakeFile() {
            int free = 1;
            return g_FileTok.compare_exchange_strong(free, 2, std::memory_order_acquire,
                                                     std::memory_order_relaxed);
        }

        inline void GiveFile() { g_FileTok.store(1, std::memory_order_release); }

        std::atomic<u32> g_ExecCount { 0 };   /* вызовов ExecuteProgram */
        int              g_ExecIndex = 0;
        u64              g_ExecSize  = 0;
        u64              g_ExecTick  = 0;

        constexpr char SymExecuteProgram[] = "_ZN2nn2oe14ExecuteProgramEiPKvm";

        /* nn::os::SleepThread(TimeSpan) игры: короткий сон, пока поток отчёта держит право на
         * файл. Уступка (YieldThread) не годится: Horizon отдаёт ядро при ней только потоку
         * того же или более высокого приоритета, а поток отчёта (WatchPriority 10) может быть
         * ниже вызывающего — тогда хук прокрутил бы всю секунду и событие не попало бы в файл
         * (замечания независимой проверки 29.11.2026). Сон отдаёт ядро любому готовому потоку.
         * Это вызов nnSdk, не svc из нашего кода (урок 1.0.7); svc 0x0B игра зовёт сама
         * повсюду. nn::TimeSpan — одно поле int64 наносекунд, передаётся в x0, как s64.
         * Есть в nnSdk 19.3.13. Нет символа — крутимся без сна, как раньше. */
        constexpr char SymSleepThread[] = "_ZN2nn2os11SleepThreadENS_8TimeSpanE";
        using SleepThreadFn = void (*)(s64 ns);
        SleepThreadFn g_SleepThread = nullptr;
        constexpr s64 ExecWaitStepNs = 200 * 1000;   /* 200 мкс на шаг ожидания */

        /* Из хука, в потоке игры: в кольцо, затем сразу строкой в файл и сброс. */
        void NoteExec(int index, u64 size) {
            const u64 now = NowTicks();
            g_ExecIndex = index;
            g_ExecSize  = size;
            g_ExecTick  = now;
            g_ExecCount.fetch_add(1, std::memory_order_release);
            g_Ring.Push([&](nxr::watch::Event& e) {
                e = nxr::watch::Event {};
                e.tick   = now;
                e.thread = CurrentThreadPtr();
                e.kind   = nxr::watch::KindExec;
                e.number = static_cast<u32>(index);
                e.result = static_cast<u32>(size);
            });
            const u64 until = now + nxr::watch::TickHz;   /* не дольше 1 с */
            while (!TakeFile()) {
                if (NowTicks() > until) {
                    return;
                }
                if (g_SleepThread != nullptr) {
                    g_SleepThread(ExecWaitStepNs);
                }
            }
            Line line;
            nxr::logs::Out o(line.m_Buf, LineBufferSize - 2);
            o.Add("!!! ");
            nxr::watch::FormatExec(o, index, size, now >= g_StartTick ? now - g_StartTick : 0);
            line.m_Len = o.m_Len;
            line.End();
            WriteAt(g_Offset + static_cast<s64>(g_LivePrevLen), line.m_Buf, line.m_Len, true);
            if (g_FlushFile != nullptr) {
                g_FlushFile(g_Handle);
            }
            GiveFile();
        }

        /* Возврат — x0 оригинала как есть: так верно и для void, и для Result. */
        HOOK_DEFINE_TRAMPOLINE(ExecuteProgramHook) {

            static u64 Callback(int index, const void* param, u64 size) {
                NoteExec(index, size);
                return Orig(index, param, size);
            }

        };

        /* Из хука nnMain (главный поток игры, до её кода), как перехват StartThread. */
        void InstallExecWatch() {
            const uintptr_t f = FindSymbolAnywhere(SymExecuteProgram);
            if (f != 0 && nxr::HasImportAnywhere(g_MemQuery, SymExecuteProgram)) {
                g_SleepThread = reinterpret_cast<SleepThreadFn>(FindSymbolAnywhere(SymSleepThread));
                ExecuteProgramHook::InstallAtPtr(f);
            }
        }
