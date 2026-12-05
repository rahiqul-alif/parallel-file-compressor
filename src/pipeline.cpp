#include <windows.h>
#include <cstdio>
#include <vector>

#include "pipeline.h"

namespace {

enum class State { Empty, Ready, Busy, Done };

struct Slot {
    State state = State::Empty;
    Job   job;
};

struct Shared {
    CRITICAL_SECTION   lock;
    CONDITION_VARIABLE changed;
    std::vector<Slot>  slots;          // bounded queue (ring buffer)
    Stage*             stage = nullptr;
    uint64_t           blockCount = 0;
    uint64_t           nextJob = 0;    // next block a worker will take
    bool               failed = false;
    Progress*          trace = nullptr;     // optional, for the GUI
    unsigned           nextWorker = 0;
};

// Sleeps until the slot reaches the wanted state. False if something failed.
bool WaitFor(Shared& s, Slot& slot, State wanted) {
    EnterCriticalSection(&s.lock);
    while (!s.failed && slot.state != wanted)
        SleepConditionVariableCS(&s.changed, &s.lock, INFINITE);
    bool ok = !s.failed;
    LeaveCriticalSection(&s.lock);
    return ok;
}

// Moves a slot to its next state, or reports a failure, and wakes everyone
void Finish(Shared& s, Slot& slot, State next, bool ok) {
    EnterCriticalSection(&s.lock);
    if (ok) slot.state = next;
    else    s.failed = true;
    LeaveCriticalSection(&s.lock);
    WakeAllConditionVariable(&s.changed);
}

void Abort(Shared& s) {
    EnterCriticalSection(&s.lock);
    s.failed = true;
    LeaveCriticalSection(&s.lock);
    WakeAllConditionVariable(&s.changed);
}

uint64_t Microseconds() {
    LARGE_INTEGER count, frequency;
    QueryPerformanceCounter(&count);
    QueryPerformanceFrequency(&frequency);
    return static_cast<uint64_t>(count.QuadPart * 1000000.0 / frequency.QuadPart);
}

DWORD WINAPI WorkerMain(LPVOID param) {
    Shared& s = *static_cast<Shared*>(param);
    void* codec = s.stage->OpenCodec();
    if (!codec) { Abort(s); return 1; }

    EnterCriticalSection(&s.lock);
    unsigned me = s.nextWorker++;
    LeaveCriticalSection(&s.lock);
    WorkerStat* stat = s.trace ? &s.trace->workers[me] : nullptr;
    if (stat) stat->id = GetCurrentThreadId();

    for (;;) {
        EnterCriticalSection(&s.lock);
        Slot* slot = nullptr;
        uint64_t number = 0;
        while (!s.failed && s.nextJob < s.blockCount) {
            Slot& candidate = s.slots[s.nextJob % s.slots.size()];
            if (candidate.state == State::Ready) {
                candidate.state = State::Busy;
                number = s.nextJob++;
                slot = &candidate;
                break;
            }
            SleepConditionVariableCS(&s.changed, &s.lock, INFINITE);
        }
        LeaveCriticalSection(&s.lock);

        if (!slot) break;
        uint64_t start = 0;
        if (stat) {
            stat->current = number + 1;
            start = Microseconds();
        }
        bool ok = s.stage->Process(slot->job, codec);
        if (stat) {
            stat->micros += Microseconds() - start;
            stat->blocks++;
            stat->bytes += slot->job.header.originalSize;
            if (number < MAP_BLOCKS) s.trace->owner[number] = static_cast<uint8_t>(me + 1);
            stat->current = 0;
        }
        Finish(s, *slot, State::Done, ok);
    }

    s.stage->CloseCodec(codec);
    return 0;
}

// The writer takes blocks strictly in file order
DWORD WINAPI WriterMain(LPVOID param) {
    Shared& s = *static_cast<Shared*>(param);
    for (uint64_t i = 0; i < s.blockCount; i++) {
        Slot& slot = s.slots[i % s.slots.size()];
        if (!WaitFor(s, slot, State::Done)) break;
        Finish(s, slot, State::Empty, s.stage->Write(slot.job));
    }
    return 0;
}

}  // namespace

bool RunPipeline(Stage& stage, uint64_t blockCount, unsigned workers, Progress* trace) {
    Shared s;
    s.trace = trace;
    if (trace) trace->workerCount = workers;
    s.stage = &stage;
    s.blockCount = blockCount;
    s.slots.resize(workers * 2);
    for (Slot& slot : s.slots) {
        slot.job.input.resize(ALIFZ_BLOCK_SIZE);
        slot.job.output.resize(ALIFZ_BLOCK_SIZE);
    }
    InitializeCriticalSection(&s.lock);
    InitializeConditionVariable(&s.changed);

    std::vector<HANDLE> threads;
    for (unsigned i = 0; i <= workers; i++) {
        LPTHREAD_START_ROUTINE entry = (i == 0) ? WriterMain : WorkerMain;
        HANDLE thread = CreateThread(nullptr, 0, entry, &s, 0, nullptr);
        if (!thread) {
            fprintf(stderr, "ERROR: CreateThread failed (Windows code %lu)\n", GetLastError());
            Abort(s);
            break;
        }
        threads.push_back(thread);
    }

    // The calling thread is the reader
    for (uint64_t i = 0; i < blockCount; i++) {
        Slot& slot = s.slots[i % s.slots.size()];
        if (!WaitFor(s, slot, State::Empty)) break;
        Finish(s, slot, State::Ready, stage.Read(slot.job));
    }

    for (HANDLE thread : threads) {
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }
    DeleteCriticalSection(&s.lock);
    return !s.failed;
}