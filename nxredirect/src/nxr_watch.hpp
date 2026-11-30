/*
 * nxr_watch — «где игра встала»: кольцо последних событий и сторож зависания
 * отладочной сборки (-DNXR_DIAG). Чистая часть, без exlaunch, nnSdk и svc.
 *
 * Copyright (c) 2026, участники проекта nxredirect. GNU GPL версии 2.
 *
 * ЗАЧЕМ. Прежний отчёт diag закрывался после 60 открытий файлов; у The Long Dark
 * эти 60 кончились ещё на загрузке меню, и о зависании после выбора сюжета отчёт
 * не знал ничего (разбор — docs/CHANGELOG.md, 29.11.2026). Теперь:
 *   - хуки (OpenFile, MountRom, Unmount, ранние обращения) пишут событие в
 *     КОЛЬЦО в памяти — без замков и без ожидания: атомарный номер (fetch_add) и
 *     запись фиксированного размера; ни svc, ни IPC, ни nn::fs в хуке нет;
 *   - первые 60 открытий (и первые монтирования) — ещё и в «первый журнал»:
 *     у каждой его ячейки ровно один писатель, поэтому подробные строки, как
 *     раньше, не теряются, даже если кольцо успело перезаписаться;
 *   - свой поток модуля (main.cpp, diag::Watch) раз в ~2 с выбирает PC/LR
 *     ТОЛЬКО главного потока игры (признак «стоит») и переписывает «живую часть»
 *     отчёта целиком: на момент зависания в файле — последнее состояние. Снимок
 *     ВСЕХ потоков — только при подозрении (FullSnap): в норме другие потоки
 *     игры на паузу не ставятся ни разу.
 *
 * ЧТО ЗДЕСЬ. Кольцо (Ring), первый журнал (FirstLog), таблица потоков из хука
 * nn::os::StartThread (Threads), решение «стоит / идёт» по выборкам PC, LR и
 * хеша верхних кадров (FrameSig, Track, Hang, AddStill), когда снимать все потоки
 * (FullSnap), разбор цепочки кадров по fp (WalkFrames), поиск поля
 * дескриптора в nn::os::ThreadType самопроверкой (FindHandleOffset), адрес как
 * «модуль+смещение» (Modules, AddAddr), GNU build-id модуля (FindNoteBuildId),
 * svc ожидания и «ждут один объект» (SvcAtPc, MakeWaitKey, AssignWaitGroups) и
 * строка события (FormatShort). Всё это
 * прогоняет хост-тест hosttest/watch_test.cpp (run_watchtest.sh — с поломками).
 *
 * ПОРЯДОК ПАМЯТИ КОЛЬЦА. Ячейка — номер-печать seq и событие. Писатель: захват
 * печати (compare_exchange на Busy; занято или там событие новее — событие
 * пропускается и считается), барьер release, событие, seq = номер + 1 (release). Читатель: seq (acquire),
 * копия события, барьер acquire, seq ещё раз; совпало и равно номеру + 1 —
 * копия целая, иначе ячейка перезаписана или пишется (такое событие пропускается и
 * считается в «не прочитано»). Обычная схема seqlock: писатель никогда не ждёт.
 */

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "nxr_logs.hpp"   /* nxr::logs::Out — построитель строки */
#include "nxr_path.hpp"   /* SkipReason, SkipReasonText, IsRedirectableMode */

namespace nxr::watch {

    /* Тики ядра (cntpct_el0) — 19,2 МГц, как в nxr_logs.hpp. */
    constexpr std::uint64_t TickHz = 19200000ull;

    /* ------------------------------------------------------------------ */
    /* СОБЫТИЕ                                                            */
    /* ------------------------------------------------------------------ */

    enum Kind : std::uint8_t {
        KindNone    = 0,
        KindOpen    = 1,   /* nn::fs::OpenFile после открытия затвора ФС          */
        KindEarly   = 2,   /* OpenFile до открытия затвора (подмены не было)       */
        KindMount   = 3,   /* nn::fs::MountRom (оба варианта)                      */
        KindUnmount = 4,   /* nn::fs::Unmount                                      */
        KindExec    = 5,   /* nn::oe::ExecuteProgram: number — index, result — размер параметра */
    };

    /* Путь хранится с ХВОСТОМ: длинный путь — "..." + последние символы (имя файла
       важнее начала, начало у всех одно — "rom:/Data/…"). */
    constexpr std::size_t PathMax = 192;

    struct Event {
        std::uint64_t tick;        /* cntpct_el0 в момент события               */
        std::uint64_t thread;      /* nn::os::ThreadType* вызывающего или 0      */
        std::uint32_t number;      /* номер открытия (#N, с 1); 0 — не открытие  */
        std::uint32_t result;      /* Result попытки с SD / MountRom             */
        std::int32_t  mode;        /* nn::fs::OpenMode                           */
        std::uint8_t  kind;        /* Kind                                       */
        std::uint8_t  redirected;  /* 1 — пробовали путь на SD                   */
        std::uint8_t  reason;      /* nxr::SkipReason                            */
        std::uint8_t  remembered;  /* MountRom: имя попало в реестр romfs        */
        std::uint8_t  truncated;   /* путь обрезан (хранится хвост)              */
        std::uint8_t  pad[7];
        char          path[PathMax];
    };

    /* Копия пути: целиком, если влезает; иначе "..." + хвост. true — обрезан. */
    inline bool CopyPath(char* dst, const char* src) {
        if (src == nullptr) {
            const char none[] = "(nullptr)";
            for (std::size_t i = 0; i < sizeof(none); ++i) {
                dst[i] = none[i];
            }
            return false;
        }
        std::size_t n = 0;
        while (src[n] != '\0' && n < 0x1000) {
            ++n;
        }
        if (n < PathMax) {
            for (std::size_t i = 0; i < n; ++i) {
                dst[i] = src[i];
            }
            dst[n] = '\0';
            return false;
        }
        const std::size_t keep = PathMax - 1 - 3;
        dst[0] = dst[1] = dst[2] = '.';
        for (std::size_t i = 0; i < keep; ++i) {
            dst[3 + i] = src[n - keep + i];
        }
        dst[PathMax - 1] = '\0';
        return true;
    }

    /* ------------------------------------------------------------------ */
    /* КОЛЬЦО ПОСЛЕДНИХ СОБЫТИЙ                                           */
    /* ------------------------------------------------------------------ */

    template <std::size_t N>
    struct Ring {
        static_assert(N >= 2 && (N & (N - 1)) == 0, "размер кольца — степень двойки");
        static constexpr std::size_t Capacity = N;

        struct Slot {
            std::atomic<std::uint64_t> seq;
            Event                      ev;
        };

        /* Ячейку сейчас пишет писатель: старший бит печати. */
        static constexpr std::uint64_t Busy = 1ull << 63;

        Slot                       m_Slots[N];
        std::atomic<std::uint64_t> m_Head;
        std::atomic<std::uint64_t> m_Dropped;   /* событий, которым ячейка не досталась */

        /*
         * Запись из хука: без замка и без ожидания. fill(Event&) заполняет
         * событие прямо в ячейке (без копии на стеке). Возвращает номер события.
         *
         * Ячейку писатель сначала ЗАХВАТЫВАЕТ (compare_exchange печати на Busy).
         * Без захвата два писателя, разошедшиеся на круг (поток игры прерван
         * посреди записи, остальные успели записать ещё N событий), писали бы
         * одну ячейку вперемешку, и читатель принял бы склейку за целое событие
         * (хост-тест это ловил: 2 склейки на 200 000 чтений). Ячейка занята
         * другим писателем или в ней уже событие новее — это событие пропускается
         * и считается в m_Dropped; ждать писатель не будет никогда.
         */
        template <typename Fill>
        std::uint64_t Push(Fill&& fill) {
            const std::uint64_t idx = m_Head.fetch_add(1, std::memory_order_relaxed);
            Slot& s = m_Slots[idx & (N - 1)];
            std::uint64_t cur = s.seq.load(std::memory_order_relaxed);
            if ((cur & Busy) != 0 || cur > idx ||
                !s.seq.compare_exchange_strong(cur, Busy | idx, std::memory_order_relaxed,
                                               std::memory_order_relaxed)) {
                m_Dropped.fetch_add(1, std::memory_order_relaxed);
                return idx;
            }
            std::atomic_thread_fence(std::memory_order_release);
            fill(s.ev);
            s.seq.store(idx + 1, std::memory_order_release);
            return idx;
        }

        /* Сколько событий записано всего (номер следующего). */
        std::uint64_t Head() const { return m_Head.load(std::memory_order_acquire); }

        /* Копия события номер idx. false — перезаписано или пишется прямо сейчас. */
        bool Read(std::uint64_t idx, Event* out) const {
            const Slot& s = m_Slots[idx & (N - 1)];
            const std::uint64_t a = s.seq.load(std::memory_order_acquire);
            if (a != idx + 1) {
                return false;
            }
            *out = s.ev;
            std::atomic_thread_fence(std::memory_order_acquire);
            const std::uint64_t b = s.seq.load(std::memory_order_relaxed);
            return b == a;
        }

        /* Первый номер, который ещё может лежать в кольце. */
        std::uint64_t Oldest(std::uint64_t head) const {
            return head > N ? head - N : 0;
        }
    };

    /* ------------------------------------------------------------------ */
    /* ПЕРВЫЙ ЖУРНАЛ: первые события по порядку, без потерь                */
    /* ------------------------------------------------------------------ */
    /*
     * Ячейку k получает ровно один писатель (номер берётся fetch_add), поэтому
     * гонки за ячейку нет; ready публикует её читателю. Читатель (поток отчёта)
     * переносит в файл ГОТОВЫЙ ПРЕФИКС: ячейку k — только после всех до неё.
     */
    template <std::size_t N>
    struct FirstLog {
        static constexpr std::size_t Capacity = N;

        struct Slot {
            std::atomic<std::uint32_t> ready;
            Event                      ev;
        };

        Slot                       m_Slots[N];
        std::atomic<std::uint32_t> m_Next;
        std::atomic<std::uint32_t> m_Dropped;

        template <typename Fill>
        bool Put(Fill&& fill) {
            const std::uint32_t k = m_Next.fetch_add(1, std::memory_order_relaxed);
            if (k >= N) {
                m_Dropped.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            fill(m_Slots[k].ev);
            m_Slots[k].ready.store(1, std::memory_order_release);
            return true;
        }

        bool Ready(std::size_t k) const {
            return k < N && m_Slots[k].ready.load(std::memory_order_acquire) != 0;
        }
        const Event& At(std::size_t k) const { return m_Slots[k].ev; }
    };

    /* ------------------------------------------------------------------ */
    /* ПОТОКИ ИГРЫ (из хука nn::os::StartThread)                           */
    /* ------------------------------------------------------------------ */
    /*
     * Хук только запоминает указатель ThreadType: ни svc, ни чтения имени (имя
     * игра может задать после старта, его читает поток отчёта). Повтор того же
     * указателя (ThreadType переиспользован после DestroyThread) новой ячейки не
     * занимает. Ячейка 0 — главный поток (nnMain), её ставит хук nnMain.
     */
    template <std::size_t N>
    struct Threads {
        static constexpr std::size_t Capacity = N;

        std::atomic<std::uint64_t> m_Type[N];
        std::atomic<std::uint32_t> m_Count;
        std::atomic<std::uint32_t> m_Dropped;

        /* Индекс ячейки или -1 (нет места / пустой указатель). */
        int Add(std::uint64_t type) {
            if (type == 0) {
                return -1;
            }
            const std::uint32_t n = m_Count.load(std::memory_order_acquire);
            for (std::uint32_t i = 0; i < n && i < N; ++i) {
                if (m_Type[i].load(std::memory_order_relaxed) == type) {
                    return static_cast<int>(i);
                }
            }
            const std::uint32_t k = m_Count.fetch_add(1, std::memory_order_acq_rel);
            if (k >= N) {
                m_Dropped.fetch_add(1, std::memory_order_relaxed);
                return -1;
            }
            m_Type[k].store(type, std::memory_order_release);
            return static_cast<int>(k);
        }

        std::size_t Count() const {
            const std::uint32_t n = m_Count.load(std::memory_order_acquire);
            return n < N ? n : N;
        }
        /* 0 — ячейка занята, но указатель ещё не опубликован. */
        std::uint64_t At(std::size_t i) const {
            return m_Type[i].load(std::memory_order_acquire);
        }
        int IndexOf(std::uint64_t type) const {
            if (type == 0) {
                return -1;
            }
            const std::size_t n = Count();
            for (std::size_t i = 0; i < n; ++i) {
                if (At(i) == type) {
                    return static_cast<int>(i);
                }
            }
            return -1;
        }
    };

    /* ------------------------------------------------------------------ */
    /* СТОРОЖ: «стоит / идёт» по выборкам PC и LR                          */
    /* ------------------------------------------------------------------ */

    /* Сколько поток должен простоять (сигнатура не меняется), чтобы это стало
       «подозрением на зависание». */
    constexpr std::uint64_t HangTicks = 10 * TickHz;

    /*
     * СИГНАТУРА ВЫБОРКИ — PC, LR и хеш первых SigFrames адресов возврата по fp.
     * Одних PC и LR мало: внутри общей обёртки ожидания nnSdk (svc 0x1C и ret) они
     * одинаковы при ЛЮБОМ ожидании, и поток, который между ожиданиями работал
     * (The Long Dark, 29.11.2026: главный «стоит с +58.5 с», а файлы открывал до
     * +61.7 с), выглядел стоящим. Кадры уже снимаются для печати — берутся они же.
     * Ограничение: поток, который ждёт в одном и том же месте одной и той же
     * цепочкой вызовов (цикл «подождал — проверил — снова ждёт»), по-прежнему
     * выглядит стоящим.
     */
    constexpr int SigFrames = 4;

    inline std::uint64_t FrameSig(const std::uint64_t* f, int n) {
        std::uint64_t h = 0xCBF29CE484222325ull;   /* FNV-1a, 64 бита */
        const int k = n < SigFrames ? (n > 0 ? n : 0) : SigFrames;
        for (int i = 0; i < k; ++i) {
            std::uint64_t v = f[i];
            for (int b = 0; b < 8; ++b) {
                h ^= v & 0xFF;
                h *= 0x100000001B3ull;
                v >>= 8;
            }
        }
        h ^= static_cast<std::uint64_t>(k);
        h *= 0x100000001B3ull;
        return h;
    }

    struct Track {
        std::uint64_t pc      = 0;
        std::uint64_t lr      = 0;
        std::uint64_t sig     = 0;   /* FrameSig верхних кадров               */
        std::uint64_t since   = 0;   /* тик выборки, с которой сигнатура та же */
        std::uint64_t last    = 0;   /* тик последней выборки                 */
        std::uint32_t samples = 0;
        bool          have    = false;
    };

    inline void Sample(Track& t, std::uint64_t pc, std::uint64_t lr, std::uint64_t sig,
                       std::uint64_t now) {
        if (!t.have || t.pc != pc || t.lr != lr || t.sig != sig) {
            t.pc    = pc;
            t.lr    = lr;
            t.sig   = sig;
            t.since = now;
            t.have  = true;
        }
        t.last = now;
        ++t.samples;
    }

    /* Сколько тиков сигнатура не менялась (по выборкам). */
    inline std::uint64_t StillTicks(const Track& t) {
        return t.have && t.last >= t.since ? t.last - t.since : 0;
    }

    inline bool IsStuck(const Track& t) {
        return t.have && t.samples >= 2 && StillTicks(t) >= HangTicks;
    }

    enum class State { Unknown, Running, Suspect };

    /*
     * Эпизоды подозрения по главному потоку. Подозрение держится, пока поток
     * стоит; пошёл — эпизод закрыт (длина и конец запоминаются, чтобы «долгая
     * загрузка» была видна и после того, как кончилась).
     */
    struct Hang {
        bool          active   = false;
        std::uint64_t since    = 0;   /* тик, с которого стоит (начало эпизода) */
        std::uint64_t opensAt  = 0;   /* открытий файлов к началу эпизода       */
        std::uint32_t episodes = 0;
        std::uint64_t lastLen  = 0;   /* длина последнего закрытого эпизода      */
        std::uint64_t lastEnd  = 0;

        State Update(bool known, const Track& main, std::uint64_t opens) {
            if (!known || !main.have) {
                return State::Unknown;
            }
            if (IsStuck(main)) {
                if (!active) {
                    active  = true;
                    since   = main.since;
                    opensAt = opens;
                    ++episodes;
                }
                return State::Suspect;
            }
            if (active) {
                active  = false;
                lastEnd = main.since;   /* выборка, на которой поток сдвинулся */
                lastLen = lastEnd >= since ? lastEnd - since : 0;
            }
            return State::Running;
        }
    };

    /*
     * СНИМОК ВСЕХ ПОТОКОВ — только при подозрении. В норме каждые 2 с на паузу
     * ставится ОДИН поток — главный (признак «стоит»); остальные потоки игры не
     * трогаются вовсе (обещано: без влияния на производительность). Снимок всех —
     * в первом цикле эпизода подозрения и, пока эпизод длится, не чаще раза в
     * FullSnapEvery. Новый эпизод — снова сразу.
     */
    /* 10 с (было 30 с до 29.11.2026): у оператора отчёт закрылся через 15 с после
       подозрения, второго снимка не было — «стоит» у других потоков не измерено.
       Снимок всех — только при подозрении, в норме игры не стоит ничего. */
    constexpr std::uint64_t FullSnapEvery = 10 * TickHz;

    struct FullSnap {
        std::uint32_t episode = 0;   /* эпизод, в котором снят последний снимок */
        std::uint64_t last    = 0;   /* тик последнего снимка                    */
        std::uint32_t taken   = 0;   /* снимков за запуск                        */

        bool Want(State st, const Hang& h, std::uint64_t now) const {
            if (st != State::Suspect) {
                return false;
            }
            if (h.episodes != episode) {
                return true;
            }
            return now >= last && now - last >= FullSnapEvery;
        }
        void Taken(const Hang& h, std::uint64_t now) {
            episode = h.episodes;
            last    = now;
            ++taken;
        }
    };

    /* Все ли известные потоки стоят (хоть одна выборка у каждого). */
    template <std::size_t N>
    inline bool AllStuck(const Track (&t)[N], const bool (&alive)[N], std::size_t n) {
        std::size_t seen = 0;
        for (std::size_t i = 0; i < n && i < N; ++i) {
            if (!alive[i] || !t[i].have) {
                continue;
            }
            ++seen;
            if (!IsStuck(t[i])) {
                return false;
            }
        }
        return seen != 0;
    }

    /* ------------------------------------------------------------------ */
    /* ПРАВА НА svc ИЗ main.npdm                                           */
    /* ------------------------------------------------------------------ */
    /*
     * Паузы и контекст потоков (svc 0x32, 0x33) и svcGetThreadId (0x25) есть в
     * родном main.npdm проверенных игр, но не гарантированы у всех: вызов без
     * права — «Undefined System Call», игра падает. Поэтому перед стартом сторожа
     * модуль читает main.npdm игры с карты (atmosphere/contents/<TID>/exefs/ —
     * модуль ставится всегда вместе с ним) и проверяет маску.
     * Формат — как scripts/npdm_syscalls.py: META (0x80) -> ACI0 по [0x70] и ACID
     * по [0x78]; подблок возможностей ядра — ACI0+0x30 и ACID+0x230 (смещение и
     * размер от начала секции); слово (v & 0x1F) == 0x0F — маска вызовов: биты
     * 5..28 — 24 номера, группа — v >> 29. Право есть, только если номер разрешён
     * И в ACI0, И в ACID (загрузчик требует, чтобы ACI0 не выходил за ACID).
     */
    constexpr int SvcMax = 8 * 24;

    struct SvcRights {
        bool parsed = false;
        bool aci[SvcMax]  = {};
        bool acid[SvcMax] = {};

        bool Has(int s) const { return parsed && s >= 0 && s < SvcMax && aci[s] && acid[s]; }
    };

    inline std::uint32_t Le32(const unsigned char* p) {
        return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
               (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
    }

    /* Маска вызовов из подблока возможностей секции. false — подблок не разобран. */
    inline bool SvcMaskOf(const unsigned char* sec, std::size_t secSize, std::size_t kacField,
                          std::size_t hdrSize, bool* out) {
        if (kacField + 8 > secSize) {
            return false;
        }
        const std::uint32_t off  = Le32(sec + kacField);
        const std::uint32_t size = Le32(sec + kacField + 4);
        if (off < hdrSize || size % 4 != 0 || off > secSize || size > secSize - off) {
            return false;
        }
        for (std::uint32_t i = 0; i < size; i += 4) {
            const std::uint32_t v = Le32(sec + off + i);
            if ((v & 0x1F) != 0x0F) {
                continue;
            }
            const std::uint32_t mask  = (v >> 5) & 0xFFFFFF;
            const std::uint32_t group = v >> 29;
            for (std::uint32_t b = 0; b < 24; ++b) {
                if ((mask & (1u << b)) != 0) {
                    out[group * 24 + b] = true;
                }
            }
        }
        return true;
    }

    inline bool ParseNpdmSvc(const unsigned char* raw, std::size_t n, SvcRights* out) {
        *out = SvcRights {};
        if (raw == nullptr || n < 0x80 || raw[0] != 'M' || raw[1] != 'E' || raw[2] != 'T' || raw[3] != 'A') {
            return false;
        }
        const std::uint32_t aciOff = Le32(raw + 0x70), aciSize = Le32(raw + 0x74);
        const std::uint32_t acdOff = Le32(raw + 0x78), acdSize = Le32(raw + 0x7C);
        if (aciOff < 0x80 || aciSize < 0x40 || aciOff > n || aciSize > n - aciOff ||
            acdOff < 0x80 || acdSize < 0x240 || acdOff > n || acdSize > n - acdOff) {
            return false;
        }
        const unsigned char* aci = raw + aciOff;
        const unsigned char* acd = raw + acdOff;
        if (aci[0] != 'A' || aci[1] != 'C' || aci[2] != 'I' || aci[3] != '0' ||
            acd[0x200] != 'A' || acd[0x201] != 'C' || acd[0x202] != 'I' || acd[0x203] != 'D') {
            return false;
        }
        if (!SvcMaskOf(aci, aciSize, 0x30, 0x40, out->aci) ||
            !SvcMaskOf(acd, acdSize, 0x230, 0x240, out->acid)) {
            *out = SvcRights {};
            return false;
        }
        out->parsed = true;
        return true;
    }

    /*
     * Путь main.npdm из префикса мода ".../contents/<TID>/files/" ->
     * ".../contents/<TID>/exefs/main.npdm". 0 — префикс не того вида или мал буфер.
     */
    inline std::size_t MainNpdmPath(char* out, std::size_t cap, const char* prefix, std::size_t len) {
        const char leaf[] = "files/";
        const char repl[] = "exefs/main.npdm";
        const std::size_t leafLen = sizeof(leaf) - 1, replLen = sizeof(repl) - 1;
        if (out == nullptr || prefix == nullptr || len < leafLen + 1 || prefix[len - leafLen - 1] != '/') {
            return 0;
        }
        for (std::size_t i = 0; i < leafLen; ++i) {
            if (prefix[len - leafLen + i] != leaf[i]) {
                return 0;
            }
        }
        const std::size_t total = len - leafLen + replLen;
        if (total + 1 > cap) {
            return 0;
        }
        for (std::size_t i = 0; i < len - leafLen; ++i) {
            out[i] = prefix[i];
        }
        for (std::size_t i = 0; i < replLen; ++i) {
            out[len - leafLen + i] = repl[i];
        }
        out[total] = '\0';
        return total;
    }

    /* ------------------------------------------------------------------ */
    /* ЦЕПОЧКА КАДРОВ ПО fp                                                */
    /* ------------------------------------------------------------------ */
    /*
     * Запись кадра AArch64: [fp] = прежний fp, [fp+8] = адрес возврата. Идём,
     * пока fp внутри [lo, hi) стека потока, выровнен и строго растёт (иначе —
     * цикл или мусор). read(addr, &v) читает 8 байт; false — стоп.
     */
    template <typename Read>
    inline int WalkFrames(Read&& read, std::uint64_t fp, std::uint64_t lo, std::uint64_t hi,
                          std::uint64_t* out, int max) {
        int n = 0;
        while (n < max && fp != 0 && (fp & 7) == 0 && fp >= lo && hi >= 16 && fp <= hi - 16) {
            std::uint64_t next = 0, ret = 0;
            if (!read(fp, &next) || !read(fp + 8, &ret)) {
                break;
            }
            if (ret == 0) {
                break;
            }
            out[n++] = ret;
            if (next <= fp) {
                break;
            }
            fp = next;
        }
        return n;
    }

    /* ------------------------------------------------------------------ */
    /* ДЕСКРИПТОР ПОТОКА В nn::os::ThreadType — самопроверкой              */
    /* ------------------------------------------------------------------ */
    /*
     * Смещение поля зависит от версии sdk, таблицы смещений нет. Ищем слово h,
     * для которого ядро говорит: «поток h — это поток с id wantId»
     * (idOf(h, &id) = svcGetThreadId; wantId = nn::os::GetThreadId(t), он читает
     * кэш из той же структуры). Псевдодескрипторы 0xFFFF8000/8001 и 0 — мимо.
     * -1 — не нашли.
     */
    template <typename IdOf>
    inline int FindHandleOffset(const unsigned char* t, std::size_t size, std::uint64_t wantId,
                                IdOf&& idOf) {
        if (t == nullptr || wantId == 0) {
            return -1;
        }
        for (std::size_t off = 0; off + 4 <= size; off += 4) {
            std::uint32_t h;
            __builtin_memcpy(&h, t + off, 4);
            if (h == 0 || (h & 0xFFFF0000u) == 0xFFFF0000u) {
                continue;
            }
            std::uint64_t id = 0;
            if (idOf(h, &id) && id == wantId) {
                return static_cast<int>(off);
            }
        }
        return -1;
    }

    /* ------------------------------------------------------------------ */
    /* АДРЕС -> «модуль+смещение» (как в отчёте Atmosphère)                */
    /* ------------------------------------------------------------------ */

    /* BuildId в отчёте — первые 16 байт (у main The Long Dark он и есть 16 байт). */
    constexpr std::size_t BuildIdShown = 16;

    struct Module {
        std::uint64_t base;
        std::uint64_t end;      /* конец кода (адрес возврата/PC — только код) */
        char          name[24];
        unsigned char buildId[BuildIdShown];
        std::uint8_t  buildIdLen;   /* 0 — не найден («?») */
    };

    template <std::size_t N>
    struct Modules {
        Module m[N];
        int    n = 0;

        void Clear() { n = 0; }

        /* name/len — имя из rodata (может быть nullptr/0 — тогда «модуль#k»);
           bid/bidLen — GNU build-id (FindNoteBuildId), nullptr/0 — не найден. */
        void Add(std::uint64_t base, std::uint64_t end, const char* name, std::uint32_t len,
                 const unsigned char* bid = nullptr, std::size_t bidLen = 0) {
            if (n >= static_cast<int>(N)) {
                return;
            }
            Module& x = m[n];
            x.base = base;
            x.end  = end;
            x.buildIdLen = 0;
            for (std::size_t i = 0; bid != nullptr && i < bidLen && i < BuildIdShown; ++i) {
                x.buildId[i] = bid[i];
                x.buildIdLen = static_cast<std::uint8_t>(i + 1);
            }
            logs::Out o(x.name, sizeof(x.name));
            if (name != nullptr && len != 0) {
                o.AddN(name, len < sizeof(x.name) - 1 ? len : sizeof(x.name) - 1);
            } else {
                o.Add("модуль#");
                o.Dec(static_cast<std::uint64_t>(n) + 1);
            }
            ++n;
        }

        const Module* Find(std::uint64_t a) const {
            for (int i = 0; i < n; ++i) {
                if (a >= m[i].base && a < m[i].end) {
                    return &m[i];
                }
            }
            return nullptr;
        }
    };

    inline void AddHex(logs::Out& o, std::uint64_t v) {
        o.Add("0x");
        char tmp[16];
        int k = 0;
        do {
            const std::uint32_t d = static_cast<std::uint32_t>(v & 0xF);
            tmp[k++] = static_cast<char>(d < 10 ? ('0' + d) : ('a' + d - 10));
            v >>= 4;
        } while (v != 0 && k < 16);
        while (k > 0) {
            o.Ch(tmp[--k]);
        }
    }

    template <std::size_t N>
    inline void AddAddr(logs::Out& o, const Modules<N>& mods, std::uint64_t a) {
        const Module* m = mods.Find(a);
        if (m == nullptr) {
            AddHex(o, a);
            return;
        }
        o.Add(m->name);
        o.Ch('+');
        AddHex(o, a - m->base);
    }

    /* Секунды с точностью до миллисекунды: "12.345". */
    inline void AddSeconds(logs::Out& o, std::uint64_t ticks) {
        const std::uint64_t ms = ticks / (TickHz / 1000);
        o.Dec(ms / 1000);
        o.Ch('.');
        o.Dec(ms % 1000, 3);
    }

    /* «Сколько стоит» по-человечески: одна выборка — ещё не сравнить; сигнатура
       сменилась на последней выборке — «сдвинулся», а не «стоит 0.000 с». */
    inline void AddStill(logs::Out& o, const Track& t) {
        if (!t.have || t.samples < 2) {
            o.Add("первая выборка");
            return;
        }
        const std::uint64_t s = StillTicks(t);
        if (s == 0) {
            o.Add("сдвинулся с прошлой выборки");
            return;
        }
        o.Add("стоит ");
        AddSeconds(o, s);
        o.Add(" с");
    }

    /* Байты сырым hex через пробел: "00 1f a0". */
    inline void AddBytes(logs::Out& o, const unsigned char* p, std::size_t n) {
        static const char D[] = "0123456789abcdef";
        for (std::size_t i = 0; i < n; ++i) {
            if (i != 0) {
                o.Ch(' ');
            }
            o.Ch(D[p[i] >> 4]);
            o.Ch(D[p[i] & 0xF]);
        }
    }

    /* ------------------------------------------------------------------ */
    /* GNU BUILD-ID МОДУЛЯ                                                 */
    /* ------------------------------------------------------------------ */
    /*
     * Запись note: namesz = 4, descsz, type = 3 (NT_GNU_BUILD_ID), "GNU\0", id.
     * У NSO она лежит в конце .rodata (в 0x20–0x24 байтах от конца сегмента), id
     * совпадает с началом ModuleId заголовка NSO — сверено на exefs The Long Dark
     * 2.56 и базовой версии: main, sdk, subsdk0, rtld. Длина бывает разной: у main
     * TLD (Unity) descsz = 0x10, у остальных 0x14; прежний поиск
     * (nxr::autofix::FindBuildId) ждал только 0x14 — отсюда «BuildID=?» в шапке.
     * Ищем с КОНЦА окна, как creport Atmosphère, любую длину 1..0x20.
     * Возвращает длину id (в out — первые min(длина, cap) байт) или 0.
     */
    inline std::size_t FindNoteBuildId(const unsigned char* p, std::uint64_t n, unsigned char* out,
                                       std::size_t cap) {
        if (p == nullptr || n < 17) {
            return 0;
        }
        for (std::uint64_t i = n - 17;; --i) {
            if (p[i + 12] == 'G' && p[i + 13] == 'N' && p[i + 14] == 'U' && p[i + 15] == 0 &&
                Le32(p + i) == 4 && Le32(p + i + 8) == 3) {
                const std::uint32_t d = Le32(p + i + 4);
                if (d >= 1 && d <= 0x20 && d <= n - i - 16) {
                    for (std::size_t b = 0; b < d && b < cap; ++b) {
                        out[b] = p[i + 16 + b];
                    }
                    return d;
                }
            }
            if (i == 0) {
                break;
            }
        }
        return 0;
    }

    /* "E42215B57DAC0030EA3337FAE4D08339" или "?". */
    inline void AddBuildId(logs::Out& o, const Module& m) {
        if (m.buildIdLen == 0) {
            o.Ch('?');
            return;
        }
        for (std::size_t i = 0; i < m.buildIdLen; ++i) {
            o.HexUpper(m.buildId[i], 2);
        }
    }

    /* ------------------------------------------------------------------ */
    /* ОБЪЕКТ ОЖИДАНИЯ: на каком svc стоит поток                           */
    /* ------------------------------------------------------------------ */
    /*
     * У ждущего потока PC — на инструкции svc (ядро Mesosphère в
     * GetThreadContext3 отматывает PC на 4 назад, если вызов перезапускаемый)
     * или сразу за ней. Отсюда: svc #imm ищется сначала по PC, потом по PC-4
     * (обёртки nnSdk — «svc; ret» подряд, svc за svc не бывает).
     * Кодировка: svc #imm16 = 0xD4000001 | imm16 << 5. read(addr, &u32) — чтение
     * кода с проверкой доступности; -1 — не svc.
     */
    inline bool IsSvcInsn(std::uint32_t insn, std::uint32_t* imm) {
        if ((insn & 0xFFE0001Fu) != 0xD4000001u) {
            return false;
        }
        *imm = (insn >> 5) & 0xFFFF;
        return true;
    }

    template <typename Read32>
    inline int SvcAtPc(Read32&& read, std::uint64_t pc) {
        std::uint32_t insn = 0, imm = 0;
        if ((pc & 3) != 0) {
            return -1;
        }
        if (read(pc, &insn) && IsSvcInsn(insn, &imm)) {
            return static_cast<int>(imm);
        }
        if (pc >= 4 && read(pc - 4, &insn) && IsSvcInsn(insn, &imm)) {
            return static_cast<int>(imm);
        }
        return -1;
    }

    /* Подпись svc, на котором поток стоит; nullptr — не из списка ожиданий. */
    inline const char* SvcWaitName(int svc) {
        switch (svc) {
            case 0x0B: return "SleepThread (сон)";
            case 0x18: return "WaitSynchronization (ожидание дескрипторов)";
            case 0x1A: return "ArbitrateLock (захват мьютекса)";
            case 0x1C: return "WaitProcessWideKeyAtomic (условная переменная)";
            case 0x34: return "WaitForAddress (ожидание по адресу)";
            default:   return nullptr;
        }
    }

    /* Ожидание объекта (сон — не объект). */
    inline bool IsWaitSvc(int svc) {
        return svc == 0x18 || svc == 0x1A || svc == 0x1C || svc == 0x34;
    }

    /* Адрес ключа из аргументов svc (0 — у этого svc его нет):
       0x1C WaitProcessWideKeyAtomic(addr x0, cv_key x1, tag, timeout) — x1;
       0x1A ArbitrateLock(owner, addr x1, tag) — x1; 0x34 WaitForAddress(addr x0, …) — x0. */
    inline std::uint64_t SvcKeyAddr(int svc, const std::uint64_t (&x)[4]) {
        switch (svc) {
            case 0x1A:
            case 0x1C: return x[1];
            case 0x34: return x[0];
            default:   return 0;
        }
    }

    /*
     * Ключ «тот же объект». Аргументы svc (x0–x3) ядро Mesosphère для потока
     * внутри svc НЕ отдаёт: GetThreadContext3 копирует только x19–x28 (остальные —
     * нули). Поэтому:
     *   - есть аргументы (не все нули) — ключ: svc + объект (x1 для 0x18/0x1A/0x1C,
     *     x0 для 0x34), место вызова неважно;
     *   - нулевые — ключ: svc + LR (место вызова обёртки) + x19 + x20. В одном
     *     месте вызова регистры распределены одинаково; в nnSdk 19.3.13 обёртка
     *     условной переменной держит адреса мьютекса и ключа именно в x19/x20
     *     (дизассемблер, nnSdk+0x1458e8). Совпало всё — почти наверняка один объект;
     *     разные объекты в одну группу так не попадут, а один объект из разных мест
     *     вызова — в разные (ошибка в безопасную сторону).
     */
    struct WaitKey {
        int           svc  = -1;     /* -1 — не ожидание объекта */
        bool          args = false;
        std::uint64_t lr   = 0;
        std::uint64_t a    = 0;
        std::uint64_t b    = 0;
    };

    inline WaitKey MakeWaitKey(int svc, const std::uint64_t (&x)[4], std::uint64_t lr,
                               std::uint64_t x19, std::uint64_t x20) {
        WaitKey k {};
        if (!IsWaitSvc(svc)) {
            return k;
        }
        k.svc  = svc;
        k.args = (x[0] | x[1] | x[2] | x[3]) != 0;
        if (k.args) {
            k.a = svc == 0x34 ? x[0] : x[1];
        } else {
            k.lr = lr;
            k.a  = x19;
            k.b  = x20;
        }
        return k;
    }

    inline bool SameWait(const WaitKey& p, const WaitKey& q) {
        return p.svc >= 0 && p.svc == q.svc && p.args == q.args && p.a == q.a && p.b == q.b &&
               (p.args || p.lr == q.lr);
    }

    /*
     * Что о потоке на svc ожидания пишет отчёт. Заполняется потоком
     * отчёта ПОСЛЕ снятия паузы (пауза не длиннее прежней). readable(addr, len) —
     * область доступна для чтения (в модуле — svcQueryMemory, право 0x06, оно и так
     * нужно сторожу); код по PC и 16 байт у ключа читаются только после неё.
     * Для 0x1A/0x1C/0x34: есть адрес ключа в аргументах — 16 байт вокруг него;
     * нет (нули Mesosphère) — вокруг x19 и x20 (кандидаты, см. WaitKey).
     */
    /* Регистры для снимка при подозрении: x0–x3 и x19–x28 (ядро у потока в svc отдаёт
       только x19–x28 — x0–x3 тогда нули). Номер регистра k-й ячейки — RegNo(k). */
    constexpr int RegDumpRegs = 14;
    inline int RegNo(int k) { return k < 4 ? k : k + 15; }

    struct WaitInfo {
        int           svc = -1;
        std::uint64_t reg[RegDumpRegs] = {};   /* x0–x3, x19–x28 */
        std::uint64_t x[4] = {};
        std::uint64_t x19 = 0, x20 = 0;
        std::uint64_t memAt[2] = {};      /* начало 16 байт (адрес & ~0xF) */
        unsigned char mem[2][16] = {};
        bool          memOk[2] = {};
    };

    inline bool SvcHasKeyMemory(int svc) { return svc == 0x1A || svc == 0x1C || svc == 0x34; }

    template <typename Readable>
    inline void FillWait(WaitInfo& w, std::uint64_t x0, std::uint64_t x1, std::uint64_t x2,
                         std::uint64_t x3, std::uint64_t x19, std::uint64_t x20, std::uint64_t pc,
                         Readable&& readable) {
        w = WaitInfo {};
        w.x[0] = x0; w.x[1] = x1; w.x[2] = x2; w.x[3] = x3;
        w.x19 = x19;
        w.x20 = x20;
        w.svc = SvcAtPc([&](std::uint64_t a, std::uint32_t* v) {
            if (!readable(a, 4)) {
                return false;
            }
            *v = *reinterpret_cast<const volatile std::uint32_t*>(static_cast<std::uintptr_t>(a));
            return true;
        }, pc);
        if (!SvcHasKeyMemory(w.svc)) {
            return;
        }
        const std::uint64_t key = SvcKeyAddr(w.svc, w.x);
        const std::uint64_t want[2] = {key != 0 ? key : x19, key != 0 ? 0 : x20};
        for (int k = 0; k < 2; ++k) {
            w.memAt[k] = want[k] & ~static_cast<std::uint64_t>(0xF);
            w.memOk[k] = want[k] != 0 && w.memAt[k] != 0 && readable(w.memAt[k], 16);
            for (int b = 0; w.memOk[k] && b < 16; ++b) {
                w.mem[k][b] = *reinterpret_cast<const volatile unsigned char*>(
                    static_cast<std::uintptr_t>(w.memAt[k] + b));
            }
        }
    }

    /* Группы «ждут один объект»: group[i] = 1.. для потоков, у которых есть хоть
       один соседний с тем же ключом, иначе 0. use[i] = false — поток не учитывать.
       Возвращает число групп (из двух потоков и больше). */
    inline int AssignWaitGroups(const WaitKey* k, const bool* use, int n, int* group) {
        for (int i = 0; i < n; ++i) {
            group[i] = 0;
        }
        int next = 0;
        for (int i = 0; i < n; ++i) {
            if (!use[i] || group[i] != 0 || k[i].svc < 0) {
                continue;
            }
            bool any = false;
            for (int j = i + 1; j < n; ++j) {
                if (use[j] && group[j] == 0 && SameWait(k[i], k[j])) {
                    if (!any) {
                        ++next;
                        group[i] = next;
                        any = true;
                    }
                    group[j] = next;
                }
            }
        }
        return next;
    }

    /* FillWait по массиву регистров контекста (g[i].x — x0..x28): плюс x0–x3 и x19–x28 в reg[]. */
    template <typename Gprs, typename Readable>
    inline void FillWaitRegs(WaitInfo& w, const Gprs& g, std::uint64_t pc, Readable&& readable) {
        FillWait(w, g[0].x, g[1].x, g[2].x, g[3].x, g[19].x, g[20].x, pc, readable);
        for (int k = 0; k < RegDumpRegs; ++k) {
            w.reg[k] = g[RegNo(k)].x;
        }
    }

    /* Имя потока в отчёте: «главный» (ячейка 0) или «пN». */
    inline void AddThreadRef(logs::Out& o, int i) {
        if (i == 0) {
            o.Add("главный");
            return;
        }
        o.Add("п");
        o.Dec(static_cast<std::uint64_t>(i));
    }

    /*
     * Строки ожидания под строкой потока (ничего, если поток не на svc из списка):
     *       ждёт: svc 0x1c WaitProcessWideKeyAtomic (…)  x0-x3=0 (…)  x19=… x20=…  объект W2
     *       память (16 байт, сырым hex): x19 @0x…: 00 11 …; x20 @0x…: не читается (…)
     * group — номер группы AssignWaitGroups (0 — один ждёт этот объект).
     */
    inline void AddWaitLines(logs::Out& o, const WaitInfo& w, int group) {
        const char* name = SvcWaitName(w.svc);
        if (name == nullptr) {
            return;
        }
        o.Add("      ждёт: svc ");
        AddHex(o, static_cast<std::uint64_t>(w.svc));
        o.Ch(' ');
        o.Add(name);
        if ((w.x[0] | w.x[1] | w.x[2] | w.x[3]) == 0) {
            o.Add("  x0-x3=0 (ядро не отдаёт аргументы svc ждущего потока)");
        } else {
            for (int k = 0; k < 4; ++k) {
                o.Add(k == 0 ? "  x0=" : k == 1 ? " x1=" : k == 2 ? " x2=" : " x3=");
                AddHex(o, w.x[k]);
            }
        }
        o.Add("  x19=");
        AddHex(o, w.x19);
        o.Add(" x20=");
        AddHex(o, w.x20);
        if (group != 0) {
            o.Add("  объект W");
            o.Dec(static_cast<std::uint64_t>(group));
        }
        o.Add("\r\n");
        if (!SvcHasKeyMemory(w.svc)) {
            return;
        }
        const bool args = SvcKeyAddr(w.svc, w.x) != 0;
        o.Add("      память (16 байт, сырым hex):");
        for (int k = 0; k < (args ? 1 : 2); ++k) {
            o.Add(args ? " ключ @" : k == 0 ? " x19 @" : "; x20 @");
            AddHex(o, w.memAt[k]);
            o.Add(": ");
            if (w.memOk[k]) {
                AddBytes(o, w.mem[k], 16);
            } else {
                o.Add("не читается (нет в доступной памяти)");
            }
        }
        o.Add("\r\n");
    }

    /* Таблица групп ожидания на N потоков: Set по каждому, Finish, Print. */
    template <std::size_t N>
    struct WaitGroups {
        WaitKey key[N];
        bool    use[N]   = {};
        int     group[N] = {};
        int     n      = 0;
        int     groups = 0;

        void Set(int i, bool on, const WaitInfo& w, std::uint64_t lr) {
            if (i < 0 || i >= static_cast<int>(N)) {
                return;
            }
            use[i] = on;
            key[i] = MakeWaitKey(w.svc, w.x, lr, w.x19, w.x20);
        }
        void Finish(int count) {
            n = count < static_cast<int>(N) ? count : static_cast<int>(N);
            groups = AssignWaitGroups(key, use, n, group);
        }
        int GroupOf(int i) const { return i >= 0 && i < n && i < static_cast<int>(N) ? group[i] : 0; }

        template <std::size_t M>
        void Print(logs::Out& o, const Modules<M>& mods) const {
            o.Add("--- ждут один объект (тот же svc и ключ; без аргументов svc — тот же svc, LR, x19 и x20; "
                  "главный — из последней выборки, остальные — из снимка) ---\r\n");
            for (int g = 1; g <= groups; ++g) {
                int first = -1, count = 0;
                for (int k = 0; k < n; ++k) {
                    if (group[k] == g) {
                        first = first < 0 ? k : first;
                        ++count;
                    }
                }
                if (first < 0) {
                    continue;
                }
                const WaitKey& w = key[first];
                o.Add("  W");
                o.Dec(static_cast<std::uint64_t>(g));
                o.Add(": svc ");
                AddHex(o, static_cast<std::uint64_t>(w.svc));
                if (w.args) {
                    o.Add(" ключ ");
                    AddHex(o, w.a);
                } else {
                    o.Add(" LR=");
                    AddAddr(o, mods, w.lr);
                    o.Add(" x19=");
                    AddHex(o, w.a);
                    o.Add(" x20=");
                    AddHex(o, w.b);
                }
                o.Add(" — потоков ");
                o.Dec(static_cast<std::uint64_t>(count));
                o.Ch(':');
                for (int k = 0; k < n; ++k) {
                    if (group[k] == g) {
                        o.Ch(' ');
                        AddThreadRef(o, k);
                    }
                }
                o.Add("\r\n");
            }
            if (groups == 0) {
                o.Add("  (нет: один и тот же объект не ждут два потока и больше)\r\n");
            }
        }
    };

    /*
     * РЕГИСТРЫ И ПАМЯТЬ ПО НИМ — только в цикле снимка всех потоков при подозрении
     * (раз на эпизод и не чаще FullSnapEvery), только для главного и потоков, что ждут
     * один объект с ним (его группа WaitGroups), не больше K потоков. Зачем: у The
     * Long Dark главный ждёт CPU-забор рендер-потока Unity — видны должны быть поля
     * объектов, на которые указывают регистры. По каждому из x0–x3, x19–x28 — 32 байта
     * с адреса из регистра, если [адрес, адрес+32) — в читаемой памяти данных/кучи
     * (isData — в модуле svcQueryMemory: права R и W, не Io; код и rodata не читаются);
     * иначе не читается и так и пишется. Память читается потоком отчёта уже после
     * снятия пауз — пауза потоков не длиннее прежней.
     */
    constexpr int RegDumpBytes = 32;

    struct RegDump {
        int           thread = -1;
        std::uint64_t reg[RegDumpRegs] = {};
        unsigned char mem[RegDumpRegs][RegDumpBytes] = {};
        bool          ok[RegDumpRegs] = {};
    };

    template <std::size_t K>
    struct RegDumps {
        RegDump       d[K];
        int           n    = 0;
        std::uint64_t tick = 0;
        bool          more = false;   /* в группе с главным потоков больше K */

        /* info(i) — WaitInfo потока i или nullptr (не выбран/не жив). */
        template <std::size_t N, typename Info, typename IsData>
        void Take(const WaitGroups<N>& wg, Info&& info, IsData&& isData, std::uint64_t now) {
            n    = 0;
            more = false;
            tick = now;
            const int g0 = wg.GroupOf(0);
            for (int i = 0; i < wg.n; ++i) {
                if (i != 0 && (g0 == 0 || wg.group[i] != g0)) {
                    continue;
                }
                const WaitInfo* w = info(i);
                if (w == nullptr) {
                    continue;
                }
                if (n >= static_cast<int>(K)) {
                    more = true;
                    break;
                }
                RegDump& r = d[n++];
                r = RegDump {};
                r.thread = i;
                for (int k = 0; k < RegDumpRegs; ++k) {
                    r.reg[k] = w->reg[k];
                    r.ok[k]  = r.reg[k] != 0 && r.reg[k] + RegDumpBytes > r.reg[k] &&
                               isData(r.reg[k], static_cast<std::uint64_t>(RegDumpBytes));
                    for (int b = 0; r.ok[k] && b < RegDumpBytes; ++b) {
                        r.mem[k][b] = *reinterpret_cast<const volatile unsigned char*>(
                            static_cast<std::uintptr_t>(r.reg[k] + b));
                    }
                }
            }
        }

        /* 32 байта — четыре 64-битных слова (LE), как указатели читаются глазами. */
        template <std::size_t M>
        void Print(logs::Out& o, const Modules<M>& mods, std::uint64_t start) const {
            if (n == 0) {
                return;
            }
            o.Add("--- регистры и память по ним (снимок при подозрении на +");
            AddSeconds(o, tick >= start ? tick - start : 0);
            o.Add(" с; главный и ждущие один объект с ним; 32 байта по адресу из регистра — "
                  "только из памяти данных/кучи) ---\r\n");
            for (int t = 0; t < n; ++t) {
                const RegDump& r = d[t];
                o.Add("  ");
                AddThreadRef(o, r.thread);
                o.Add(":\r\n");
                for (int k = 0; k < RegDumpRegs; ++k) {
                    o.Add("    x");
                    o.Dec(static_cast<std::uint64_t>(RegNo(k)));
                    o.Add(RegNo(k) < 10 ? " = " : "= ");
                    if (mods.Find(r.reg[k]) != nullptr) {
                        AddAddr(o, mods, r.reg[k]);
                    } else {
                        AddHex(o, r.reg[k]);
                    }
                    if (r.ok[k]) {
                        o.Add("  [");
                        for (int q = 0; q < RegDumpBytes / 8; ++q) {
                            std::uint64_t v = 0;
                            for (int b = 7; b >= 0; --b) {
                                v = (v << 8) | r.mem[k][q * 8 + b];
                            }
                            o.Add(q == 0 ? "" : " ");
                            AddHex(o, v);
                        }
                        o.Ch(']');
                    } else if (r.reg[k] != 0) {
                        o.Add("  (не данные/куча — память не читается)");
                    }
                    o.Add("\r\n");
                }
            }
            if (more) {
                o.Add("  (в группе с главным потоков больше — показаны первые)\r\n");
            }
        }
    };

    /* ------------------------------------------------------------------ */
    /* СТРОКА СОБЫТИЯ                                                      */
    /* ------------------------------------------------------------------ */
    /*
     * Подробная строка первого журнала — ПРЕЖНИЙ формат (его разбирает
     * приложение, platform/src/diag_report.cpp: строка с '#' и « подменено »,
     * «успех, файл взят с SD», «причина:»):
     *   #N  подменено ДА  mode=0x1(Read) <путь>  ->  <путь на SD>  = успех, файл взят с SD
     * Короткая строка кольца начинается с пробелов и «подменено» не содержит —
     * приложение не посчитает её второй раз.
     * sdPath — путь на SD для подменённого открытия (nullptr — не печатать).
     */
    inline void FormatOpenDetailed(logs::Out& o, const Event& e, const char* sdPath) {
        o.Ch('#');
        o.Dec(e.number);
        o.Add(e.redirected ? "  подменено ДА  " : "  подменено НЕТ ");
        o.Add("mode=");
        AddHex(o, static_cast<std::uint32_t>(e.mode));
        o.Add(nxr::IsRedirectableMode(e.mode) ? "(Read) " : "(НЕ Read) ");
        o.Add(e.path);
        if (e.redirected) {
            o.Add("  ->  ");
            o.Add(sdPath != nullptr ? sdPath : "(путь на SD)");
            if (e.result == 0) {
                o.Add("  = успех, файл взят с SD");
            } else {
                o.Add("  = ошибка ");
                AddHex(o, e.result);
                o.Add(", отдан оригинал из romfs; причина: ");
                o.Add(nxr::SkipReasonText(nxr::SkipReason::NotOnSd));
            }
        } else {
            o.Add("  = причина: ");
            o.Add(nxr::SkipReasonText(static_cast<nxr::SkipReason>(e.reason)));
        }
    }

    inline void FormatMount(logs::Out& o, const Event& e) {
        o.Add(e.kind == KindUnmount ? "Unmount" : "MountRom");
        o.Add("(\"");
        o.Add(e.path);
        o.Add("\")");
        if (e.kind == KindMount) {
            o.Add(" = ");
            if (e.result == 0) {
                o.Add("успех");
            } else {
                o.Add("ошибка ");
                AddHex(o, e.result);
            }
            o.Add(e.remembered ? "; имя в реестре romfs игры" : "; имя НЕ в реестре");
        }
    }

    /*
     * Запуск своей программы игрой — nn::oe::ExecuteProgram(index, param, size) (The Long
     * Dark импортирует его; гипотеза — при выборе сюжета игра запускает другую свою
     * программу, на которой нашей подмены нет). После вызова процесс игры завершается,
     * поэтому событие пишется в файл сразу, из хука (main.cpp, diag::NoteExec).
     * since — тиков от начала отчёта (~0 — не печатать время).
     */
    inline void FormatExec(logs::Out& o, int index, std::uint64_t size, std::uint64_t since) {
        o.Add("ExecuteProgram: игра запускает свою программу index ");
        o.Dec(static_cast<std::uint64_t>(index < 0 ? 0 : index));
        if (index < 0) {
            o.Add(" (отрицательный: ");
            AddHex(o, static_cast<std::uint32_t>(index));
            o.Ch(')');
        }
        o.Add(" (размер параметра ");
        o.Dec(size);
        o.Ch(')');
        if (since != ~0ull) {
            o.Add(" на +");
            AddSeconds(o, since);
            o.Add(" с от начала отчёта; дальше процесс игры завершается");
        }
    }

    /*
     * Короткая строка кольца: "  +12.345 с  п3  OpenFile #61 R SD:нет  rom:/…".
     * start — тик начала отчёта; thread — индекс потока (-1 — не узнан,
     * 0 — главный).
     */
    inline void FormatShort(logs::Out& o, const Event& e, std::uint64_t start, int thread) {
        o.Add("  +");
        AddSeconds(o, e.tick >= start ? e.tick - start : 0);
        o.Add(" с  ");
        if (thread == 0) {
            o.Add("главный ");
        } else if (thread > 0) {
            o.Add("п");
            o.Dec(static_cast<std::uint64_t>(thread));
            o.Ch(' ');
        } else {
            o.Add("п? ");
        }
        switch (e.kind) {
            case KindOpen:
            case KindEarly:
                o.Add(e.kind == KindEarly ? "OpenFile(до затвора) " : "OpenFile ");
                if (e.number != 0) {
                    o.Ch('#');
                    o.Dec(e.number);
                    o.Ch(' ');
                }
                o.Add(nxr::IsRedirectableMode(e.mode) ? "R " : "W ");
                if (e.kind == KindOpen) {
                    if (e.redirected) {
                        o.Add(e.result == 0 ? "SD:взят " : "SD:нет ");
                    } else {
                        o.Add("SD:- ");
                    }
                }
                o.Add(e.path);
                break;
            case KindMount:
            case KindUnmount:
                FormatMount(o, e);
                break;
            case KindExec:
                FormatExec(o, static_cast<int>(e.number), e.result, ~0ull);
                break;
            default:
                o.Add("(пустое событие)");
                break;
        }
    }

}  // namespace nxr::watch
