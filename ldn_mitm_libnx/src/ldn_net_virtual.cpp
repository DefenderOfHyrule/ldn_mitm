#include "ldn_net.hpp"
#include "net/vnet.hpp"

namespace ldn_net {
    namespace {
        int Posix(int rc) {
            return rc < 0 ? -1 : rc;
        }

        class VirtualBackend final : public Backend {
            public:
                const char *Name() const override { return "virtual"; }

                int Socket(bool stream) override {
                    return Posix(vnet::Socket(stream ? vnet::abi::SockStream : vnet::abi::SockDgram, 0));
                }

                void Close(int fd) override {
                    if (fd >= 0) {
                        vnet::Close(fd);
                    }
                }

                int Bind(int fd, const Addr &local) override {
                    return Posix(vnet::Bind(fd, {local.ip, local.port}));
                }

                int Listen(int fd, int backlog) override {
                    return Posix(vnet::Listen(fd, backlog));
                }

                int Accept(int fd, Addr *peer) override {
                    vnet::Endpoint ep;
                    const int rc = vnet::Accept(fd, &ep);
                    if (rc >= 0 && peer != nullptr) {
                        peer->ip = ep.ip;
                        peer->port = ep.port;
                    }
                    return Posix(rc);
                }

                int Connect(int fd, const Addr &remote) override {
                    return Posix(vnet::Connect(fd, {remote.ip, remote.port}));
                }

                long Send(int fd, const void *data, size_t size, const Addr *to) override {
                    if (to == nullptr) {
                        const long rc = vnet::SendTo(fd, data, size, 0, nullptr);
                        return rc < 0 ? -1 : rc;
                    }
                    const vnet::Endpoint ep{to->ip, to->port};
                    const long rc = vnet::SendTo(fd, data, size, 0, &ep);
                    return rc < 0 ? -1 : rc;
                }

                long Recv(int fd, void *data, size_t size, Addr *from) override {
                    vnet::Endpoint ep;
                    const long rc = vnet::RecvFrom(fd, data, size, 0, &ep);
                    if (rc < 0) {
                        return -1;
                    }
                    if (from != nullptr) {
                        from->ip = ep.ip;
                        from->port = ep.port;
                    }
                    return rc;
                }

                int SetBroadcast(int fd) override {
                    const int one = 1;
                    return Posix(vnet::SetSockOpt(fd, vnet::abi::SolSocket, vnet::abi::SoBroadcast, &one, sizeof(one)));
                }

                int SetReuseAddr(int fd) override {
                    const int one = 1;
                    return Posix(vnet::SetSockOpt(fd, vnet::abi::SolSocket, vnet::abi::SoReuseAddr, &one, sizeof(one)));
                }

                int Poll(PollEntry *entries, size_t count, int timeout_ms) override {
                    constexpr size_t MaxPoll = 32;
                    if (count > MaxPoll) {
                        return -1;
                    }
                    vnet::PollFd pfds[MaxPoll];
                    for (size_t i = 0; i < count; ++i) {
                        pfds[i].vfd = entries[i].fd;
                        pfds[i].events = vnet::abi::PollIn;
                        pfds[i].revents = 0;
                    }
                    const int rc = vnet::Poll(pfds, count, timeout_ms);
                    for (size_t i = 0; i < count; ++i) {
                        short r = 0;
                        if (rc > 0) {
                            if (pfds[i].revents & (vnet::abi::PollIn | vnet::abi::PollPri)) { r |= PollIn; }
                            if (pfds[i].revents & (vnet::abi::PollErr | vnet::abi::PollNval)) { r |= PollErr; }
                            if (pfds[i].revents & vnet::abi::PollHup) { r |= PollHup; }
                        }
                        entries[i].revents = r;
                    }
                    return rc < 0 ? -1 : rc;
                }
        };

    }

    bool PrepareVirtualStack(uint32_t address, uint32_t netmask) {
        if (vnet::Address() != address || vnet::Netmask() != netmask) {
            vnet::SetAddress(address, netmask);
        }
        return vnet::Start();
    }

    Backend &Virtual() {
        static VirtualBackend backend;
        return backend;
    }

}
