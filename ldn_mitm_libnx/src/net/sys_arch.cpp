#include "os_compat.hpp"

#include <cstdarg>
#include <cstdio>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include <random>

extern "C" {
#include "lwip/sys.h"
#include "lwip/err.h"
}

#include "net_log.hpp"

namespace {
    struct LwipSemaphore {
        osc::Mutex   mutex;
        osc::CondVar cv;
        u32_t        count = 0;
    };

    struct MutexBox {
        osc::Mutex mutex;
    };

    struct Mailbox {
        osc::Mutex   mutex;
        osc::CondVar not_empty;
        osc::CondVar not_full;
        void       **slots = nullptr;
        size_t       capacity = 0;
        size_t       head = 0;
        size_t       count = 0;
    };

    osc::Mutex g_protect_mutex;
    std::atomic<uintptr_t> g_protect_owner{0};
    int        g_protect_depth = 0;

    u32_t Remaining(u32_t timeout, uint64_t start) {
        const uint64_t elapsed = osc::NowMs() - start;
        return elapsed >= timeout ? 0 : static_cast<u32_t>(timeout - elapsed);
    }

    u32_t Elapsed(uint64_t start) {
        return static_cast<u32_t>(osc::NowMs() - start);
    }

    struct ThreadStart {
        lwip_thread_fn fn;
        void          *arg;
    };

    void ThreadTrampoline(void *raw) {
        ThreadStart start = *static_cast<ThreadStart *>(raw);
        delete static_cast<ThreadStart *>(raw);
        start.fn(start.arg);
    }

}

extern "C" {
void ldn_lwip_diag(const char *fmt, ...) {
    char buffer[0x200];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    NetLog("lwip: %s", buffer);
}

void ldn_lwip_assert(const char *message, const char *file, int line) {
    NetLog("lwip assertion \"%s\" failed at %s:%d", message, file, line);
#ifdef __SWITCH__
    diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_ShouldNotHappen));
#else
    std::fprintf(stderr, "lwip assertion \"%s\" failed at %s:%d\n", message, file, line);
    std::abort();
#endif
}

uint32_t ldn_lwip_rand(void) {
#ifdef __SWITCH__
    u32 value = 0;
    randomGet(&value, sizeof(value));
    return value;
#else
    static thread_local std::mt19937 engine{std::random_device{}()};
    return static_cast<uint32_t>(engine());
#endif
}

void sys_init(void) {}

u32_t sys_now(void) {
    return static_cast<u32_t>(osc::NowMs());
}

sys_prot_t sys_arch_protect(void) {
    const uintptr_t self = osc::CurrentThreadId();
    if (g_protect_owner.load(std::memory_order_relaxed) == self) {
        ++g_protect_depth;
        return 0;
    }
    g_protect_mutex.Lock();
    g_protect_owner.store(self, std::memory_order_relaxed);
    g_protect_depth = 1;
    return 0;
}

void sys_arch_unprotect(sys_prot_t) {
    if (--g_protect_depth == 0) {
        g_protect_owner.store(0, std::memory_order_relaxed);
        g_protect_mutex.Unlock();
    }
}

err_t sys_sem_new(sys_sem_t *sem, u8_t count) {
    auto *s = new (std::nothrow) LwipSemaphore();
    if (s == nullptr) {
        *sem = nullptr;
        return ERR_MEM;
    }
    s->count = count;
    *sem = s;
    return ERR_OK;
}

void sys_sem_free(sys_sem_t *sem) {
    delete static_cast<LwipSemaphore *>(*sem);
    *sem = nullptr;
}

void sys_sem_signal(sys_sem_t *sem) {
    auto *s = static_cast<LwipSemaphore *>(*sem);
    osc::ScopedLock lock(s->mutex);
    ++s->count;
    s->cv.Signal();
}

u32_t sys_arch_sem_wait(sys_sem_t *sem, u32_t timeout) {
    auto *s = static_cast<LwipSemaphore *>(*sem);
    const uint64_t start = osc::NowMs();
    osc::ScopedLock lock(s->mutex);
    while (s->count == 0) {
        if (timeout == 0) {
            s->cv.Wait(s->mutex);
        } else {
            const u32_t left = Remaining(timeout, start);
            if (left == 0) {
                return SYS_ARCH_TIMEOUT;
            }
            s->cv.WaitFor(s->mutex, static_cast<uint64_t>(left) * 1'000'000ull);
        }
    }
    --s->count;
    return Elapsed(start);
}

void *ldn_lwip_malloc(size_t size) {
    return osc::BigAlloc(size);
}

void *ldn_lwip_calloc(size_t count, size_t size) {
    if (size != 0 && count > SIZE_MAX / size) {
        return nullptr;
    }
    void *p = osc::BigAlloc(count * size);
    if (p != nullptr) {
        std::memset(p, 0, count * size);
    }
    return p;
}

void ldn_lwip_free(void *pointer) {
    osc::BigFree(pointer);
}

static thread_local sys_sem_t t_netconn_sem = nullptr;

void sys_arch_netconn_sem_alloc(void) {
    if (t_netconn_sem == nullptr) {
        sys_sem_new(&t_netconn_sem, 0);
    }
}

sys_sem_t *sys_arch_netconn_sem_get(void) {
    sys_arch_netconn_sem_alloc();
    return &t_netconn_sem;
}

void sys_arch_netconn_sem_free(void) {
    if (t_netconn_sem != nullptr) {
        sys_sem_free(&t_netconn_sem);
        t_netconn_sem = nullptr;
    }
}

err_t sys_mutex_new(sys_mutex_t *mutex) {
    auto *m = new (std::nothrow) MutexBox();
    *mutex = m;
    return m != nullptr ? ERR_OK : ERR_MEM;
}

void sys_mutex_free(sys_mutex_t *mutex) {
    delete static_cast<MutexBox *>(*mutex);
    *mutex = nullptr;
}

void sys_mutex_lock(sys_mutex_t *mutex) {
    static_cast<MutexBox *>(*mutex)->mutex.Lock();
}

void sys_mutex_unlock(sys_mutex_t *mutex) {
    static_cast<MutexBox *>(*mutex)->mutex.Unlock();
}

err_t sys_mbox_new(sys_mbox_t *mbox, int size) {
    auto *m = new (std::nothrow) Mailbox();
    if (m == nullptr) {
        *mbox = nullptr;
        return ERR_MEM;
    }
    m->capacity = size > 0 ? static_cast<size_t>(size) : 128;
    m->slots = new (std::nothrow) void *[m->capacity];
    if (m->slots == nullptr) {
        delete m;
        *mbox = nullptr;
        return ERR_MEM;
    }
    *mbox = m;
    return ERR_OK;
}

void sys_mbox_free(sys_mbox_t *mbox) {
    auto *m = static_cast<Mailbox *>(*mbox);
    if (m != nullptr) {
        delete[] m->slots;
        delete m;
    }
    *mbox = nullptr;
}

static void MailboxPushLocked(Mailbox *m, void *msg) {
    m->slots[(m->head + m->count) % m->capacity] = msg;
    ++m->count;
    m->not_empty.Signal();
}

void sys_mbox_post(sys_mbox_t *mbox, void *msg) {
    auto *m = static_cast<Mailbox *>(*mbox);
    osc::ScopedLock lock(m->mutex);
    while (m->count == m->capacity) {
        m->not_full.Wait(m->mutex);
    }
    MailboxPushLocked(m, msg);
}

err_t sys_mbox_trypost(sys_mbox_t *mbox, void *msg) {
    auto *m = static_cast<Mailbox *>(*mbox);
    osc::ScopedLock lock(m->mutex);
    if (m->count == m->capacity) {
        return ERR_MEM;
    }
    MailboxPushLocked(m, msg);
    return ERR_OK;
}

err_t sys_mbox_trypost_fromisr(sys_mbox_t *mbox, void *msg) {
    return sys_mbox_trypost(mbox, msg);
}

static void *MailboxPopLocked(Mailbox *m) {
    void *msg = m->slots[m->head];
    m->head = (m->head + 1) % m->capacity;
    --m->count;
    m->not_full.Signal();
    return msg;
}

u32_t sys_arch_mbox_fetch(sys_mbox_t *mbox, void **msg, u32_t timeout) {
    auto *m = static_cast<Mailbox *>(*mbox);
    const uint64_t start = osc::NowMs();
    osc::ScopedLock lock(m->mutex);
    while (m->count == 0) {
        if (timeout == 0) {
            m->not_empty.Wait(m->mutex);
        } else {
            const u32_t left = Remaining(timeout, start);
            if (left == 0) {
                if (msg != nullptr) {
                    *msg = nullptr;
                }
                return SYS_ARCH_TIMEOUT;
            }
            m->not_empty.WaitFor(m->mutex, static_cast<uint64_t>(left) * 1'000'000ull);
        }
    }
    void *value = MailboxPopLocked(m);
    if (msg != nullptr) {
        *msg = value;
    }
    return Elapsed(start);
}

u32_t sys_arch_mbox_tryfetch(sys_mbox_t *mbox, void **msg) {
    auto *m = static_cast<Mailbox *>(*mbox);
    osc::ScopedLock lock(m->mutex);
    if (m->count == 0) {
        return SYS_MBOX_EMPTY;
    }
    void *value = MailboxPopLocked(m);
    if (msg != nullptr) {
        *msg = value;
    }
    return 0;
}

sys_thread_t sys_thread_new(const char *name, lwip_thread_fn thread, void *arg, int stacksize, int prio) {
    (void)name;
    auto *t = new (std::nothrow) osc::Thread();
    auto *start = new (std::nothrow) ThreadStart{thread, arg};
    if (t == nullptr || start == nullptr ||
        !t->Start(ThreadTrampoline, start, stacksize > 0 ? static_cast<size_t>(stacksize) : 0x4000,
                  prio > 0 ? prio : osc::PriorityNetwork)) {
        NetLog("lwip: could not start thread %s", name != nullptr ? name : "?");
        delete start;
        delete t;
        return nullptr;
    }
    return t;
}

}
