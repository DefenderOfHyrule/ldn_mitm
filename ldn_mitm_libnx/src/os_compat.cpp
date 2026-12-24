#include "os_compat.hpp"

#include <cstddef>
#include <cstdlib>
#include <new>

#ifndef __SWITCH__
#include <chrono>
#include <functional>
#include <random>
#endif

namespace osc {
    namespace {
        void (*volatile g_thread_exit_hook)() = nullptr;

        struct ThreadStart {
            Thread::Entry entry;
            void *arg;
        };

        void ThreadTrampoline(void *raw) {
            ThreadStart start = *static_cast<ThreadStart *>(raw);
            delete static_cast<ThreadStart *>(raw);
            start.entry(start.arg);
            void (*hook)() = g_thread_exit_hook;
            if (hook != nullptr) {
                hook();
            }
        }

    }

    void SetThreadExitHook(void (*hook)()) {
        g_thread_exit_hook = hook;
    }

    namespace {
        struct FreeBlock {
            size_t     size;
            FreeBlock *next;
        };

        struct AllocHeader {
            uintptr_t block;
            size_t    block_size;
        };
        static_assert(sizeof(AllocHeader) == 16);

        constexpr size_t BigGrain = 16;
        constexpr size_t BigStep = 0x200000;
        constexpr size_t BigLimit = 8 * BigStep;

        FreeBlock  *g_big_free = nullptr;
        size_t      g_big_reserved = 0;
#ifdef __SWITCH__
        uintptr_t   g_big_base = 0;
#endif

        size_t RoundUp(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }

        void InsertFree(uintptr_t start, size_t size) {
            FreeBlock *prev = nullptr;
            FreeBlock *next = g_big_free;
            while (next != nullptr && reinterpret_cast<uintptr_t>(next) < start) {
                prev = next;
                next = next->next;
            }
            auto *block = reinterpret_cast<FreeBlock *>(start);
            block->size = size;
            block->next = next;
            if (prev != nullptr) {
                prev->next = block;
            } else {
                g_big_free = block;
            }
            if (next != nullptr && start + block->size == reinterpret_cast<uintptr_t>(next)) {
                block->size += next->size;
                block->next = next->next;
            }
            if (prev != nullptr && reinterpret_cast<uintptr_t>(prev) + prev->size == start) {
                prev->size += block->size;
                prev->next = block->next;
            }
        }

        bool ReserveMore(size_t need) {
#ifdef __SWITCH__
            const size_t grow = RoundUp(need, BigStep);
            if (g_big_reserved + grow > BigLimit) {
                return false;
            }
            void *base = nullptr;
            if (R_FAILED(svcSetHeapSize(&base, g_big_reserved + grow))) {
                return false;
            }
            if (g_big_base == 0) {
                g_big_base = reinterpret_cast<uintptr_t>(base);
            }
            InsertFree(g_big_base + g_big_reserved, grow);
            g_big_reserved += grow;
            return true;
#else
            const size_t grow = RoundUp(need, BigStep);
            if (g_big_reserved + grow > BigLimit) {
                return false;
            }
            void *chunk = std::aligned_alloc(0x1000, grow);
            if (chunk == nullptr) {
                return false;
            }
            InsertFree(reinterpret_cast<uintptr_t>(chunk), grow);
            g_big_reserved += grow;
            return true;
#endif
        }

        Mutex &BigMutex() {
            static Mutex *mutex = new Mutex();
            return *mutex;
        }

    }

    void *BigAlloc(size_t size, size_t alignment) {
        if (alignment < BigGrain) {
            alignment = BigGrain;
        }
        const size_t need = RoundUp(size + sizeof(AllocHeader) + alignment, BigGrain);
        ScopedLock lock(BigMutex());
        for (int attempt = 0; attempt < 2; ++attempt) {
            FreeBlock **link = &g_big_free;
            while (*link != nullptr && (*link)->size < need) {
                link = &(*link)->next;
            }
            if (*link != nullptr) {
                FreeBlock *block = *link;
                const uintptr_t start = reinterpret_cast<uintptr_t>(block);
                size_t taken = block->size;
                if (block->size - need >= 64) {
                    auto *rest = reinterpret_cast<FreeBlock *>(start + need);
                    rest->size = block->size - need;
                    rest->next = block->next;
                    *link = rest;
                    taken = need;
                } else {
                    *link = block->next;
                }
                const uintptr_t user = RoundUp(start + sizeof(AllocHeader), alignment);
                auto *header = reinterpret_cast<AllocHeader *>(user - sizeof(AllocHeader));
                header->block = start;
                header->block_size = taken;
                return reinterpret_cast<void *>(user);
            }
            if (attempt == 0 && !ReserveMore(need)) {
                return nullptr;
            }
        }
        return nullptr;
    }

    void BigFree(void *pointer) {
        if (pointer == nullptr) {
            return;
        }
        auto *header = reinterpret_cast<AllocHeader *>(reinterpret_cast<uintptr_t>(pointer) - sizeof(AllocHeader));
        const uintptr_t block = header->block;
        const size_t size = header->block_size;
        ScopedLock lock(BigMutex());
        InsertFree(block, size);
    }

    size_t BigReserved() {
        ScopedLock lock(BigMutex());
        return g_big_reserved;
    }

#ifdef __SWITCH__

    Mutex::Mutex() { mutexInit(&m_mutex); }
    void Mutex::Lock() { mutexLock(&m_mutex); }
    void Mutex::Unlock() { mutexUnlock(&m_mutex); }

    CondVar::CondVar() { condvarInit(&m_cv); }
    void CondVar::Wait(Mutex &mutex) { condvarWait(&m_cv, &mutex.m_mutex); }
    bool CondVar::WaitFor(Mutex &mutex, uint64_t timeout_ns) {
        return R_SUCCEEDED(condvarWaitTimeout(&m_cv, &mutex.m_mutex, timeout_ns));
    }
    void CondVar::Signal() { condvarWakeOne(&m_cv); }
    void CondVar::Broadcast() { condvarWakeAll(&m_cv); }

    Thread::~Thread() {
        if (m_started) {
            this->Join();
        }
    }

    bool Thread::Start(Entry entry, void *arg, size_t stack_size, int priority, void *stack) {
        if (m_started) {
            return false;
        }
        stack_size = (stack_size + 0xFFF) & ~static_cast<size_t>(0xFFF);
        auto *start = new (std::nothrow) ThreadStart{entry, arg};
        if (start == nullptr) {
            return false;
        }
        if (stack == nullptr) {
            m_own_stack = BigAlloc(stack_size, 0x1000);
            if (m_own_stack == nullptr) {
                delete start;
                return false;
            }
            stack = m_own_stack;
        }
        if (R_FAILED(threadCreate(&m_thread, ThreadTrampoline, start, stack, stack_size, priority, -2))) {
            delete start;
            BigFree(m_own_stack);
            m_own_stack = nullptr;
            return false;
        }
        if (R_FAILED(threadStart(&m_thread))) {
            threadClose(&m_thread);
            delete start;
            BigFree(m_own_stack);
            m_own_stack = nullptr;
            return false;
        }
        m_started = true;
        return true;
    }

    void Thread::Join() {
        if (!m_started) {
            return;
        }
        threadWaitForExit(&m_thread);
        threadClose(&m_thread);
        BigFree(m_own_stack);
        m_own_stack = nullptr;
        m_started = false;
    }

    uint64_t NowMs() {
        return armTicksToNs(armGetSystemTick()) / 1'000'000ull;
    }

    void SleepMs(uint64_t ms) {
        svcSleepThread(static_cast<s64>(ms) * 1'000'000ll);
    }

    uintptr_t CurrentThreadId() {
        return static_cast<uintptr_t>(threadGetCurHandle());
    }

    uint32_t Random32() {
        u32 value = 0;
        randomGet(&value, sizeof(value));
        return value;
    }

#else

    Mutex::Mutex() = default;
    void Mutex::Lock() { m_mutex.lock(); }
    void Mutex::Unlock() { m_mutex.unlock(); }

    CondVar::CondVar() = default;
    void CondVar::Wait(Mutex &mutex) {
        std::unique_lock<std::mutex> lock(mutex.m_mutex, std::adopt_lock);
        m_cv.wait(lock);
        lock.release();
    }
    bool CondVar::WaitFor(Mutex &mutex, uint64_t timeout_ns) {
        std::unique_lock<std::mutex> lock(mutex.m_mutex, std::adopt_lock);
        const auto status = m_cv.wait_for(lock, std::chrono::nanoseconds(timeout_ns));
        lock.release();
        return status == std::cv_status::no_timeout;
    }
    void CondVar::Signal() { m_cv.notify_one(); }
    void CondVar::Broadcast() { m_cv.notify_all(); }

    Thread::~Thread() {
        if (m_started) {
            this->Join();
        }
    }

    bool Thread::Start(Entry entry, void *arg, size_t, int, void *) {
        if (m_started) {
            return false;
        }
        auto *start = new ThreadStart{entry, arg};
        m_thread = std::thread([start]() { ThreadTrampoline(start); });
        m_started = true;
        return true;
    }

    void Thread::Join() {
        if (!m_started) {
            return;
        }
        if (m_thread.joinable()) {
            m_thread.join();
        }
        m_started = false;
    }

    uint64_t NowMs() {
        using namespace std::chrono;
        return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
    }

    void SleepMs(uint64_t ms) {
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    }

    uintptr_t CurrentThreadId() {
        return static_cast<uintptr_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    }

    uint32_t Random32() {
        static std::mutex mutex;
        static std::mt19937 engine{std::random_device{}()};
        std::lock_guard<std::mutex> lock(mutex);
        return static_cast<uint32_t>(engine());
    }

#endif

}
