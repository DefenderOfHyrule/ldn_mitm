#include "ldn_net.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace ldn_net {
    namespace {
        sockaddr_in ToSockaddr(const Addr &a) {
            sockaddr_in s = {};
            s.sin_family = AF_INET;
            s.sin_addr.s_addr = htonl(a.ip);
            s.sin_port = htons(a.port);
            return s;
        }

        void FromSockaddr(const sockaddr_in &s, Addr *a) {
            if (a != nullptr) {
                a->ip = ntohl(s.sin_addr.s_addr);
                a->port = ntohs(s.sin_port);
            }
        }

        class RealBackend final : public Backend {
            public:
                const char *Name() const override { return "real"; }

                int Socket(bool stream) override {
                    return ::socket(AF_INET, stream ? SOCK_STREAM : SOCK_DGRAM, 0);
                }

                void Close(int fd) override {
                    if (fd >= 0) {
                        ::close(fd);
                    }
                }

                int Bind(int fd, const Addr &local) override {
                    const sockaddr_in s = ToSockaddr(local);
                    return ::bind(fd, reinterpret_cast<const sockaddr *>(&s), sizeof(s));
                }

                int Listen(int fd, int backlog) override {
                    return ::listen(fd, backlog);
                }

                int Accept(int fd, Addr *peer) override {
                    sockaddr_in s = {};
                    socklen_t len = sizeof(s);
                    const int rc = ::accept(fd, reinterpret_cast<sockaddr *>(&s), &len);
                    if (rc >= 0) {
                        FromSockaddr(s, peer);
                    }
                    return rc;
                }

                int Connect(int fd, const Addr &remote) override {
                    const sockaddr_in s = ToSockaddr(remote);
                    return ::connect(fd, reinterpret_cast<const sockaddr *>(&s), sizeof(s));
                }

                long Send(int fd, const void *data, size_t size, const Addr *to) override {
                    if (to == nullptr) {
                        return ::sendto(fd, data, size, 0, nullptr, 0);
                    }
                    const sockaddr_in s = ToSockaddr(*to);
                    return ::sendto(fd, data, size, 0, reinterpret_cast<const sockaddr *>(&s), sizeof(s));
                }

                long Recv(int fd, void *data, size_t size, Addr *from) override {
                    sockaddr_in s = {};
                    socklen_t len = sizeof(s);
                    const long rc = ::recvfrom(fd, data, size, 0, reinterpret_cast<sockaddr *>(&s), &len);
                    if (rc >= 0) {
                        FromSockaddr(s, from);
                    }
                    return rc;
                }

                int SetBroadcast(int fd) override {
                    int one = 1;
                    return ::setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
                }

                int SetReuseAddr(int fd) override {
                    int one = 1;
                    return ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
                }

                int Poll(PollEntry *entries, size_t count, int timeout_ms) override {
                    constexpr size_t MaxPoll = 32;
                    if (count > MaxPoll) {
                        return -1;
                    }
                    struct pollfd pfds[MaxPoll];
                    for (size_t i = 0; i < count; ++i) {
                        pfds[i].fd = entries[i].fd;
                        pfds[i].events = POLLIN;
                        pfds[i].revents = 0;
                    }
                    const int rc = ::poll(pfds, count, timeout_ms);
                    for (size_t i = 0; i < count; ++i) {
                        short r = 0;
                        if (rc > 0) {
                            if (pfds[i].revents & (POLLIN | POLLPRI)) { r |= PollIn; }
                            if (pfds[i].revents & (POLLERR | POLLNVAL)) { r |= PollErr; }
                            if (pfds[i].revents & POLLHUP) { r |= PollHup; }
                        }
                        entries[i].revents = r;
                    }
                    return rc;
                }
        };

    }

    Backend &Real() {
        static RealBackend backend;
        return backend;
    }

}
