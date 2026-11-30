/*
 * watch_test.cpp — хост-тест «где игра встала» (src/nxr_watch.hpp): кольцо
 * последних событий, первый журнал, таблица потоков, сторож зависания.
 *
 * Copyright (c) 2026, участники проекта nxredirect. GNU GPL версии 2.
 *
 * Что доказывается на ПК, без консоли:
 *   1. путь события хранится с хвостом и всегда завершён нулём;
 *   2. КОЛЬЦО: последние N событий читаются по номеру; перезаписанное не
 *      выдаётся за своё; при 4 писателях и читателе одновременно ни одна
 *      прочитанная запись не «склеена» из двух (seqlock);
 *   3. ПЕРВЫЙ ЖУРНАЛ: при параллельной записи заняты ровно N ячеек, каждая
 *      целая, лишние сосчитаны;
 *   4. таблица потоков: повтор указателя не занимает ячейку, переполнение
 *      считается;
 *   5. СТОРОЖ: «стоит» — только после 10 с без смены PC и LR (по выборкам),
 *      смена любого из них сбрасывает; эпизод подозрения открывается и
 *      закрывается с длиной; без главного потока — «не знаем», а не «идёт»;
 *   6. цепочка кадров по fp не выходит за стек и не зацикливается;
 *   7. дескриптор в ThreadType находится самопроверкой, мимо псевдодескриптора
 *      и чужого потока;
 *   8. адрес — «модуль+смещение», вне модулей — как есть;
 *   9. подробная строка открытия — ПРЕЖНИЙ формат (его разбирает приложение),
 *      короткая строка кольца приложением как открытие не считается;
 *  5б. снимок всех потоков — только при подозрении, второй — через 10 с;
 *  5в. сигнатура «стоит» — PC, LR и 4 верхних кадра: одинаковые PC/LR при разных
 *      кадрах — не «стоит»; одна выборка — «первая выборка», а не «0.000 с»;
 *  11. GNU build-id модуля любой длины (16 байт у Unity-игр), с конца окна;
 *  12. svc ожидания по PC/PC-4, 16 байт у ключа только из доступной памяти,
 *      группы «ждут один объект»;
 *  13. регистры x0–x3, x19–x28 и 32 байта по каждому — только главный и его
 *      группа, только из памяти данных/кучи;
 *  14. событие nn::oe::ExecuteProgram — строка в файл и строка кольца.
 * Плюс «затвор нуля»: тест, не выполнивший проверок, — красный. Негативные
 * пробы (испорченные копии заголовка) — в run_watchtest.sh.
 *
 * Сборка: g++ -std=c++20 -O2 -Wall -Wextra -pthread -o watch_test watch_test.cpp -I.
 * (рядом nxr_watch.hpp, nxr_logs.hpp, nxr_path.hpp). Код возврата: 0 — зелено.
 */

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "nxr_watch.hpp"

static int g_Checks = 0;
static int g_Failed = 0;

static void Expect(bool cond, const char* what, const std::string& detail = "") {
    ++g_Checks;
    if (cond) {
        std::printf("  ok   %s\n", what);
    } else {
        ++g_Failed;
        std::printf("  FAIL %s %s\n", what, detail.c_str());
    }
}

using nxr::watch::Event;
constexpr std::uint64_t S = nxr::watch::TickHz;   /* одна секунда в тиках */

/* ------------------------------------------------------------------ */
static void TestCopyPath() {
    std::printf("[1] путь события\n");
    char buf[nxr::watch::PathMax];
    Expect(!nxr::watch::CopyPath(buf, "rom:/Data/a.bin") && std::strcmp(buf, "rom:/Data/a.bin") == 0,
           "короткий путь — целиком");
    std::string exact(nxr::watch::PathMax - 1, 'x');
    Expect(!nxr::watch::CopyPath(buf, exact.c_str()) && std::strlen(buf) == exact.size(),
           "путь ровно на предел — целиком");
    std::string longp = "rom:/" + std::string(400, 'd') + "/EP01_PRO_02_01.mp4";
    const bool cut = nxr::watch::CopyPath(buf, longp.c_str());
    const std::string got(buf);
    Expect(cut && got.size() == nxr::watch::PathMax - 1, "длинный путь обрезан до предела",
           std::to_string(got.size()));
    const std::string tail = "/EP01_PRO_02_01.mp4";
    Expect(got.rfind("...", 0) == 0 && got.size() > tail.size() &&
           got.compare(got.size() - tail.size(), tail.size(), tail) == 0,
           "у длинного пути сохранён ХВОСТ (имя файла) и приставка «...»", got.substr(0, 8));
    Expect(!nxr::watch::CopyPath(buf, nullptr) && std::strcmp(buf, "(nullptr)") == 0, "nullptr");
}

/* ------------------------------------------------------------------ */
/* Событие с самопроверкой: путь — текст из number и thread. */
static void FillChecked(Event& e, std::uint64_t thread, std::uint32_t number) {
    e = Event {};
    e.thread = thread;
    e.number = number;
    e.kind   = nxr::watch::KindOpen;
    e.mode   = 1;
    std::snprintf(e.path, sizeof(e.path), "rom:/t%llu/n%u/%0120u",
                  static_cast<unsigned long long>(thread), number, number);
}
static bool Consistent(const Event& e) {
    char want[nxr::watch::PathMax];
    std::snprintf(want, sizeof(want), "rom:/t%llu/n%u/%0120u",
                  static_cast<unsigned long long>(e.thread), e.number, e.number);
    return std::strcmp(want, e.path) == 0;
}

static nxr::watch::Ring<16> g_SmallRing {};
static nxr::watch::Ring<128> g_BigRing {};

static void TestRing() {
    std::printf("[2] кольцо\n");
    for (std::uint32_t i = 1; i <= 10; ++i) {
        g_SmallRing.Push([&](Event& e) { FillChecked(e, 7, i); });
    }
    Event e {};
    bool all = true;
    for (std::uint64_t i = 0; i < 10; ++i) {
        all = all && g_SmallRing.Read(i, &e) && e.number == i + 1 && Consistent(e);
    }
    Expect(all && g_SmallRing.Head() == 10 && g_SmallRing.Oldest(10) == 0,
           "10 событий в кольце на 16 — все читаются по номеру");
    for (std::uint32_t i = 11; i <= 40; ++i) {
        g_SmallRing.Push([&](Event& ev) { FillChecked(ev, 7, i); });
    }
    const std::uint64_t head = g_SmallRing.Head();
    Expect(head == 40 && g_SmallRing.Oldest(head) == 24, "после 40 событий в кольце — номера 24..39");
    Expect(!g_SmallRing.Read(3, &e), "перезаписанное событие (номер 3) не выдаётся за своё");
    Expect(!g_SmallRing.Read(23, &e), "номер 23 тоже перезаписан (ячейка занята номером 39)");
    all = true;
    for (std::uint64_t i = 24; i < 40; ++i) {
        all = all && g_SmallRing.Read(i, &e) && e.number == i + 1 && Consistent(e);
    }
    Expect(all, "последние 16 — целые и по порядку");
    Expect(!g_SmallRing.Read(40, &e), "ещё не записанный номер не читается");
    Expect(g_SmallRing.m_Dropped.load() == 0, "в одном потоке ничего не пропущено");

    /* Писатель прерван посреди записи, остальные ушли на круг вперёд: тот,
       кто попал в ту же ячейку, её не трогает (пропуск), прерванный дописывает. */
    std::uint64_t idxA = 0, idxB = 0;
    idxA = g_SmallRing.Push([&](Event& ev) {
        FillChecked(ev, 1, 1000);
        for (int k = 0; k < 16; ++k) {
            const std::uint64_t i = g_SmallRing.Push([&](Event& x) { FillChecked(x, 2, 2000u + k); });
            if (k == 15) {
                idxB = i;
            }
        }
        std::strcpy(ev.path + 10, "");   /* портим «середину» — и восстанавливаем ниже */
        FillChecked(ev, 1, 1000);
    });
    Expect((idxB & 15) == (idxA & 15), "второй писатель попал в ту же ячейку (на круг вперёд)");
    Expect(g_SmallRing.m_Dropped.load() == 1, "его событие пропущено и сосчитано",
           std::to_string(g_SmallRing.m_Dropped.load()));
    Expect(g_SmallRing.Read(idxA, &e) && e.number == 1000 && Consistent(e),
           "прерванный писатель дописал своё событие целиком");
    Expect(!g_SmallRing.Read(idxB, &e), "пропущенное событие не читается");

    /* Параллельно: 4 писателя по 200 000 событий, читатель всё время читает. */
    std::atomic<bool> stop {false};
    std::atomic<std::uint64_t> reads {0}, torn {0};
    std::thread reader([&] {
        Event x {};
        while (!stop.load()) {
            const std::uint64_t h = g_BigRing.Head();
            for (std::uint64_t i = g_BigRing.Oldest(h); i < h; ++i) {
                if (g_BigRing.Read(i, &x)) {
                    reads.fetch_add(1);
                    if (!Consistent(x)) {
                        torn.fetch_add(1);
                    }
                }
            }
        }
    });
    std::vector<std::thread> writers;
    for (int t = 0; t < 4; ++t) {
        writers.emplace_back([t] {
            for (std::uint32_t i = 1; i <= 200000; ++i) {
                g_BigRing.Push([&](Event& ev) { FillChecked(ev, static_cast<std::uint64_t>(t + 1), i); });
            }
        });
    }
    for (auto& w : writers) {
        w.join();
    }
    stop.store(true);
    reader.join();
    Expect(g_BigRing.Head() == 800000, "4 писателя: номер событий без потерь (800 000)",
           std::to_string(g_BigRing.Head()));
    Expect(reads.load() > 0 && torn.load() == 0,
           "параллельное чтение: ни одной склеенной записи",
           "прочитано " + std::to_string(reads.load()) + ", склеено " + std::to_string(torn.load()));
    all = true;
    for (std::uint64_t i = 800000 - 128; i < 800000; ++i) {
        all = all && g_BigRing.Read(i, &e) && Consistent(e);
    }
    Expect(all, "после записи последние 128 читаются целиком");
}

/* ------------------------------------------------------------------ */
static nxr::watch::FirstLog<60> g_First {};

static void TestFirstLog() {
    std::printf("[3] первый журнал\n");
    std::vector<std::thread> w;
    for (int t = 0; t < 8; ++t) {
        w.emplace_back([t] {
            for (std::uint32_t i = 1; i <= 50; ++i) {
                g_First.Put([&](Event& e) { FillChecked(e, static_cast<std::uint64_t>(t + 1), i); });
            }
        });
    }
    for (auto& x : w) {
        x.join();
    }
    bool all = true;
    for (std::size_t k = 0; k < 60; ++k) {
        all = all && g_First.Ready(k) && Consistent(g_First.At(k));
    }
    Expect(all, "все 60 ячеек готовы и целые");
    Expect(!g_First.Ready(60), "61-й ячейки нет");
    Expect(g_First.m_Dropped.load() == 400 - 60, "лишние сосчитаны (340)",
           std::to_string(g_First.m_Dropped.load()));
}

/* ------------------------------------------------------------------ */
static nxr::watch::Threads<4> g_Threads {};

static void TestThreads() {
    std::printf("[4] таблица потоков\n");
    Expect(g_Threads.Add(0) == -1, "пустой указатель не записывается");
    Expect(g_Threads.Add(0x1000) == 0, "главный — ячейка 0");
    Expect(g_Threads.Add(0x2000) == 1 && g_Threads.Add(0x1000) == 0 && g_Threads.Count() == 2,
           "повтор указателя ячейку не занимает");
    g_Threads.Add(0x3000);
    g_Threads.Add(0x4000);
    Expect(g_Threads.Add(0x5000) == -1 && g_Threads.m_Dropped.load() == 1 && g_Threads.Count() == 4,
           "переполнение сосчитано, Count не больше ёмкости");
    Expect(g_Threads.IndexOf(0x3000) == 2 && g_Threads.IndexOf(0x9999) == -1 && g_Threads.IndexOf(0) == -1,
           "поиск индекса по указателю");
}

/* ------------------------------------------------------------------ */
static void TestWatchdog() {
    std::printf("[5] сторож\n");
    using nxr::watch::Track;
    using nxr::watch::State;
    Track t;
    nxr::watch::Hang h;
    Expect(h.Update(false, t, 0) == State::Unknown, "без главного потока — «не знаем»");
    std::uint64_t now = 100 * S;
    nxr::watch::Sample(t, 0x1000, 0x2000, 0, now);
    Expect(!nxr::watch::IsStuck(t) && h.Update(true, t, 0) == State::Running,
           "одна выборка — не зависание");
    for (int k = 1; k <= 4; ++k) {   /* 8 с */
        now += 2 * S;
        nxr::watch::Sample(t, 0x1000, 0x2000, 0, now);
    }
    Expect(!nxr::watch::IsStuck(t) && h.Update(true, t, 5) == State::Running,
           "8 с без изменений — ещё не подозрение");
    now += 2 * S;
    nxr::watch::Sample(t, 0x1000, 0x2000, 0, now);
    Expect(nxr::watch::StillTicks(t) == 10 * S, "стоит ровно 10 с", std::to_string(nxr::watch::StillTicks(t)));
    Expect(h.Update(true, t, 7) == State::Suspect && h.active && h.episodes == 1 &&
           h.since == 100 * S && h.opensAt == 7,
           "10 с — подозрение, эпизод открыт с начала стояния");
    now += 2 * S;
    nxr::watch::Sample(t, 0x1000, 0x2000, 0, now);
    Expect(h.Update(true, t, 9) == State::Suspect && h.episodes == 1, "продолжение — тот же эпизод");
    now += 2 * S;
    nxr::watch::Sample(t, 0x1000, 0x2004, 0, now);   /* сменился только LR */
    Expect(!nxr::watch::IsStuck(t) && nxr::watch::StillTicks(t) == 0, "смена LR сбрасывает");
    Expect(h.Update(true, t, 9) == State::Running && !h.active && h.lastLen == 14 * S &&
           h.lastEnd == now,
           "поток пошёл — эпизод закрыт, длина 14 с", std::to_string(h.lastLen / S));
    now += 2 * S;
    nxr::watch::Sample(t, 0x1004, 0x2004, 0, now);   /* сменился PC */
    Expect(nxr::watch::StillTicks(t) == 0, "смена PC сбрасывает");

    Track a[3];
    bool alive[3] = {true, true, false};
    for (int k = 0; k <= 5; ++k) {
        nxr::watch::Sample(a[0], 1, 2, 0, k * 2 * S);
        nxr::watch::Sample(a[1], 3, 4, 0, k * 2 * S);
    }
    Expect(nxr::watch::AllStuck(a, alive, 3), "все живые стоят 10 с — «все потоки стоят»");
    nxr::watch::Sample(a[1], 5, 4, 0, 12 * S);
    Expect(!nxr::watch::AllStuck(a, alive, 3), "один пошёл — уже не «все»");
    bool none[3] = {false, false, false};
    Expect(!nxr::watch::AllStuck(a, none, 3), "без живых потоков — не «все стоят»");
}

/* ------------------------------------------------------------------ */
/*
 * Цикл сторожа как в main.cpp (diag::Cycle): каждые 2 с — выборка главного
 * потока, решение Hang, и только если FullSnap::Want — пауза остальных.
 * Главный идёт (PC меняется) или стоит по сценарию; считаем паузы.
 */
struct Sim {
    nxr::watch::Track   main;
    nxr::watch::Hang    hang;
    nxr::watch::FullSnap full;
    std::uint64_t now = 0;
    std::uint64_t mainPauses = 0, otherPauses = 0;
    std::uint64_t pc = 0x1000;
    static constexpr int Others = 20;

    void Step(bool mainMoves) {
        now += 2 * S;
        if (mainMoves) {
            pc += 4;
        }
        ++mainPauses;
        nxr::watch::Sample(main, pc, 0x2000, 0, now);
        const nxr::watch::State st = hang.Update(true, main, 0);
        if (full.Want(st, hang, now)) {
            otherPauses += Others;
            full.Taken(hang, now);
        }
    }
};

static void TestFullSnap() {
    std::printf("[5б] снимок всех потоков — только при подозрении\n");
    Sim s;
    for (int k = 0; k < 300; ++k) {   /* 10 минут нормальной игры */
        s.Step(true);
    }
    Expect(s.otherPauses == 0 && s.full.taken == 0 && s.mainPauses == 300,
           "в норме (10 мин) пауз других потоков — ноль, главного — раз в 2 с",
           std::to_string(s.otherPauses));
    for (int k = 0; k < 4; ++k) {     /* стоит 8 с — ещё не подозрение */
        s.Step(false);
    }
    Expect(s.otherPauses == 0, "8 с стояния — других не трогаем");
    s.Step(false);                    /* 10 с — подозрение */
    Expect(s.full.taken == 1 && s.otherPauses == Sim::Others,
           "первый цикл подозрения — один снимок всех");
    for (int k = 0; k < 4; ++k) {     /* ещё 8 с того же эпизода */
        s.Step(false);
    }
    Expect(s.full.taken == 1, "в пределах 10 с — второго снимка нет", std::to_string(s.full.taken));
    s.Step(false);                    /* 10 с от первого снимка (20 с стояния) */
    Expect(s.full.taken == 2 && s.otherPauses == 2u * Sim::Others,
           "эпизод длится 10 с после первого снимка — второй снимок", std::to_string(s.full.taken));
    for (int k = 0; k < 4; ++k) {     /* ещё 8 с */
        s.Step(false);
    }
    Expect(s.full.taken == 2, "и снова не чаще раза в 10 с", std::to_string(s.full.taken));
    s.Step(false);
    Expect(s.full.taken == 3, "третий — через 10 с после второго", std::to_string(s.full.taken));
    s.Step(true);                     /* пошёл */
    for (int k = 0; k < 100; ++k) {
        s.Step(true);
    }
    Expect(s.full.taken == 3 && s.otherPauses == 3u * Sim::Others,
           "после эпизода снова ни одной паузы других");
    for (int k = 0; k < 5; ++k) {     /* новый эпизод */
        s.Step(false);
    }
    Expect(s.full.taken == 4 && s.full.episode == 2, "новый эпизод — сразу снимок",
           std::to_string(s.full.taken));
    nxr::watch::FullSnap f;
    nxr::watch::Hang h;
    Expect(!f.Want(nxr::watch::State::Running, h, 1000 * S) &&
           !f.Want(nxr::watch::State::Unknown, h, 1000 * S),
           "«идёт» и «не знаем» — снимка нет");
}

/* ------------------------------------------------------------------ */
/* Подставной main.npdm: META + ACI0 + ACID, в каждой — слова маски вызовов. */
static void Put32(std::vector<unsigned char>& b, std::size_t off, std::uint32_t v) {
    if (b.size() < off + 4) {
        b.resize(off + 4);
    }
    for (int i = 0; i < 4; ++i) {
        b[off + i] = static_cast<unsigned char>(v >> (8 * i));
    }
}
static std::uint32_t SvcWord(int group, std::uint32_t mask) {
    return (static_cast<std::uint32_t>(group) << 29) | ((mask & 0xFFFFFF) << 5) | 0x0F;
}
/* Маска групп 0..3 из списка номеров. */
static std::vector<std::uint32_t> Words(const std::vector<int>& svcs) {
    std::uint32_t m[8] = {};
    for (int s : svcs) {
        m[s / 24] |= 1u << (s % 24);
    }
    std::vector<std::uint32_t> w;
    for (int g = 0; g < 8; ++g) {
        if (m[g] != 0) {
            w.push_back(SvcWord(g, m[g]));
        }
    }
    w.push_back(0x0000003Fu);   /* посторонняя возможность — не маска вызовов */
    return w;
}
static std::vector<unsigned char> FakeNpdm(const std::vector<int>& aci, const std::vector<int>& acid) {
    std::vector<unsigned char> b(0x80, 0);
    b[0] = 'M'; b[1] = 'E'; b[2] = 'T'; b[3] = 'A';
    const auto wa = Words(aci), wd = Words(acid);
    const std::size_t aciOff = 0x80, aciSize = 0x40 + wa.size() * 4;
    const std::size_t acdOff = aciOff + ((aciSize + 0xF) & ~std::size_t(0xF));
    const std::size_t acdSize = 0x240 + wd.size() * 4;
    b.resize(acdOff + acdSize, 0);
    Put32(b, 0x70, aciOff); Put32(b, 0x74, aciSize); Put32(b, 0x78, acdOff); Put32(b, 0x7C, acdSize);
    b[aciOff] = 'A'; b[aciOff + 1] = 'C'; b[aciOff + 2] = 'I'; b[aciOff + 3] = '0';
    Put32(b, aciOff + 0x30, 0x40); Put32(b, aciOff + 0x34, wa.size() * 4);
    for (std::size_t i = 0; i < wa.size(); ++i) Put32(b, aciOff + 0x40 + i * 4, wa[i]);
    b[acdOff + 0x200] = 'A'; b[acdOff + 0x201] = 'C'; b[acdOff + 0x202] = 'I'; b[acdOff + 0x203] = 'D';
    Put32(b, acdOff + 0x230, 0x240); Put32(b, acdOff + 0x234, wd.size() * 4);
    for (std::size_t i = 0; i < wd.size(); ++i) Put32(b, acdOff + 0x240 + i * 4, wd[i]);
    return b;
}

static const char* g_GameNpdm = nullptr;

static void TestNpdm() {
    std::printf("[10] права на svc из main.npdm\n");
    nxr::watch::SvcRights r;
    std::vector<int> std50;
    for (int s = 1; s <= 0x29; ++s) std50.push_back(s);
    for (int s : {0x2C, 0x2D, 0x2F, 0x32, 0x33, 0x34, 0x35, 0x36, 0x5F}) std50.push_back(s);
    auto full = FakeNpdm(std50, std50);
    Expect(nxr::watch::ParseNpdmSvc(full.data(), full.size(), &r) && r.Has(0x25) && r.Has(0x32) &&
           r.Has(0x33) && r.Has(0x5F) && !r.Has(0x74) && !r.Has(0x30),
           "подставной npdm с обычными правами игры: 0x25/0x32/0x33 есть, 0x74 и 0x30 нет");
    std::vector<int> no32;
    for (int s : std50) if (s != 0x32 && s != 0x33) no32.push_back(s);
    auto bare = FakeNpdm(no32, no32);
    Expect(nxr::watch::ParseNpdmSvc(bare.data(), bare.size(), &r) && !r.Has(0x32) && !r.Has(0x33) && r.Has(0x25),
           "подставной npdm без 0x32/0x33: прав нет — сторож не запустится");
    auto half = FakeNpdm(std50, no32);
    Expect(nxr::watch::ParseNpdmSvc(half.data(), half.size(), &r) && !r.Has(0x32),
           "в ACI0 есть, в ACID нет — права нет");
    auto bad = full;
    bad[0] = 'X';
    Expect(!nxr::watch::ParseNpdmSvc(bad.data(), bad.size(), &r) && !r.Has(0x32), "не META — не разобран, прав нет");
    auto cut = full;
    cut.resize(0x100);
    Expect(!nxr::watch::ParseNpdmSvc(cut.data(), cut.size(), &r) && !r.Has(0x25), "обрезанный файл — не разобран");
    auto wild = full;
    Put32(wild, 0x80 + 0x34, 0x7FFFFFF0u);   /* размер подблока за файлом */
    Expect(!nxr::watch::ParseNpdmSvc(wild.data(), wild.size(), &r), "подблок за пределами секции — не разобран");

    char path[128];
    const char* pre = "nxrsd:/atmosphere/contents/01007A700A87C000/files/";
    const std::size_t n = nxr::watch::MainNpdmPath(path, sizeof(path), pre, std::strlen(pre));
    Expect(n != 0 && std::string(path) == "nxrsd:/atmosphere/contents/01007A700A87C000/exefs/main.npdm",
           "путь main.npdm из префикса мода", path);
    Expect(nxr::watch::MainNpdmPath(path, sizeof(path), "nxrsd:/x/", 9) == 0, "чужой префикс — 0");

    /* Настоящий main.npdm игры (The Long Dark) — обязателен: без него проверка
       прав на живых данных не сделана, и тест красный. */
    if (g_GameNpdm == nullptr) {
        Expect(false, "настоящий main.npdm игры: не задан (NXR_GAME_NPDM или аргумент)");
        return;
    }
    std::FILE* f = std::fopen(g_GameNpdm, "rb");
    std::vector<unsigned char> raw;
    if (f != nullptr) {
        unsigned char buf[4096];
        std::size_t k;
        while ((k = std::fread(buf, 1, sizeof(buf), f)) > 0) raw.insert(raw.end(), buf, buf + k);
        std::fclose(f);
    }
    Expect(nxr::watch::ParseNpdmSvc(raw.data(), raw.size(), &r) && r.Has(0x25) && r.Has(0x32) && r.Has(0x33) &&
           r.Has(0x29) && !r.Has(0x74) && !r.Has(0x75),
           "настоящий main.npdm игры: 0x25/0x32/0x33/0x29 есть, 0x74/0x75 (их добавляет установка) нет",
           g_GameNpdm);
    int count = 0;
    for (int s = 0; s < nxr::watch::SvcMax; ++s) count += r.Has(s) ? 1 : 0;
    Expect(count == 50, "у настоящего npdm 50 разрешённых вызовов (как у npdm_syscalls.py)", std::to_string(count));
}

/* ------------------------------------------------------------------ */
static void TestFrames() {
    std::printf("[6] цепочка кадров\n");
    /* Стек 0x1000..0x1100: кадры 0x1010 -> 0x1040 -> 0x1080 -> 0 */
    std::uint64_t mem[0x40] = {};
    const std::uint64_t base = 0x1000;
    auto at = [&](std::uint64_t a) -> std::uint64_t& { return mem[(a - base) / 8]; };
    at(0x1010) = 0x1040; at(0x1018) = 0xA0;
    at(0x1040) = 0x1080; at(0x1048) = 0xB0;
    at(0x1080) = 0;      at(0x1088) = 0xC0;
    /* За верхней границей стека (0x1100) лежит «правдоподобный» кадр: без
       проверки границ обход взял бы его четвёртым. */
    at(0x10F8) = 0x1180; at(0x1100) = 0xD0;
    bool outside = false;
    auto rd = [&](std::uint64_t a, std::uint64_t* v) {
        if (a < base || a + 8 > base + sizeof(mem)) {
            outside = true;
            return false;
        }
        *v = at(a);
        return true;
    };
    std::uint64_t out[8];
    int n = nxr::watch::WalkFrames(rd, 0x1010, 0x1000, 0x1100, out, 8);
    Expect(n == 3 && out[0] == 0xA0 && out[1] == 0xB0 && out[2] == 0xC0 && !outside,
           "три кадра по цепочке", std::to_string(n));
    at(0x1080) = 0x1040;   /* петля назад */
    n = nxr::watch::WalkFrames(rd, 0x1010, 0x1000, 0x1100, out, 8);
    Expect(n == 3 && !outside, "петля (fp не растёт) — стоп");
    at(0x1080) = 0x10F8;   /* следующий кадр у самой границы: [0x10F8,0x1108) за стеком */
    n = nxr::watch::WalkFrames(rd, 0x1010, 0x1000, 0x1100, out, 8);
    Expect(n == 3 && !outside, "кадр за границей стека не читается");
    n = nxr::watch::WalkFrames(rd, 0x1010, 0x1000, 0x1100, out, 2);
    Expect(n == 2, "предел числа кадров");
    n = nxr::watch::WalkFrames(rd, 0x1013, 0x1000, 0x1100, out, 8);
    Expect(n == 0 && !outside, "невыровненный fp — ничего");
    n = nxr::watch::WalkFrames(rd, 0x0FF0, 0x1000, 0x1100, out, 8);
    Expect(n == 0 && !outside, "fp ниже SP — ничего");
}

/* ------------------------------------------------------------------ */
static void TestHandleOffset() {
    std::printf("[7] дескриптор в ThreadType\n");
    unsigned char t[0x1C0] = {};
    auto put = [&](std::size_t off, std::uint32_t v) { std::memcpy(t + off, &v, 4); };
    put(0x10, 0xFFFF8000u);   /* псевдодескриптор «текущий поток» */
    put(0x40, 0x0003C1A5u);   /* настоящий, но чужой поток */
    put(0x1BC, 0x0004E2B7u);  /* наш */
    const std::uint64_t want = 0x8A;
    auto idOf = [&](std::uint32_t h, std::uint64_t* id) {
        if (h == 0xFFFF8000u) { *id = want; return true; }   /* ядро: «текущий» = тот же id */
        if (h == 0x0003C1A5u) { *id = 0x77; return true; }
        if (h == 0x0004E2B7u) { *id = want; return true; }
        return false;
    };
    Expect(nxr::watch::FindHandleOffset(t, sizeof(t), want, idOf) == 0x1BC,
           "найдено поле 0x1BC, мимо псевдодескриптора и чужого потока");
    put(0x1BC, 0);
    Expect(nxr::watch::FindHandleOffset(t, sizeof(t), want, idOf) == -1, "нет поля — -1");
    Expect(nxr::watch::FindHandleOffset(t, sizeof(t), 0, idOf) == -1, "id 0 — не ищем");
}

/* ------------------------------------------------------------------ */
static std::string Fmt(void (*f)(nxr::logs::Out&, const void*), const void* arg) {
    char buf[1024];
    nxr::logs::Out o(buf, sizeof(buf));
    f(o, arg);
    return std::string(buf, o.m_Len);
}

static void TestAddr() {
    std::printf("[8] адрес как модуль+смещение\n");
    static nxr::watch::Modules<4> m;
    m.Clear();
    m.Add(0x8000000, 0x8100000, "main", 4);
    m.Add(0x9000000, 0x9200000, nullptr, 0);
    m.Add(0xA000000, 0xA300000, "nnSdk", 5);
    auto f = [](nxr::logs::Out& o, const void* a) {
        nxr::watch::AddAddr(o, m, *static_cast<const std::uint64_t*>(a));
    };
    std::uint64_t a1 = 0x8001234, a2 = 0x9000010, a3 = 0xA2FFFFC, a4 = 0xA300000, a5 = 0x1;
    Expect(Fmt(f, &a1) == "main+0x1234", "main+0x1234", Fmt(f, &a1));
    Expect(Fmt(f, &a2) == "модуль#2+0x10", "без имени — «модуль#2»", Fmt(f, &a2));
    Expect(Fmt(f, &a3) == "nnSdk+0x2ffffc", "sdk", Fmt(f, &a3));
    Expect(Fmt(f, &a4) == "0xa300000", "за концом кода — как есть", Fmt(f, &a4));
    Expect(Fmt(f, &a5) == "0x1", "вне модулей — как есть", Fmt(f, &a5));
    char b[32];
    nxr::logs::Out o(b, sizeof(b));
    nxr::watch::AddSeconds(o, 12 * S + S / 1000 * 345);
    Expect(std::string(b, o.m_Len) == "12.345", "секунды с миллисекундами", std::string(b, o.m_Len));
}

/* ------------------------------------------------------------------ */
/* Прежняя строка LogOpen (main.cpp до 29.11.2026), собранная тем же порядком. */
static std::string OldLine(std::uint32_t n, bool redirected, int mode, const char* path,
                           const char* sdPath, std::uint32_t result, nxr::SkipReason reason) {
    std::string s = "#" + std::to_string(n);
    s += redirected ? "  подменено ДА  " : "  подменено НЕТ ";
    char hex[24];
    std::snprintf(hex, sizeof(hex), "0x%x", static_cast<unsigned>(mode));
    s += std::string("mode=") + hex;
    s += nxr::IsRedirectableMode(mode) ? "(Read) " : "(НЕ Read) ";
    s += path;
    if (redirected) {
        s += "  ->  ";
        s += sdPath;
        if (result == 0) {
            s += "  = успех, файл взят с SD";
        } else {
            std::snprintf(hex, sizeof(hex), "0x%x", result);
            s += std::string("  = ошибка ") + hex + ", отдан оригинал из romfs; причина: ";
            s += nxr::SkipReasonText(nxr::SkipReason::NotOnSd);
        }
    } else {
        s += "  = причина: ";
        s += nxr::SkipReasonText(reason);
    }
    return s;
}

struct DetailedArg { const Event* e; const char* sd; };

static void TestFormat() {
    std::printf("[9] строки отчёта\n");
    auto det = [](nxr::logs::Out& o, const void* a) {
        const DetailedArg* d = static_cast<const DetailedArg*>(a);
        nxr::watch::FormatOpenDetailed(o, *d->e, d->sd);
    };
    Event e {};
    e.kind = nxr::watch::KindOpen;
    e.number = 7;
    e.mode = 1;
    e.redirected = 1;
    e.result = 0;
    nxr::watch::CopyPath(e.path, "rom:/Data/level0");
    const char* sd = "nxrsd:/atmosphere/contents/01007A700A87C000/files/Data/level0";
    DetailedArg a {&e, sd};
    Expect(Fmt(det, &a) == OldLine(7, true, 1, "rom:/Data/level0", sd, 0, nxr::SkipReason::None),
           "подменено ДА + успех — прежний формат", Fmt(det, &a));
    e.result = 0x7d402;
    Expect(Fmt(det, &a) == OldLine(7, true, 1, "rom:/Data/level0", sd, 0x7d402, nxr::SkipReason::None),
           "подменено ДА + файла нет — прежний формат", Fmt(det, &a));
    e.redirected = 0;
    e.mode = 6;
    e.reason = static_cast<std::uint8_t>(nxr::SkipReason::WriteMode);
    nxr::watch::CopyPath(e.path, "save:/slot1.sav");
    Expect(Fmt(det, &a) == OldLine(7, false, 6, "save:/slot1.sav", nullptr, 0, nxr::SkipReason::WriteMode),
           "подменено НЕТ + причина — прежний формат", Fmt(det, &a));

    /* Короткая строка: приложение считает открытием строку, что начинается с '#'
       и содержит « подменено » (platform/src/diag_report.cpp, parseDiag). */
    auto sh = [](nxr::logs::Out& o, const void* p) {
        nxr::watch::FormatShort(o, *static_cast<const Event*>(p), 50 * S, 3);
    };
    e.tick = 62 * S + S / 2;
    e.redirected = 1;
    e.result = 0x7d402;
    e.number = 999;
    const std::string s = Fmt(sh, &e);
    Expect(s.rfind("  +12.500 с  п3 OpenFile #999 ", 0) == 0, "короткая строка: время, поток, номер", s);
    Expect(s.find("подменено") == std::string::npos && s[0] != '#',
           "короткая строка не похожа на подробную (приложение не посчитает дважды)");
    Event m {};
    m.kind = nxr::watch::KindMount;
    m.remembered = 1;
    nxr::watch::CopyPath(m.path, "rom");
    auto mf = [](nxr::logs::Out& o, const void* p) { nxr::watch::FormatMount(o, *static_cast<const Event*>(p)); };
    Expect(Fmt(mf, &m) == "MountRom(\"rom\") = успех; имя в реестре romfs игры", "строка MountRom", Fmt(mf, &m));
}

/* ------------------------------------------------------------------ */
/* Сигнатура: PC и LR те же, кадры — нет (The Long Dark, 29.11.2026). */
static std::string StillOf(const nxr::watch::Track& t) {
    char b[64];
    nxr::logs::Out o(b, sizeof(b));
    nxr::watch::AddStill(o, t);
    return std::string(b, o.m_Len);
}

static void TestSignature() {
    std::printf("[5в] сигнатура выборки — PC, LR и верхние кадры\n");
    using nxr::watch::Track;
    using nxr::watch::FrameSig;
    const std::uint64_t f1[5] = {0xA0, 0xB0, 0xC0, 0xD0, 0xE0};
    const std::uint64_t f2[5] = {0xA0, 0xB4, 0xC0, 0xD0, 0xE0};   /* другой вызывающий */
    const std::uint64_t f3[5] = {0xA0, 0xB0, 0xC0, 0xD0, 0xEE};   /* отличие глубже 4-го кадра */
    Expect(FrameSig(f1, 5) != FrameSig(f2, 5), "другой вызывающий — другая сигнатура");
    Expect(FrameSig(f1, 5) == FrameSig(f3, 5), "кадры глубже 4-го в сигнатуру не входят");
    Expect(FrameSig(f1, 3) != FrameSig(f1, 4) && FrameSig(f1, 0) == FrameSig(nullptr, 0),
           "число кадров (до 4) входит в сигнатуру; без кадров — одна и та же");

    /* Общая обёртка ожидания: PC/LR одинаковы, а поток между ожиданиями работает. */
    Track t;
    nxr::watch::Hang h;
    std::uint64_t now = 0;
    for (int k = 0; k <= 10; ++k) {   /* 20 с, вызывающий каждый раз другой */
        now = static_cast<std::uint64_t>(k) * 2 * S;
        nxr::watch::Sample(t, 0x170124, 0x145930, FrameSig(k % 2 ? f1 : f2, 5), now);
        h.Update(true, t, 0);
    }
    Expect(!nxr::watch::IsStuck(t) && h.episodes == 0,
           "одинаковые PC/LR, разные кадры — не «стоит», эпизода нет", std::to_string(h.episodes));
    Expect(StillOf(t) == "сдвинулся с прошлой выборки", "строка: «сдвинулся с прошлой выборки»", StillOf(t));
    for (int k = 1; k <= 5; ++k) {    /* теперь те же кадры 10 с */
        nxr::watch::Sample(t, 0x170124, 0x145930, FrameSig(f2, 5), now + static_cast<std::uint64_t>(k) * 2 * S);
    }
    Expect(nxr::watch::IsStuck(t) && nxr::watch::StillTicks(t) == 10 * S,
           "одинаковые PC/LR и кадры 10 с — «стоит»");
    Expect(StillOf(t) == "стоит 10.000 с", "строка: «стоит 10.000 с»", StillOf(t));

    Track one;
    nxr::watch::Sample(one, 0x1000, 0x2000, 7, 50 * S);
    Expect(StillOf(one) == "первая выборка", "одна выборка — «первая выборка», не «0.000 с»", StillOf(one));
    Expect(StillOf(Track {}) == "первая выборка", "без выборок — тоже «первая выборка»");
}

/* ------------------------------------------------------------------ */
/* Запись note с build-id: n — descsz. */
static void PutNote(std::vector<unsigned char>& b, std::size_t at, std::uint32_t n, unsigned char fill) {
    Put32(b, at, 4);
    Put32(b, at + 4, n);
    Put32(b, at + 8, 3);
    b[at + 12] = 'G'; b[at + 13] = 'N'; b[at + 14] = 'U'; b[at + 15] = 0;
    for (std::uint32_t i = 0; i < n; ++i) {
        b[at + 16 + i] = static_cast<unsigned char>(fill + i);
    }
}

/* Прежний поиск (nxr::autofix::FindBuildId): заголовок с descsz только 0x14. */
static bool OldFindBuildId20(const unsigned char* p, std::size_t n, unsigned char out[20]) {
    static const unsigned char Hdr[16] = {4, 0, 0, 0, 0x14, 0, 0, 0, 3, 0, 0, 0, 'G', 'N', 'U', 0};
    for (std::size_t i = 0; i + 36 <= n; ++i) {
        if (std::memcmp(p + i, Hdr, 16) == 0) {
            std::memcpy(out, p + i + 16, 20);
            return true;
        }
    }
    return false;
}

static void TestBuildId() {
    std::printf("[11] GNU build-id модуля\n");
    unsigned char id[32];
    /* Как main The Long Dark: descsz 0x10, запись за 0x20 байт до конца сегмента. */
    std::vector<unsigned char> ro(0x4000, 0x55);
    PutNote(ro, ro.size() - 0x20, 0x10, 0xE4);
    std::memset(id, 0, sizeof(id));
    std::size_t n = nxr::watch::FindNoteBuildId(ro.data(), ro.size(), id, sizeof(id));
    Expect(n == 0x10 && id[0] == 0xE4 && id[15] == 0xE4 + 15, "16-байтовый id (Unity) найден",
           std::to_string(n));
    unsigned char old[20];
    Expect(!OldFindBuildId20(ro.data(), ro.size(), old),
           "прежний поиск (только 0x14) его не находил — отсюда «BuildID=?»");
    /* Как sdk: descsz 0x14 за 0x24 до конца; плюс ложная запись раньше — берётся последняя. */
    std::vector<unsigned char> sdk(0x4000, 0);
    PutNote(sdk, 0x100, 0x14, 0x10);
    PutNote(sdk, sdk.size() - 0x24, 0x14, 0x5C);
    n = nxr::watch::FindNoteBuildId(sdk.data(), sdk.size(), id, sizeof(id));
    Expect(n == 0x14 && id[0] == 0x5C, "20-байтовый id; из двух — последний (как creport)");
    unsigned char small[16];
    small[15] = 0;
    n = nxr::watch::FindNoteBuildId(sdk.data(), sdk.size(), small, sizeof(small));
    Expect(n == 0x14 && small[15] == 0x5C + 15, "в буфер 16 байт — первые 16, длина честная");
    /* Обрезанная запись в конце окна — не id; пусто и мусор — 0. */
    std::vector<unsigned char> cut(0x40, 0);
    PutNote(cut, 0x40 - 0x18, 0x8, 1);
    Put32(cut, 0x40 - 0x18 + 4, 0x14);   /* descsz больше, чем осталось */
    Expect(nxr::watch::FindNoteBuildId(cut.data(), cut.size(), id, sizeof(id)) == 0,
           "запись за краем окна — не id");
    std::vector<unsigned char> junk(0x1000, 0xFF);
    Expect(nxr::watch::FindNoteBuildId(junk.data(), junk.size(), id, sizeof(id)) == 0 &&
           nxr::watch::FindNoteBuildId(nullptr, 100, id, sizeof(id)) == 0 &&
           nxr::watch::FindNoteBuildId(junk.data(), 16, id, sizeof(id)) == 0,
           "мусор, пустой указатель, короткое окно — 0");
    /* Печать в списке модулей: первые 16 байт или «?». */
    static nxr::watch::Modules<4> m;
    m.Clear();
    unsigned char bid[20];
    for (int i = 0; i < 20; ++i) {
        bid[i] = static_cast<unsigned char>(0xA0 + i);
    }
    m.Add(0x1000, 0x2000, "nnSdk", 5, bid, 20);
    m.Add(0x3000, 0x4000, "main", 4);
    auto f = [](nxr::logs::Out& o, const void* p) {
        nxr::watch::AddBuildId(o, *static_cast<const nxr::watch::Module*>(p));
    };
    Expect(Fmt(f, &m.m[0]) == "A0A1A2A3A4A5A6A7A8A9AAABACADAEAF", "BuildId — первые 16 байт HEX", Fmt(f, &m.m[0]));
    Expect(Fmt(f, &m.m[1]) == "?", "не найден — «?»", Fmt(f, &m.m[1]));
}

/* ------------------------------------------------------------------ */
/* svc ожидания и «ждут один объект». */
static void TestWait() {
    std::printf("[12] объект ожидания\n");
    using nxr::watch::WaitInfo;
    using nxr::watch::WaitKey;
    /* Обёртки nnSdk 19.3.13 (nnSdk+0x170114..): svc 0x1a; ret; svc 0x1b; ret; svc 0x1c; ret. */
    alignas(16) static std::uint32_t code[6] = {0xD4000341u, 0xD65F03C0u, 0xD4000361u, 0xD65F03C0u,
                                                0xD4000381u, 0xD65F03C0u};
    alignas(16) static unsigned char key[64];
    const std::uint64_t cb = reinterpret_cast<std::uintptr_t>(code);
    const std::uint64_t kb = reinterpret_cast<std::uintptr_t>(key);
    auto readable = [&](std::uint64_t a, std::uint64_t n) {
        return (a >= cb && a + n <= cb + sizeof(code)) || (a >= kb && a + n <= kb + sizeof(key));
    };
    auto read32 = [&](std::uint64_t a, std::uint32_t* v) {
        if (!readable(a, 4)) {
            return false;
        }
        std::memcpy(v, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(a)), 4);
        return true;
    };
    Expect(nxr::watch::SvcAtPc(read32, cb + 16) == 0x1C, "PC на svc (Mesosphère отмотал PC) — 0x1c");
    Expect(nxr::watch::SvcAtPc(read32, cb + 20) == 0x1C, "PC за svc — по PC-4 — 0x1c");
    Expect(nxr::watch::SvcAtPc(read32, cb + 4) == 0x1A, "ArbitrateLock — 0x1a");
    Expect(nxr::watch::SvcAtPc(read32, cb + 0x1000) == -1 && nxr::watch::SvcAtPc(read32, cb + 18) == -1,
           "код не читается или PC не выровнен — не svc");
    Expect(std::string(nxr::watch::SvcWaitName(0x1C)).rfind("WaitProcessWideKeyAtomic", 0) == 0 &&
           nxr::watch::SvcWaitName(0x1B) == nullptr && !nxr::watch::IsWaitSvc(0x0B),
           "подпись svc; сон — не ожидание объекта");

    for (int i = 0; i < 64; ++i) {
        key[i] = static_cast<unsigned char>(i);
    }
    /* Mesosphère: x0–x3 нули, x19/x20 — адреса из вызывающего. */
    WaitInfo w;
    nxr::watch::FillWait(w, 0, 0, 0, 0, kb + 0x14, kb + 0x1000000, cb + 16, readable);
    Expect(w.svc == 0x1C && w.memOk[0] && w.memAt[0] == kb + 0x10 && w.mem[0][0] == 0x10 && w.mem[0][15] == 0x1F &&
           !w.memOk[1], "без аргументов: 16 байт у x19 (выровнено), x20 вне памяти — не читается");
    WaitInfo wa;
    nxr::watch::FillWait(wa, kb + 0x30, kb + 0x24, 7, ~0ull, 0, 0, cb + 20, readable);
    Expect(wa.svc == 0x1C && wa.memOk[0] && wa.memAt[0] == kb + 0x20 && wa.mem[0][4] == 0x24 && !wa.memOk[1],
           "есть аргументы: 16 байт у ключа x1");
    WaitInfo ws;
    nxr::watch::FillWait(ws, 0, 0, 0, 0, kb, kb, cb + 0x1000, readable);
    Expect(ws.svc == -1 && !ws.memOk[0] && !ws.memOk[1], "не на svc — память не читается");

    char buf[512];
    nxr::logs::Out o(buf, sizeof(buf));
    nxr::watch::AddWaitLines(o, w, 2);
    const std::string s(buf, o.m_Len);
    Expect(s.find("ждёт: svc 0x1c WaitProcessWideKeyAtomic") != std::string::npos &&
           s.find("x0-x3=0 (") != std::string::npos && s.find("объект W2") != std::string::npos &&
           s.find("10 11 12 13 14 15 16 17 18 19 1a 1b 1c 1d 1e 1f") != std::string::npos &&
           s.find("не читается") != std::string::npos,
           "строки ожидания: svc, x0–x3=0, группа, 16 байт сырым hex, «не читается»", s);
    nxr::logs::Out o2(buf, sizeof(buf));
    nxr::watch::AddWaitLines(o2, ws, 0);
    Expect(o2.m_Len == 0, "не на svc ожидания — строк нет");

    /* Группы: главный и п1 — та же обёртка (LR) и те же x19/x20; п2 — другой x20;
       п3 — те же регистры, но другое место вызова; п4, п5 — по аргументам, разные LR;
       п6 — сон; п7 — как главный, но не учитывается. */
    const std::uint64_t z[4] = {0, 0, 0, 0}, a1[4] = {0, 0x500, 0, 0};
    WaitKey k[8] = {
        nxr::watch::MakeWaitKey(0x1C, z, 0x145930, 0x100, 0x200),
        nxr::watch::MakeWaitKey(0x1C, z, 0x145930, 0x100, 0x200),
        nxr::watch::MakeWaitKey(0x1C, z, 0x145930, 0x100, 0x204),
        nxr::watch::MakeWaitKey(0x1C, z, 0x1459b8, 0x100, 0x200),
        nxr::watch::MakeWaitKey(0x1A, a1, 0x1111, 1, 2),
        nxr::watch::MakeWaitKey(0x1A, a1, 0x2222, 3, 4),
        nxr::watch::MakeWaitKey(0x0B, z, 0x145930, 0x100, 0x200),
        nxr::watch::MakeWaitKey(0x1C, z, 0x145930, 0x100, 0x200),
    };
    bool use[8] = {true, true, true, true, true, true, true, false};
    int g[8];
    const int ng = nxr::watch::AssignWaitGroups(k, use, 8, g);
    Expect(ng == 2 && g[0] == 1 && g[1] == 1 && g[2] == 0 && g[3] == 0 && g[4] == 2 && g[5] == 2 && g[6] == 0 &&
           g[7] == 0, "группы: те же svc+LR+x19/x20; по аргументам — без LR; сон и неучтённые — вне групп",
           std::to_string(ng) + " " + std::to_string(g[0]) + std::to_string(g[1]) + std::to_string(g[2]) +
               std::to_string(g[3]) + std::to_string(g[4]) + std::to_string(g[5]));

    static nxr::watch::WaitGroups<8> wg;
    static nxr::watch::Modules<2> mods;
    mods.Clear();
    mods.Add(0x100000, 0x300000, "nnSdk", 5);
    WaitInfo wi[3];
    for (int i = 0; i < 3; ++i) {
        wi[i].svc = 0x1C;
        wi[i].x19 = 0x100;
        wi[i].x20 = i == 2 ? 0x204 : 0x200;
        wg.Set(i, true, wi[i], 0x145930 + 0x100000);
    }
    wg.Finish(3);
    char pb[1024];
    nxr::logs::Out po(pb, sizeof(pb));
    wg.Print(po, mods);
    const std::string ps(pb, po.m_Len);
    Expect(wg.groups == 1 && wg.GroupOf(0) == 1 && wg.GroupOf(2) == 0 && wg.GroupOf(99) == 0 &&
           ps.find("W1: svc 0x1c LR=nnSdk+0x145930 x19=0x100 x20=0x200 — потоков 2: главный п1") != std::string::npos,
           "печать группы: svc, LR как модуль+смещение, потоки", ps);
}

/* ------------------------------------------------------------------ */
/* Регистры и память по ним: только главный и его группа, только из «данных». */
struct FakeGpr { std::uint64_t x; };

static void TestRegDump() {
    std::printf("[13] регистры и память по ним при подозрении\n");
    using nxr::watch::WaitInfo;
    alignas(16) static unsigned char heap[128];
    for (int i = 0; i < 128; ++i) {
        heap[i] = static_cast<unsigned char>(0x80 + i);
    }
    const std::uint64_t hb = reinterpret_cast<std::uintptr_t>(heap);
    auto isData = [&](std::uint64_t a, std::uint64_t n) { return a >= hb && a + n <= hb + sizeof(heap); };
    auto noCode = [](std::uint64_t, std::uint64_t) { return false; };

    /* Контекст: x0..x28 (у потока в svc x0–x3 — нули, как у Mesosphère). */
    FakeGpr g[29] = {};
    g[19].x = hb + 8;            /* указатель в «кучу» */
    g[20].x = hb + 120;          /* хвост за краем: [a, a+32) не целиком — не читать */
    g[21].x = 0x5;               /* число, не указатель */
    g[28].x = 0x1234567;         /* вне памяти данных */
    WaitInfo w[4];
    for (int i = 0; i < 4; ++i) {
        nxr::watch::FillWaitRegs(w[i], g, 0, noCode);
        w[i].svc = 0x1C;
        w[i].x19 = 0x100;
        w[i].x20 = i == 2 ? 0x204 : 0x200;   /* п2 ждёт другой объект */
    }
    Expect(w[0].reg[0] == 0 && w[0].reg[4] == hb + 8 && w[0].reg[13] == 0x1234567 && nxr::watch::RegNo(4) == 19 &&
           nxr::watch::RegNo(13) == 28, "x0–x3 и x19–x28 из контекста по порядку");
    static nxr::watch::WaitGroups<8> wg;
    for (int i = 0; i < 4; ++i) {
        wg.Set(i, i != 3, w[i], 0x145930);   /* п3 не учитывается */
    }
    wg.Finish(4);
    static nxr::watch::RegDumps<4> rd;
    rd.Take(wg, [&](int i) { return wg.use[i] ? &w[i] : nullptr; }, isData, 70 * S);
    Expect(rd.n == 2 && rd.d[0].thread == 0 && rd.d[1].thread == 1 && !rd.more,
           "только главный и ждущие один объект с ним (п2 — другой объект, п3 — не учтён)", std::to_string(rd.n));
    const nxr::watch::RegDump& r = rd.d[0];
    Expect(r.ok[4] && r.mem[4][0] == 0x88 && r.mem[4][31] == 0x88 + 31 && !r.ok[5] && !r.ok[6] && !r.ok[13] && !r.ok[0],
           "32 байта по указателю в данные; хвост за краем, число, вне памяти, ноль — не читаются");

    static nxr::watch::Modules<2> mods;
    mods.Clear();
    char pb[4096];
    nxr::logs::Out o(pb, sizeof(pb));
    rd.Print(o, mods, 50 * S);
    const std::string ps(pb, o.m_Len);
    char w0[40];
    std::snprintf(w0, sizeof(w0), "[0x%llx ", static_cast<unsigned long long>(0x8f8e8d8c8b8a8988ull));
    Expect(ps.find("снимок при подозрении на +20.000 с") != std::string::npos && ps.find("  главный:") != std::string::npos &&
           ps.find("  п1:") != std::string::npos && ps.find(w0) != std::string::npos &&
           ps.find("x21= 0x5  (не данные/куча — память не читается)") != std::string::npos &&
           ps.find("x21= 0x5") != std::string::npos && ps.find("x0 = 0x0\r\n") != std::string::npos,
           "печать: время, потоки, 4 слова LE, регистры и отказы", ps.substr(0, 400));

    /* Главный ни с кем не ждёт — только он; потоков в группе больше K — помечено. */
    static nxr::watch::WaitGroups<8> solo;
    solo.Set(0, true, w[2], 0x145930);
    solo.Set(1, true, w[0], 0x145930);
    solo.Finish(2);
    rd.Take(solo, [&](int i) { return solo.use[i] ? &w[i == 0 ? 2 : 0] : nullptr; }, isData, 0);
    Expect(rd.n == 1 && rd.d[0].thread == 0, "главный без группы — только главный");
    static nxr::watch::RegDumps<1> one;
    one.Take(wg, [&](int i) { return wg.use[i] ? &w[i] : nullptr; }, isData, 0);
    Expect(one.n == 1 && one.more, "больше K потоков — первые K и пометка");
}

/* ------------------------------------------------------------------ */
/* nn::oe::ExecuteProgram: строка события (в файл — сразу из хука). */
static void TestExec() {
    std::printf("[14] запуск своей программы (nn::oe::ExecuteProgram)\n");
    char b[256];
    nxr::logs::Out o(b, sizeof(b));
    nxr::watch::FormatExec(o, 1, 64, 5 * S + S / 1000 * 250);
    const std::string s(b, o.m_Len);
    Expect(s == "ExecuteProgram: игра запускает свою программу index 1 (размер параметра 64) на +5.250 с от "
                "начала отчёта; дальше процесс игры завершается", "строка в файл: index, размер, время", s);
    Event e {};
    e.kind   = nxr::watch::KindExec;
    e.number = 2;
    e.result = 8;
    e.tick   = 61 * S;
    auto sh = [](nxr::logs::Out& out, const void* p) {
        nxr::watch::FormatShort(out, *static_cast<const Event*>(p), 60 * S, 0);
    };
    const std::string k = Fmt(sh, &e);
    Expect(k == "  +1.000 с  главный ExecuteProgram: игра запускает свою программу index 2 (размер параметра 8)",
           "строка кольца: поток, index, размер, без «#» и «подменено»", k);
    char b2[128];
    nxr::logs::Out o2(b2, sizeof(b2));
    nxr::watch::FormatExec(o2, -1, 0, ~0ull);
    Expect(std::string(b2, o2.m_Len).find("index 0 (отрицательный: 0xffffffff)") != std::string::npos,
           "отрицательный index — честно", std::string(b2, o2.m_Len));
}

int main(int argc, char** argv) {
    g_GameNpdm = argc > 1 ? argv[1] : std::getenv("NXR_GAME_NPDM");
    if (g_GameNpdm != nullptr && g_GameNpdm[0] == '\0') {
        g_GameNpdm = nullptr;
    }
    TestNpdm();
    TestCopyPath();
    TestRing();
    TestFirstLog();
    TestThreads();
    TestWatchdog();
    TestFullSnap();
    TestFrames();
    TestHandleOffset();
    TestAddr();
    TestFormat();
    TestSignature();
    TestBuildId();
    TestWait();
    TestRegDump();
    TestExec();
    std::printf("проверок: %d, красных: %d\n", g_Checks, g_Failed);
    /* Затвор нуля: тест без проверок (или с выключенными блоками) — красный. */
    if (g_Checks < 60) {
        std::printf("FAIL: проверок меньше 60 — тест не выполнил свою работу\n");
        return 1;
    }
    return g_Failed == 0 ? 0 : 1;
}
