#pragma once

#include <cstddef>
#include <cstdint>

namespace vnet {
    namespace abi {
        constexpr int AfInet        = 2;
        constexpr int SockStream    = 1;
        constexpr int SockDgram     = 2;
        constexpr int SockNonBlock  = 0x20000000;
        constexpr int SockCloExec   = 0x10000000;
        constexpr int SockTypeMask  = 0x0FFFFFFF;

        constexpr int MsgOob        = 0x01;
        constexpr int MsgPeek       = 0x02;
        constexpr int MsgWaitAll    = 0x40;
        constexpr int MsgDontWait   = 0x80;

        constexpr int16_t PollIn     = 0x0001;
        constexpr int16_t PollPri    = 0x0002;
        constexpr int16_t PollOut    = 0x0004;
        constexpr int16_t PollErr    = 0x0008;
        constexpr int16_t PollHup    = 0x0010;
        constexpr int16_t PollNval   = 0x0020;
        constexpr int16_t PollRdNorm = 0x0040;
        constexpr int16_t PollRdBand = 0x0080;
        constexpr int16_t PollWrBand = 0x0100;

        constexpr int SolSocket     = 0xFFFF;
        constexpr int SoReuseAddr   = 0x0004;
        constexpr int SoKeepAlive   = 0x0008;
        constexpr int SoBroadcast   = 0x0020;
        constexpr int SoLinger      = 0x0080;
        constexpr int SoReusePort   = 0x0200;
        constexpr int SoSndBuf      = 0x1001;
        constexpr int SoRcvBuf      = 0x1002;
        constexpr int SoSndTimeo    = 0x1005;
        constexpr int SoRcvTimeo    = 0x1006;
        constexpr int SoError       = 0x1007;
        constexpr int SoType        = 0x1008;

        constexpr int IpProtoIp     = 0;
        constexpr int IpProtoTcp    = 6;
        constexpr int IpProtoUdp    = 17;
        constexpr int IpTos         = 3;
        constexpr int IpTtl         = 4;
        constexpr int TcpNoDelay    = 0x01;
        constexpr int TcpKeepIdle   = 0x100;
        constexpr int TcpKeepIntvl  = 0x200;
        constexpr int TcpKeepCnt    = 0x400;

        constexpr int FGetFl        = 3;
        constexpr int FSetFl        = 4;
        constexpr int ONonBlock     = 0x800;

        constexpr uint32_t FionBio  = 0x8004667E;
        constexpr uint32_t FionRead = 0x4004667F;

        constexpr int EIntr         = 4;
        constexpr int EIo           = 5;
        constexpr int EBadf         = 9;
        constexpr int EAgain        = 11;
        constexpr int ENoMem        = 12;
        constexpr int EFault        = 14;
        constexpr int EInval        = 22;
        constexpr int EMFile        = 24;
        constexpr int EPipe         = 32;
        constexpr int ENotSock      = 88;
        constexpr int EDestAddrReq  = 89;
        constexpr int EMsgSize      = 90;
        constexpr int ENoProtoOpt   = 92;
        constexpr int EProtoNoSupport = 93;
        constexpr int EOpNotSupp    = 95;
        constexpr int EAfNoSupport  = 97;
        constexpr int EAddrInUse    = 98;
        constexpr int EAddrNotAvail = 99;
        constexpr int ENetUnreach   = 101;
        constexpr int EConnAborted  = 103;
        constexpr int EConnReset    = 104;
        constexpr int ENoBufs       = 105;
        constexpr int EIsConn       = 106;
        constexpr int ENotConn      = 107;
        constexpr int ETimedOut     = 110;
        constexpr int EConnRefused  = 111;
        constexpr int EHostUnreach  = 113;
        constexpr int EAlready      = 114;
        constexpr int EInProgress   = 115;
    }

    struct Endpoint {
        uint32_t ip   = 0;
        uint16_t port = 0;
    };

    struct PollFd {
        int     vfd;
        int16_t events;
        int16_t revents;
    };

    void ThreadExit();

    bool Start();
    bool Started();

    void SetAddress(uint32_t ip, uint32_t netmask);
    uint32_t Address();
    uint32_t Netmask();

    bool IsVirtualDestination(uint32_t ip);

    using OutputFn = void (*)(const uint8_t *packet, size_t length, void *context);
    void SetOutput(OutputFn output, void *context);

    bool Input(const uint8_t *packet, size_t length);

    int  Socket(int type, int protocol);
    int  Close(int vfd);
    int  Bind(int vfd, const Endpoint &local);
    int  Connect(int vfd, const Endpoint &remote);
    int  Listen(int vfd, int backlog);
    int  Accept(int vfd, Endpoint *peer);
    long SendTo(int vfd, const void *data, size_t length, int flags, const Endpoint *to);
    long RecvFrom(int vfd, void *data, size_t length, int flags, Endpoint *from);
    int  Shutdown(int vfd, int how);
    int  SetNonBlocking(int vfd, bool enable);
    int  SetSockOpt(int vfd, int level, int name, const void *value, size_t length);
    int  GetSockOpt(int vfd, int level, int name, void *value, size_t *length);
    int  GetSockName(int vfd, Endpoint *local);
    int  GetPeerName(int vfd, Endpoint *remote);
    int  BytesAvailable(int vfd);
    int  Poll(PollFd *fds, size_t count, int timeout_ms);

}
