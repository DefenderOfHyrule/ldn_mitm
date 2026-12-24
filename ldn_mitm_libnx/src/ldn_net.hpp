#pragma once

#include <cstddef>
#include <cstdint>

namespace ldn_net {
    struct Addr {
        uint32_t ip   = 0;
        uint16_t port = 0;
    };

    enum PollFlags : short {
        PollIn  = 1 << 0,
        PollErr = 1 << 1,
        PollHup = 1 << 2,
    };

    struct PollEntry {
        int   fd;
        short revents;
    };

    class Backend {
        public:
            virtual ~Backend() = default;

            virtual const char *Name() const = 0;

            virtual int  Socket(bool stream) = 0;
            virtual void Close(int fd) = 0;
            virtual int  Bind(int fd, const Addr &local) = 0;
            virtual int  Listen(int fd, int backlog) = 0;
            virtual int  Accept(int fd, Addr *peer) = 0;
            virtual int  Connect(int fd, const Addr &remote) = 0;
            virtual long Send(int fd, const void *data, size_t size, const Addr *to) = 0;
            virtual long Recv(int fd, void *data, size_t size, Addr *from) = 0;
            virtual int  SetBroadcast(int fd) = 0;
            virtual int  SetReuseAddr(int fd) = 0;
            virtual int  Poll(PollEntry *entries, size_t count, int timeout_ms) = 0;
    };

    Backend &Real();
    Backend &Virtual();

    bool PrepareVirtualStack(uint32_t address, uint32_t netmask);

}
