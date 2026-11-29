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
 * nn::os::StartThread (Threads), решение «стоит / идёт» по выборкам PC и LR
 * (Track, Hang), когда снимать все потоки (FullSnap), разбор цепочки кадров по fp (WalkFrames), поиск поля
 * дескриптора в nn::os::ThreadType самопроверкой (FindHandleOffset), адрес как
 * «модуль+смещение» (Modules, AddAddr) и строка события (FormatEvent). Всё это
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

    /* Сколько поток должен простоять (PC и LR не меняются), чтобы это стало
       «подозрением на зависание». */
    constexpr std::uint64_t HangTicks = 10 * TickHz;

    struct Track {
        std::uint64_t pc      = 0;
        std::uint64_t lr      = 0;
        std::uint64_t since   = 0;   /* тик выборки, с которой PC и LR те же */
        std::uint64_t last    = 0;   /* тик последней выборки                */
        std::uint32_t samples = 0;
        bool          have    = false;
    };

    inline void Sample(Track& t, std::uint64_t pc, std::uint64_t lr, std::uint64_t now) {
        if (!t.have || t.pc != pc || t.lr != lr) {
            t.pc    = pc;
            t.lr    = lr;
            t.since = now;
            t.have  = true;
        }
        t.last = now;
        ++t.samples;
    }

    /* Сколько тиков PC и LR не менялись (по выборкам). */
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
    constexpr std::uint64_t FullSnapEvery = 30 * TickHz;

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

    struct Module {
        std::uint64_t base;
        std::uint64_t end;      /* конец кода (адрес возврата/PC — только код) */
        char          name[24];
    };

    template <std::size_t N>
    struct Modules {
        Module m[N];
        int    n = 0;

        void Clear() { n = 0; }

        /* name/len — имя из rodata (может быть nullptr/0 — тогда «модуль#k»). */
        void Add(std::uint64_t base, std::uint64_t end, const char* name, std::uint32_t len) {
            if (n >= static_cast<int>(N)) {
                return;
            }
            Module& x = m[n];
            x.base = base;
            x.end  = end;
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
            default:
                o.Add("(пустое событие)");
                break;
        }
    }

}  // namespace nxr::watch
