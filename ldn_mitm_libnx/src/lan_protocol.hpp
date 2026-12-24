#pragma once
#include "debug.hpp"
#include "ldn_net.hpp"
#include <functional>
#include <sys/types.h>

enum class LANPacketType : u8 {
    Scan,
    ScanResp,
    Connect,
    SyncNetwork,
};

typedef std::function<int(LANPacketType, const void *, size_t)> ReplyFunc;
typedef std::function<int(LANPacketType, const void *, size_t, ReplyFunc)> MessageCallback;

class Pollable {
    public:
        virtual int getFd() = 0;
        virtual int onRead() = 0;
        virtual void onClose() = 0;
        static int Poll(ldn_net::Backend &net, Pollable *fds[], size_t nfds, int timeout = 100);
};

struct LANPacketHeader {
    u32 magic;
    LANPacketType type;
    u8 compressed;
    u16 length;
    u16 decompress_length;
    u8 _reserved[2];
};
class LanSocket {
    protected:
        static const int BufferSize = 2048;
        static const u32 LANMagic = 0x11451400;
        ldn_net::Backend &net;
        int fd;
        u8 buffer[BufferSize];
        u16 recvSize;
        void resetRecvSize();
        void prepareHeader(LANPacketHeader &header, LANPacketType type);
        int compress(const void *input, size_t input_size, uint8_t *output, size_t *output_size);
        int decompress(const void *input, size_t input_size, uint8_t *output, size_t *output_size);
        int recvPartPacket(u8 *buffer, size_t bufLen, ldn_net::Addr *addr);
        ldn_net::Addr m_lastSender{};
        virtual ssize_t recvfrom(void *buf, size_t len, ldn_net::Addr *addr) = 0;
        virtual int sendto(const void *buf, size_t len, const ldn_net::Addr *addr) = 0;
    public:
        LanSocket(ldn_net::Backend &net, int fd) : net(net), fd(fd), recvSize(0) {};
        virtual ~LanSocket();
        int sendPacket(LANPacketType type, const void *data, size_t size);
        int sendPacket(LANPacketType type, const void *data, size_t size, const ldn_net::Addr *addr);
        int recvPacket(MessageCallback callback);
        const ldn_net::Addr &lastSender() const { return m_lastSender; }
        void close();
        bool isClosed() { return this->fd == -1; };
        int getFd() { return this->fd; };
        ldn_net::Backend &backend() { return this->net; };
};
class TcpLanSocketBase : public LanSocket {
    protected:
        virtual ssize_t recvfrom(void *buf, size_t len, ldn_net::Addr *addr);
        virtual int sendto(const void *buf, size_t len, const ldn_net::Addr *addr);
    public:
        TcpLanSocketBase(ldn_net::Backend &net, int fd) : LanSocket(net, fd) {};
};
class UdpLanSocketBase : public LanSocket {
    protected:
        virtual u32 getBroadcast() = 0;
        virtual ssize_t recvfrom(void *buf, size_t len, ldn_net::Addr *addr);
        virtual int sendto(const void *buf, size_t len, const ldn_net::Addr *addr);
        u16 listenPort;
    public:
        int sendBroadcast(LANPacketType type, const void *data, size_t size);
        int sendBroadcast(LANPacketType type);
        UdpLanSocketBase(ldn_net::Backend &net, int fd, u16 listenPort) : LanSocket(net, fd), listenPort(listenPort) {};
};
