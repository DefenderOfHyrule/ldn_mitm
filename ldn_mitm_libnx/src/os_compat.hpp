#pragma once

#include <cstddef>
#include <cstdint>

#ifdef __SWITCH__
#include <switch.h>
#else
#include <condition_variable>
#include <mutex>
#include <thread>
#endif

namespace osc {
    class Mutex {
        public:
            Mutex();
            Mutex(const Mutex &) = delete;
            Mutex &operator=(const Mutex &) = delete;

            void Lock();
            void Unlock();

        private:
            friend class CondVar;
#ifdef __SWITCH__
            ::Mutex m_mutex;
#else
            std::mutex m_mutex;
#endif
    };

    class CondVar {
        public:
            CondVar();
            CondVar(const CondVar &) = delete;
            CondVar &operator=(const CondVar &) = delete;

            void Wait(Mutex &mutex);
            bool WaitFor(Mutex &mutex, uint64_t timeout_ns);
            void Signal();
            void Broadcast();

        private:
#ifdef __SWITCH__
            ::CondVar m_cv;
#else
            std::condition_variable m_cv;
#endif
    };

    class ScopedLock {
        public:
            explicit ScopedLock(Mutex &mutex) : m_mutex(mutex) { m_mutex.Lock(); }
            ~ScopedLock() { m_mutex.Unlock(); }
            ScopedLock(const ScopedLock &) = delete;
            ScopedLock &operator=(const ScopedLock &) = delete;
        private:
            Mutex &m_mutex;
    };

    constexpr int PriorityNetwork = 38;
    constexpr int PriorityService = 40;

    class Thread {
        public:
            using Entry = void (*)(void *);

            Thread() = default;
            ~Thread();
            Thread(const Thread &) = delete;
            Thread &operator=(const Thread &) = delete;

            bool Start(Entry entry, void *arg, size_t stack_size, int priority, void *stack = nullptr);
            void Join();
            bool Started() const { return m_started; }

        private:
            bool m_started = false;
#ifdef __SWITCH__
            ::Thread m_thread{};
            void *m_own_stack = nullptr;
#else
            std::thread m_thread;
#endif
    };

    void *BigAlloc(size_t size, size_t alignment = 16);
    void BigFree(void *pointer);
    size_t BigReserved();

    void SetThreadExitHook(void (*hook)());

    uint64_t NowMs();
    void SleepMs(uint64_t ms);
    uintptr_t CurrentThreadId();
    uint32_t Random32();

}
