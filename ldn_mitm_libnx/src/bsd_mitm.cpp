#include "bsd_mitm.hpp"

#include "debug.hpp"
#include "ldn_net.hpp"
#include "net/relay_client.hpp"
#include "net/vnet.hpp"
#include "os_compat.hpp"
#include "settings.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <new>
#include <vector>

namespace bsd_mitm {
    namespace abi = vnet::abi;

    namespace {
        enum Cmd : u32 {
            Cmd_RegisterClient     = 0,
            Cmd_StartMonitoring    = 1,
            Cmd_Socket             = 2,
            Cmd_SocketExempt       = 3,
            Cmd_Select             = 5,
            Cmd_Poll               = 6,
            Cmd_Recv               = 8,
            Cmd_RecvFrom           = 9,
            Cmd_Send               = 10,
            Cmd_SendTo             = 11,
            Cmd_Accept             = 12,
            Cmd_Bind               = 13,
            Cmd_Connect            = 14,
            Cmd_GetPeerName        = 15,
            Cmd_GetSockName        = 16,
            Cmd_GetSockOpt         = 17,
            Cmd_Listen             = 18,
            Cmd_Ioctl              = 19,
            Cmd_Fcntl              = 20,
            Cmd_SetSockOpt         = 21,
            Cmd_Shutdown           = 22,
            Cmd_ShutdownAllSockets = 23,
            Cmd_Write              = 24,
            Cmd_Read               = 25,
            Cmd_Close              = 26,
        };

        constexpr s32 AfInet = 2;

        struct SockAddrIn {
            u8  len;
            u8  family;
            u16 port_be;
            u32 addr_be;
            u8  zero[8];
        };
        static_assert(sizeof(SockAddrIn) == 16);

        struct HzPollFd {
            s32 fd;
            s16 events;
            s16 revents;
        };
        static_assert(sizeof(HzPollFd) == 8);

        struct SelectIn {
            s32 nfds;
            u32 pad;
            s64 sec;
            s64 usec;
            u8  is_null;
            u8  pad2[7];
        };
        static_assert(sizeof(SelectIn) == 32);

        struct RetErrno {
            s32 ret;
            s32 err;
        };

        struct RetErrnoLen {
            s32 ret;
            s32 err;
            u32 len;
        };

        u16 Swap16(u16 v) { return static_cast<u16>((v >> 8) | (v << 8)); }
        u32 Swap32(u32 v) { return __builtin_bswap32(v); }

        bool ParseAddr(const u8 *data, size_t size, vnet::Endpoint *out) {
            if (data == nullptr || size < 8) {
                return false;
            }
            SockAddrIn a = {};
            std::memcpy(&a, data, size < sizeof(a) ? size : sizeof(a));
            if (a.family != AfInet) {
                return false;
            }
            out->ip = Swap32(a.addr_be);
            out->port = Swap16(a.port_be);
            return true;
        }

        SockAddrIn MakeAddr(const vnet::Endpoint &ep) {
            SockAddrIn a = {};
            a.len = sizeof(a);
            a.family = AfInet;
            a.port_be = Swap16(ep.port);
            a.addr_be = Swap32(ep.ip);
            return a;
        }

        bool VirtualLanReady() {
            return vnet::Started() && vnet::Netmask() != 0;
        }

        bool IsVirtual(u32 ip) {
            return VirtualLanReady() && ip != 0 && vnet::IsVirtualDestination(ip);
        }

        bool IsOurVirtualAddress(u32 ip) {
            return VirtualLanReady() && ip == vnet::Address();
        }

        enum class Mode : u8 { Real, Hybrid, Virtual };

        struct SavedOpt {
            s32 level;
            s32 name;
            u8  len;
            u8  value[16];
        };

        struct SockEntry {
            s32  type = abi::SockDgram;
            bool inet = true;
            Mode mode = Mode::Real;
            int  vfd = -1;
            bool nonblocking = false;
            bool real_bound = false;
            u16  port = 0;
            bool listening = false;
            s64  rcvtimeo_ms = 0;
            SavedOpt opts[8] = {};
            u8   num_opts = 0;
        };

        struct TrafficStats {
            u32 virtual_sent = 0;
            u32 virtual_send_errors = 0;
            u32 virtual_received = 0;
            u32 real_received = 0;
            vnet::Endpoint last_to{};
            vnet::Endpoint last_from{};
            u64 last_log_ms = 0;
            u32 logged_sent = 0, logged_received = 0, logged_real = 0, logged_errors = 0;
        };

        struct ProcessState {
            u64 pid = 0;
            int refs = 0;
            osc::Mutex mutex;
            std::map<s32, SockEntry> socks;
            std::vector<Handle> kept_forwards;
            TrafficStats traffic;
            bool relay_held = false;
        };

        void HoldRelay(ProcessState *p) {
            {
                osc::ScopedLock lock(p->mutex);
                if (p->relay_held) {
                    return;
                }
                p->relay_held = true;
            }
            char server[settings::ServerMax];
            settings::GetServer(server, sizeof(server));
            relay::Acquire(server);
            LogFormat("bsd: process %llu uses the virtual LAN: relay to %s", static_cast<unsigned long long>(p->pid), server);
        }

        void LogIp(char *out, size_t size, const vnet::Endpoint &ep) {
            std::snprintf(out, size, "%u.%u.%u.%u:%u", (ep.ip >> 24) & 0xFF, (ep.ip >> 16) & 0xFF, (ep.ip >> 8) & 0xFF,
                          ep.ip & 0xFF, ep.port);
        }

        void MaybeLogTraffic(ProcessState *p, bool force = false) {
            TrafficStats t;
            {
                osc::ScopedLock lock(p->mutex);
                TrafficStats &s = p->traffic;
                const bool changed = s.virtual_sent != s.logged_sent || s.virtual_received != s.logged_received ||
                                     s.real_received != s.logged_real || s.virtual_send_errors != s.logged_errors;
                const u64 now = osc::NowMs();
                if (!changed || (!force && now - s.last_log_ms < 5000)) {
                    return;
                }
                s.last_log_ms = now;
                s.logged_sent = s.virtual_sent;
                s.logged_received = s.virtual_received;
                s.logged_real = s.real_received;
                s.logged_errors = s.virtual_send_errors;
                t = s;
            }
            char to[32], from[32];
            LogIp(to, sizeof(to), t.last_to);
            LogIp(from, sizeof(from), t.last_from);
            LogFormat("bsd: pid %llu traffic: virtual sent %u (last to %s, %u errors), virtual received %u (last from %s), "
                      "real received %u", static_cast<unsigned long long>(p->pid), t.virtual_sent, to,
                      t.virtual_send_errors, t.virtual_received, from, t.real_received);
        }

        osc::Mutex g_procs_mutex;
        std::map<u64, ProcessState *> g_procs;

        ProcessState *AcquireProcess(u64 pid) {
            osc::ScopedLock lock(g_procs_mutex);
            auto it = g_procs.find(pid);
            ProcessState *p;
            if (it == g_procs.end()) {
                p = new (std::nothrow) ProcessState();
                if (p == nullptr) {
                    return nullptr;
                }
                p->pid = pid;
                g_procs[pid] = p;
            } else {
                p = it->second;
            }
            ++p->refs;
            return p;
        }

        void ReleaseProcess(ProcessState *p) {
            MaybeLogTraffic(p, true);
            {
                osc::ScopedLock lock(g_procs_mutex);
                if (--p->refs > 0) {
                    return;
                }
                g_procs.erase(p->pid);
            }
            for (auto &kv : p->socks) {
                if (kv.second.vfd >= 0) {
                    vnet::Close(kv.second.vfd);
                }
            }
            for (Handle h : p->kept_forwards) {
                svcCloseHandle(h);
            }
            if (p->relay_held) {
                relay::Release();
            }
            LogFormat("bsd: process %llu released (%zu sockets)", static_cast<unsigned long long>(p->pid), p->socks.size());
            delete p;
        }

        class RealBsd {
            public:
                void Init(Handle session) {
                    m_srv.session = session;
                    m_srv.own_handle = 0;
                    m_srv.object_id = 0;
                    m_srv.pointer_buffer_size = 0;
                }

                void SetObjectId(u32 object_id) { m_srv.object_id = object_id; }

                s32 Socket(s32 domain, s32 type, s32 protocol, s32 *err, u32 cmd = Cmd_Socket) {
                    const struct { s32 d, t, p; } in = {domain, type, protocol};
                    return this->Call(cmd, &in, sizeof(in), nullptr, 0, {}, err);
                }

                s32 Bind(s32 fd, const SockAddrIn *addr, s32 *err) {
                    SfDispatchParams p = {};
                    p.buffer_attrs.attr0 = SfBufferAttr_HipcAutoSelect | SfBufferAttr_In;
                    p.buffers[0] = {addr, sizeof(*addr)};
                    return this->Call(Cmd_Bind, &fd, sizeof(fd), nullptr, 0, p, err);
                }

                s32 GetSockName(s32 fd, SockAddrIn *addr, s32 *err) {
                    SfDispatchParams p = {};
                    p.buffer_attrs.attr0 = SfBufferAttr_HipcAutoSelect | SfBufferAttr_Out;
                    p.buffers[0] = {addr, sizeof(*addr)};
                    u32 len = 0;
                    return this->Call(Cmd_GetSockName, &fd, sizeof(fd), &len, sizeof(len), p, err);
                }

                s32 GetSockOpt(s32 fd, s32 level, s32 name, void *value, u32 size, s32 *err) {
                    const struct { s32 fd, level, name; } in = {fd, level, name};
                    SfDispatchParams p = {};
                    p.buffer_attrs.attr0 = SfBufferAttr_HipcAutoSelect | SfBufferAttr_Out;
                    p.buffers[0] = {value, size};
                    u32 len = 0;
                    return this->Call(Cmd_GetSockOpt, &in, sizeof(in), &len, sizeof(len), p, err);
                }

                s32 RecvFrom(s32 fd, void *buf, size_t size, s32 flags, SockAddrIn *from, u32 *from_len, s32 *err) {
                    const struct { s32 fd, flags; } in = {fd, flags};
                    SfDispatchParams p = {};
                    p.buffer_attrs.attr0 = SfBufferAttr_HipcAutoSelect | SfBufferAttr_Out;
                    p.buffer_attrs.attr1 = SfBufferAttr_HipcAutoSelect | SfBufferAttr_Out;
                    p.buffers[0] = {buf, size};
                    p.buffers[1] = {from, from != nullptr ? sizeof(*from) : 0};
                    u32 len = 0;
                    const s32 ret = this->Call(Cmd_RecvFrom, &in, sizeof(in), &len, sizeof(len), p, err);
                    if (from_len != nullptr) {
                        *from_len = len;
                    }
                    return ret;
                }

                s32 Accept(s32 fd, SockAddrIn *from, u32 *from_len, s32 *err) {
                    SfDispatchParams p = {};
                    p.buffer_attrs.attr0 = SfBufferAttr_HipcAutoSelect | SfBufferAttr_Out;
                    p.buffers[0] = {from, sizeof(*from)};
                    u32 len = 0;
                    const s32 ret = this->Call(Cmd_Accept, &fd, sizeof(fd), &len, sizeof(len), p, err);
                    *from_len = len;
                    return ret;
                }

                s32 Poll(HzPollFd *fds, u32 count, s32 timeout, s32 *err) {
                    const struct { u32 nfds; s32 timeout; } in = {count, timeout};
                    SfDispatchParams p = {};
                    p.buffer_attrs.attr0 = SfBufferAttr_HipcAutoSelect | SfBufferAttr_In;
                    p.buffer_attrs.attr1 = SfBufferAttr_HipcAutoSelect | SfBufferAttr_Out;
                    p.buffers[0] = {fds, count * sizeof(HzPollFd)};
                    p.buffers[1] = {fds, count * sizeof(HzPollFd)};
                    return this->Call(Cmd_Poll, &in, sizeof(in), nullptr, 0, p, err);
                }

                s32 Close(s32 fd, s32 *err) {
                    return this->Call(Cmd_Close, &fd, sizeof(fd), nullptr, 0, {}, err);
                }

                s32 Listen(s32 fd, s32 backlog, s32 *err) {
                    const struct { s32 fd, backlog; } in = {fd, backlog};
                    return this->Call(Cmd_Listen, &in, sizeof(in), nullptr, 0, {}, err);
                }

            private:
                s32 Call(u32 cmd, const void *in, u32 in_size, void *extra, u32 extra_size, SfDispatchParams params, s32 *err) {
                    struct {
                        s32 ret;
                        s32 err;
                        u32 extra;
                    } out = {-1, abi::EIo, 0};
                    const Result rc = serviceDispatchImpl(&m_srv, cmd, in, in_size, &out, 8 + extra_size, params);
                    if (R_FAILED(rc)) {
                        LogFormat("bsd: real cmd %u failed %x", cmd, rc);
                        *err = abi::EIo;
                        return -1;
                    }
                    if (extra != nullptr && extra_size != 0) {
                        std::memcpy(extra, &out.extra, extra_size);
                    }
                    *err = out.ret < 0 ? out.err : 0;
                    return out.ret;
                }

                Service m_srv = {};
        };

        struct OutBuf {
            u8    *ptr = nullptr;
            size_t cap = 0;
            bool   is_pointer = false;
        };

        OutBuf GetOut(ldn_nx::Request &req, u32 index, size_t in_data_size) {
            OutBuf b;
            b.ptr = req.OutAutoSelect(index, in_data_size, &b.cap, &b.is_pointer);
            if (b.ptr == nullptr) {
                b.cap = 0;
            }
            return b;
        }

        void CommitOut(ldn_nx::Reply &reply, const OutBuf &b, size_t used) {
            if (b.is_pointer && b.ptr != nullptr) {
                reply.AddOutPointer(b.ptr, used <= b.cap ? used : b.cap);
            } else {
                reply.AddOutPointer(nullptr, 0);
            }
        }

        Result ReplyRet(ldn_nx::Reply &reply, s32 ret, s32 err) {
            auto *o = reply.Out<RetErrno>();
            if (o == nullptr) {
                return ldn_nx::ResultServerOutOfResource;
            }
            o->ret = ret;
            o->err = ret < 0 ? err : 0;
            return 0;
        }

        Result ReplyRetLen(ldn_nx::Reply &reply, s32 ret, s32 err, u32 len) {
            auto *o = reply.Out<RetErrnoLen>();
            if (o == nullptr) {
                return ldn_nx::ResultServerOutOfResource;
            }
            o->ret = ret;
            o->err = ret < 0 ? err : 0;
            o->len = len;
            return 0;
        }

        Result ReplyVnet(ldn_nx::Reply &reply, long rc) {
            return rc < 0 ? ReplyRet(reply, -1, static_cast<s32>(-rc)) : ReplyRet(reply, static_cast<s32>(rc), 0);
        }

        constexpr Result Forward = ldn_nx::ResultShouldForwardToSession;

        constexpr int HybridSliceMs = 10;

        class BsdService final : public ldn_nx::ServerObject {
            public:
                BsdService(ProcessState *proc, Handle forward, bool registered)
                    : m_proc(proc), m_registered(registered) {
                    m_real.Init(forward);
                    m_scratch = new (std::nothrow) u8[ScratchSize];
                    m_scratch_int = new (std::nothrow) s32(0);
                }

                ~BsdService() override {
                    delete[] m_scratch;
                    delete m_scratch_int;
                    if (m_proc != nullptr) {
                        ReleaseProcess(m_proc);
                    }
                }

                ldn_nx::ServerObject *Clone(Handle forward) override {
                    if (forward == 0) {
                        return nullptr;
                    }
                    ProcessState *proc = AcquireProcess(m_proc->pid);
                    if (proc == nullptr) {
                        return nullptr;
                    }
                    auto *clone = new (std::nothrow) BsdService(proc, forward, m_registered);
                    if (clone == nullptr) {
                        ReleaseProcess(proc);
                    }
                    return clone;
                }

                void OnConvertedToDomain(u32 forward_object_id) override {
                    LogFormat("bsd: pid %llu session became a domain (real object %u)",
                              static_cast<unsigned long long>(m_proc->pid), forward_object_id);
                    m_real.SetObjectId(forward_object_id);
                }

                u64 Pid() const { return m_proc->pid; }

                bool KeepForwardHandle(Handle forward) override {
                    if (m_registered) {
                        return false;
                    }
                    osc::ScopedLock lock(m_proc->mutex);
                    m_proc->kept_forwards.push_back(forward);
                    return true;
                }

                Result Invoke(ldn_nx::Request &req, ldn_nx::Reply &reply) override {
                    if (m_scratch == nullptr || m_scratch_int == nullptr) {
                        if (req.cmd_id == Cmd_RegisterClient || req.cmd_id == Cmd_StartMonitoring) {
                            m_registered = true;
                        }
                        return Forward;
                    }
                    switch (req.cmd_id) {
                        case Cmd_RegisterClient:
                        case Cmd_StartMonitoring:
                            m_registered = true;
                            return Forward;
                        case Cmd_Socket:
                        case Cmd_SocketExempt:  return this->DoSocket(req, reply);
                        case Cmd_Select:        return this->DoSelect(req, reply);
                        case Cmd_Poll:          return this->DoPoll(req, reply);
                        case Cmd_Recv:          return this->DoRecv(req, reply, false, 8);
                        case Cmd_Read:          return this->DoRecv(req, reply, false, 4);
                        case Cmd_RecvFrom:      return this->DoRecv(req, reply, true, 8);
                        case Cmd_Send:          return this->DoSend(req, reply, false, 8);
                        case Cmd_Write:         return this->DoSend(req, reply, false, 4);
                        case Cmd_SendTo:        return this->DoSend(req, reply, true, 8);
                        case Cmd_Accept:        return this->DoAccept(req, reply);
                        case Cmd_Bind:          return this->DoBind(req, reply);
                        case Cmd_Connect:       return this->DoConnect(req, reply);
                        case Cmd_GetPeerName:   return this->DoGetName(req, reply, true);
                        case Cmd_GetSockName:   return this->DoGetName(req, reply, false);
                        case Cmd_GetSockOpt:    return this->DoGetSockOpt(req, reply);
                        case Cmd_Listen:        return this->DoListen(req, reply);
                        case Cmd_Ioctl:         return this->DoIoctl(req, reply);
                        case Cmd_Fcntl:         return this->DoFcntl(req);
                        case Cmd_SetSockOpt:    return this->DoSetSockOpt(req);
                        case Cmd_Shutdown:      return this->DoShutdown(req);
                        case Cmd_ShutdownAllSockets: return this->DoShutdownAll(req);
                        case Cmd_Close:         return this->DoClose(req);
                        default:
                            return Forward;
                    }
                }

            private:
                bool Lookup(s32 fd, SockEntry *out) {
                    osc::ScopedLock lock(m_proc->mutex);
                    auto it = m_proc->socks.find(fd);
                    if (it == m_proc->socks.end()) {
                        return false;
                    }
                    *out = it->second;
                    return true;
                }

                bool LookupOrLearn(s32 fd, SockEntry *out) {
                    if (this->Lookup(fd, out)) {
                        return true;
                    }
                    s32 err = 0;
                    if (m_real.GetSockOpt(fd, abi::SolSocket, abi::SoType, m_scratch_int, sizeof(*m_scratch_int), &err) < 0) {
                        return false;
                    }
                    const s32 type = *m_scratch_int;
                    SockEntry e;
                    e.type = type & abi::SockTypeMask;
                    {
                        osc::ScopedLock lock(m_proc->mutex);
                        auto it = m_proc->socks.find(fd);
                        if (it != m_proc->socks.end()) {
                            *out = it->second;
                            return true;
                        }
                        m_proc->socks[fd] = e;
                    }
                    *out = e;
                    return true;
                }

                void Store(s32 fd, const SockEntry &e) {
                    osc::ScopedLock lock(m_proc->mutex);
                    auto it = m_proc->socks.find(fd);
                    if (it != m_proc->socks.end()) {
                        it->second = e;
                    }
                }

                bool StillVirtual(s32 fd, int vfd) {
                    osc::ScopedLock lock(m_proc->mutex);
                    auto it = m_proc->socks.find(fd);
                    return it != m_proc->socks.end() && it->second.vfd == vfd;
                }

                static void ApplyOptions(int vfd, const SockEntry &e, bool emulated_blocking) {
                    for (u8 i = 0; i < e.num_opts; ++i) {
                        const SavedOpt &o = e.opts[i];
                        if (emulated_blocking && o.level == abi::SolSocket &&
                            (o.name == abi::SoRcvTimeo || o.name == abi::SoSndTimeo)) {
                            continue;
                        }
                        vnet::SetSockOpt(vfd, o.level, o.name, o.value, o.len);
                    }
                }

                static int NewTwin(ProcessState *proc, const SockEntry &e, bool hybrid) {
                    HoldRelay(proc);
                    const int vfd = vnet::Socket(e.type, 0);
                    if (vfd < 0) {
                        return vfd;
                    }
                    ApplyOptions(vfd, e, hybrid);
                    const int one = 1;
                    vnet::SetSockOpt(vfd, abi::SolSocket, abi::SoReuseAddr, &one, sizeof(one));
                    vnet::SetNonBlocking(vfd, hybrid || e.nonblocking);
                    return vfd;
                }

                int MakeHybrid(s32 fd, SockEntry &e) {
                    if (e.vfd >= 0) {
                        return 0;
                    }
                    if (!e.real_bound) {
                        SockAddrIn *any = this->ScratchAddr();
                        *any = MakeAddr({0, 0});
                        s32 err = 0;
                        if (m_real.Bind(fd, any, &err) < 0 && err != abi::EInval ) {
                            return -err;
                        }
                        e.real_bound = true;
                    }
                    if (e.port == 0) {
                        SockAddrIn *name = this->ScratchAddr();
                        s32 err = 0;
                        if (m_real.GetSockName(fd, name, &err) < 0) {
                            return -err;
                        }
                        e.port = Swap16(name->port_be);
                    }
                    const int vfd = NewTwin(m_proc, e, true);
                    if (vfd < 0) {
                        return vfd;
                    }
                    const int rc = vnet::Bind(vfd, {0, e.port});
                    if (rc < 0) {
                        LogFormat("bsd: twin bind :%u failed %d", e.port, rc);
                        vnet::Close(vfd);
                        return rc;
                    }
                    e.vfd = vfd;
                    e.mode = Mode::Hybrid;
                    return 0;
                }

                SockAddrIn *ScratchAddr() {
                    return reinterpret_cast<SockAddrIn *>(m_scratch);
                }

                Result DoSocket(ldn_nx::Request &req, ldn_nx::Reply &reply) {
                    if (!req.InSizeOk(12)) {
                        return Forward;
                    }
                    s32 in[3];
                    std::memcpy(in, req.in_data, sizeof(in));
                    s32 err = 0;
                    const s32 fd = m_real.Socket(in[0], in[1], in[2], &err, req.cmd_id);
                    if (fd >= 0) {
                        SockEntry e;
                        e.inet = in[0] == AfInet;
                        e.type = in[1] & abi::SockTypeMask;
                        e.nonblocking = (in[1] & abi::SockNonBlock) != 0;
                        osc::ScopedLock lock(m_proc->mutex);
                        auto old = m_proc->socks.find(fd);
                        if (old != m_proc->socks.end() && old->second.vfd >= 0) {
                            vnet::Close(old->second.vfd);
                        }
                        m_proc->socks[fd] = e;
                    }
                    return ReplyRet(reply, fd, err);
                }

                Result DoBind(ldn_nx::Request &req, ldn_nx::Reply &reply) {
                    if (!req.InSizeOk(4) || !VirtualLanReady()) {
                        return Forward;
                    }
                    s32 fd;
                    std::memcpy(&fd, req.in_data, 4);
                    size_t size = 0;
                    const u8 *data = req.InAutoSelect(0, &size);
                    vnet::Endpoint local;
                    if (!ParseAddr(data, size, &local)) {
                        return Forward;
                    }
                    SockEntry e;
                    if (!this->LookupOrLearn(fd, &e) || !e.inet || e.vfd >= 0) {
                        return Forward;
                    }

                    if (IsOurVirtualAddress(local.ip)) {
                        const int vfd = NewTwin(m_proc, e, false);
                        if (vfd < 0) {
                            return ReplyVnet(reply, vfd);
                        }
                        const int rc = vnet::Bind(vfd, local);
                        if (rc < 0) {
                            vnet::Close(vfd);
                            return ReplyVnet(reply, rc);
                        }
                        vnet::Endpoint actual;
                        vnet::GetSockName(vfd, &actual);
                        e.vfd = vfd;
                        e.mode = Mode::Virtual;
                        e.port = actual.port;
                        this->Store(fd, e);
                        LogFormat("bsd: fd %d bound to the virtual address :%u", fd, actual.port);
                        return ReplyRet(reply, 0, 0);
                    }

                    if (local.ip != 0) {
                        return Forward;
                    }

                    SockAddrIn *addr = this->ScratchAddr();
                    std::memset(addr, 0, sizeof(*addr));
                    std::memcpy(addr, data, size < sizeof(*addr) ? size : sizeof(*addr));
                    s32 err = 0;
                    const s32 ret = m_real.Bind(fd, addr, &err);
                    if (ret < 0) {
                        return ReplyRet(reply, ret, err);
                    }
                    e.real_bound = true;
                    e.port = local.port;
                    const int rc = this->MakeHybrid(fd, e);
                    if (rc < 0) {
                        LogFormat("bsd: fd %d: no virtual twin (%d), stays real", fd, rc);
                    } else {
                        LogFormat("bsd: fd %d bound to 0.0.0.0:%u (real + virtual)", fd, e.port);
                    }
                    this->Store(fd, e);
                    return ReplyRet(reply, 0, 0);
                }

                Result DoConnect(ldn_nx::Request &req, ldn_nx::Reply &reply) {
                    if (!req.InSizeOk(4) || !VirtualLanReady()) {
                        return Forward;
                    }
                    s32 fd;
                    std::memcpy(&fd, req.in_data, 4);
                    size_t size = 0;
                    const u8 *data = req.InAutoSelect(0, &size);
                    vnet::Endpoint remote;
                    if (!ParseAddr(data, size, &remote)) {
                        return Forward;
                    }
                    SockEntry e;
                    if (!this->LookupOrLearn(fd, &e) || !e.inet) {
                        return Forward;
                    }

                    if (!IsVirtual(remote.ip)) {
                        if (e.mode == Mode::Hybrid && e.type == abi::SockDgram) {
                            e.mode = Mode::Real;
                            this->Store(fd, e);
                        }
                        return e.mode == Mode::Virtual ? ReplyRet(reply, -1, abi::EInval) : Forward;
                    }

                    if (e.vfd < 0) {
                        if (e.type == abi::SockDgram) {
                            const int rc = this->MakeHybrid(fd, e);
                            if (rc < 0) {
                                return ReplyVnet(reply, rc);
                            }
                        } else {
                            const int vfd = NewTwin(m_proc, e, false);
                            if (vfd < 0) {
                                return ReplyVnet(reply, vfd);
                            }
                            if (e.port != 0) {
                                vnet::Bind(vfd, {0, e.port});
                            }
                            e.vfd = vfd;
                        }
                    }
                    e.mode = Mode::Virtual;
                    ApplyOptions(e.vfd, e, false);
                    vnet::SetNonBlocking(e.vfd, e.nonblocking);
                    this->Store(fd, e);
                    LogFormat("bsd: fd %d connects to virtual %x:%u", fd, remote.ip, remote.port);
                    return ReplyVnet(reply, vnet::Connect(e.vfd, remote));
                }

                Result DoListen(ldn_nx::Request &req, ldn_nx::Reply &reply) {
                    if (!req.InSizeOk(8)) {
                        return Forward;
                    }
                    s32 in[2];
                    std::memcpy(in, req.in_data, sizeof(in));
                    SockEntry e;
                    if (!this->Lookup(in[0], &e) || e.vfd < 0) {
                        return Forward;
                    }
                    const int vrc = vnet::Listen(e.vfd, in[1]);
                    e.listening = true;
                    this->Store(in[0], e);
                    if (e.mode == Mode::Virtual) {
                        return ReplyVnet(reply, vrc);
                    }
                    s32 err = 0;
                    const s32 ret = m_real.Listen(in[0], in[1], &err);
                    return ReplyRet(reply, ret, err);
                }

                Result AdoptAccepted(int cvfd, const vnet::Endpoint &peer, const SockEntry &listener,
                                     ldn_nx::Request &req, ldn_nx::Reply &reply) {
                    s32 err = 0;
                    const s32 fd = m_real.Socket(AfInet, abi::SockStream, 0, &err);
                    if (fd < 0) {
                        vnet::Close(cvfd);
                        return this->ReplyAccept(req, reply, -1, abi::EMFile, nullptr);
                    }
                    SockEntry e;
                    e.type = abi::SockStream;
                    e.mode = Mode::Virtual;
                    e.vfd = cvfd;
                    e.nonblocking = false;
                    std::memcpy(e.opts, listener.opts, sizeof(e.opts));
                    e.num_opts = listener.num_opts;
                    ApplyOptions(cvfd, e, false);
                    vnet::SetNonBlocking(cvfd, false);
                    {
                        osc::ScopedLock lock(m_proc->mutex);
                        m_proc->socks[fd] = e;
                    }
                    LogFormat("bsd: fd %d accepted virtual peer %x:%u", fd, peer.ip, peer.port);
                    return this->ReplyAccept(req, reply, fd, 0, &peer);
                }

                Result ReplyAccept(ldn_nx::Request &req, ldn_nx::Reply &reply, s32 ret, s32 err, const vnet::Endpoint *peer) {
                    OutBuf out = GetOut(req, 0, 4);
                    u32 len = 0;
                    if (peer != nullptr && out.ptr != nullptr) {
                        const SockAddrIn a = MakeAddr(*peer);
                        std::memcpy(out.ptr, &a, out.cap < sizeof(a) ? out.cap : sizeof(a));
                        len = sizeof(a);
                    }
                    CommitOut(reply, out, len);
                    return ReplyRetLen(reply, ret, err, len);
                }

                Result DoAccept(ldn_nx::Request &req, ldn_nx::Reply &reply) {
                    if (!req.InSizeOk(4)) {
                        return Forward;
                    }
                    s32 fd;
                    std::memcpy(&fd, req.in_data, 4);
                    SockEntry e;
                    if (!this->Lookup(fd, &e) || e.vfd < 0 || !e.listening) {
                        return Forward;
                    }
                    if (e.mode == Mode::Virtual) {
                        vnet::Endpoint peer;
                        const int c = vnet::Accept(e.vfd, &peer);
                        if (c < 0) {
                            return this->ReplyAccept(req, reply, -1, -c, nullptr);
                        }
                        return this->AdoptAccepted(c, peer, e, req, reply);
                    }

                    const u64 start = osc::NowMs();
                    while (true) {
                        vnet::Endpoint peer;
                        const int c = vnet::Accept(e.vfd, &peer);
                        if (c >= 0) {
                            return this->AdoptAccepted(c, peer, e, req, reply);
                        }
                        SockAddrIn *from = this->ScratchAddr();
                        u32 from_len = 0;
                        s32 err = 0;
                        HzPollFd *pfd = reinterpret_cast<HzPollFd *>(m_scratch + sizeof(SockAddrIn));
                        pfd->fd = fd;
                        pfd->events = abi::PollIn;
                        pfd->revents = 0;
                        if (m_real.Poll(pfd, 1, 0, &err) > 0) {
                            const s32 rfd = m_real.Accept(fd, from, &from_len, &err);
                            OutBuf out = GetOut(req, 0, 4);
                            if (rfd >= 0 && out.ptr != nullptr) {
                                std::memcpy(out.ptr, from, out.cap < sizeof(*from) ? out.cap : sizeof(*from));
                            }
                            CommitOut(reply, out, rfd >= 0 ? sizeof(*from) : 0);
                            return ReplyRetLen(reply, rfd, err, from_len);
                        }
                        if (e.nonblocking) {
                            return this->ReplyAccept(req, reply, -1, abi::EAgain, nullptr);
                        }
                        if (!this->StillVirtual(fd, e.vfd)) {
                            return this->ReplyAccept(req, reply, -1, abi::EBadf, nullptr);
                        }
                        if (e.rcvtimeo_ms > 0 && osc::NowMs() - start >= static_cast<u64>(e.rcvtimeo_ms)) {
                            return this->ReplyAccept(req, reply, -1, abi::EAgain, nullptr);
                        }
                        vnet::PollFd vp{e.vfd, abi::PollIn, 0};
                        vnet::Poll(&vp, 1, HybridSliceMs);
                    }
                }

                Result DoRecv(ldn_nx::Request &req, ldn_nx::Reply &reply, bool with_addr, size_t in_size) {
                    if (!req.InSizeOk(in_size)) {
                        return Forward;
                    }
                    s32 fd, flags = 0;
                    std::memcpy(&fd, req.in_data, 4);
                    if (in_size >= 8) {
                        std::memcpy(&flags, req.in_data + 4, 4);
                    }
                    SockEntry e;
                    if (!this->Lookup(fd, &e) || e.vfd < 0 || e.mode == Mode::Real) {
                        return Forward;
                    }

                    OutBuf data = GetOut(req, 0, in_size);
                    OutBuf addr;
                    if (with_addr) {
                        addr = GetOut(req, 1, in_size);
                    }

                    vnet::Endpoint from;
                    long n;
                    bool from_real = false;
                    u32 real_addr_len = 0;

                    if (e.mode == Mode::Virtual) {
                        n = vnet::RecvFrom(e.vfd, data.ptr, data.cap, flags, &from);
                    } else {
                        n = this->RecvHybrid(fd, e, flags, data, addr, &from, &from_real, &real_addr_len);
                    }

                    s32 ret, err;
                    if (n < 0) {
                        ret = -1;
                        err = static_cast<s32>(-n);
                    } else {
                        ret = static_cast<s32>(n);
                        err = 0;
                    }
                    if (n >= 0) {
                        {
                            osc::ScopedLock lock(m_proc->mutex);
                            if (from_real) {
                                ++m_proc->traffic.real_received;
                            } else {
                                ++m_proc->traffic.virtual_received;
                                m_proc->traffic.last_from = from;
                            }
                        }
                        MaybeLogTraffic(m_proc);
                    }
                    CommitOut(reply, data, n > 0 ? static_cast<size_t>(n) : 0);
                    if (!with_addr) {
                        return ReplyRet(reply, ret, err);
                    }
                    u32 len = 0;
                    if (n >= 0) {
                        if (from_real) {
                            len = real_addr_len;
                        } else if (addr.ptr != nullptr) {
                            const SockAddrIn a = MakeAddr(from);
                            std::memcpy(addr.ptr, &a, addr.cap < sizeof(a) ? addr.cap : sizeof(a));
                            len = sizeof(a);
                        }
                    }
                    CommitOut(reply, addr, len);
                    return ReplyRetLen(reply, ret, err, len);
                }

                long RecvHybrid(s32 fd, const SockEntry &e, s32 flags, const OutBuf &data, const OutBuf &addr,
                                vnet::Endpoint *from, bool *from_real, u32 *real_addr_len) {
                    const bool dontwait = e.nonblocking || (flags & abi::MsgDontWait) != 0;
                    const u64 start = osc::NowMs();
                    while (true) {
                        long n = vnet::RecvFrom(e.vfd, data.ptr, data.cap, flags | abi::MsgDontWait, from);
                        if (n >= 0 || n != -abi::EAgain) {
                            return n;
                        }
                        s32 err = 0;
                        u32 alen = 0;
                        const s32 r = m_real.RecvFrom(fd, data.ptr, data.cap, flags | abi::MsgDontWait,
                                                      reinterpret_cast<SockAddrIn *>(addr.ptr), &alen, &err);
                        if (r >= 0 || err != abi::EAgain) {
                            *from_real = true;
                            *real_addr_len = alen;
                            return r >= 0 ? r : -err;
                        }
                        if (dontwait) {
                            return -abi::EAgain;
                        }
                        if (!this->StillVirtual(fd, e.vfd)) {
                            return -abi::EBadf;
                        }
                        if (e.rcvtimeo_ms > 0 && osc::NowMs() - start >= static_cast<u64>(e.rcvtimeo_ms)) {
                            return -abi::EAgain;
                        }
                        vnet::PollFd vp{e.vfd, abi::PollIn, 0};
                        vnet::Poll(&vp, 1, HybridSliceMs);
                    }
                }

                Result DoSend(ldn_nx::Request &req, ldn_nx::Reply &reply, bool with_addr, size_t in_size) {
                    if (!req.InSizeOk(in_size)) {
                        return Forward;
                    }
                    s32 fd, flags = 0;
                    std::memcpy(&fd, req.in_data, 4);
                    if (in_size >= 8) {
                        std::memcpy(&flags, req.in_data + 4, 4);
                    }
                    size_t size = 0;
                    const u8 *data = req.InAutoSelect(0, &size);

                    vnet::Endpoint to;
                    bool has_to = false;
                    if (with_addr) {
                        size_t asize = 0;
                        const u8 *a = req.InAutoSelect(1, &asize);
                        has_to = ParseAddr(a, asize, &to);
                    }

                    if (has_to) {
                        if (!IsVirtual(to.ip)) {
                            return Forward;
                        }
                        SockEntry e;
                        if (!this->LookupOrLearn(fd, &e) || !e.inet || e.type != abi::SockDgram) {
                            return Forward;
                        }
                        if (e.vfd < 0) {
                            const int rc = this->MakeHybrid(fd, e);
                            if (rc < 0) {
                                return ReplyVnet(reply, rc);
                            }
                            this->Store(fd, e);
                            LogFormat("bsd: fd %d sends to the virtual LAN from :%u", fd, e.port);
                        }
                        const long sent = vnet::SendTo(e.vfd, data, size, flags, &to);
                        this->CountSent(to, sent);
                        return ReplyVnet(reply, sent);
                    }

                    SockEntry e;
                    if (!this->Lookup(fd, &e) || e.mode != Mode::Virtual) {
                        return Forward;
                    }
                    const long sent = vnet::SendTo(e.vfd, data, size, flags, nullptr);
                    vnet::Endpoint peer{};
                    vnet::GetPeerName(e.vfd, &peer);
                    this->CountSent(peer, sent);
                    return ReplyVnet(reply, sent);
                }

                void CountSent(const vnet::Endpoint &to, long result) {
                    {
                        osc::ScopedLock lock(m_proc->mutex);
                        if (result >= 0) {
                            ++m_proc->traffic.virtual_sent;
                            m_proc->traffic.last_to = to;
                        } else {
                            ++m_proc->traffic.virtual_send_errors;
                            if (m_proc->traffic.virtual_send_errors <= 5) {
                                LogFormat("bsd: virtual send to %x:%u failed: errno %ld", to.ip, to.port, -result);
                            }
                        }
                    }
                    MaybeLogTraffic(m_proc);
                }

                Result DoGetName(ldn_nx::Request &req, ldn_nx::Reply &reply, bool peer) {
                    if (!req.InSizeOk(4)) {
                        return Forward;
                    }
                    s32 fd;
                    std::memcpy(&fd, req.in_data, 4);
                    SockEntry e;
                    if (!this->Lookup(fd, &e) || e.mode != Mode::Virtual) {
                        return Forward;
                    }
                    vnet::Endpoint ep;
                    const int rc = peer ? vnet::GetPeerName(e.vfd, &ep) : vnet::GetSockName(e.vfd, &ep);
                    OutBuf out = GetOut(req, 0, 4);
                    u32 len = 0;
                    if (rc == 0 && out.ptr != nullptr) {
                        const SockAddrIn a = MakeAddr(ep);
                        std::memcpy(out.ptr, &a, out.cap < sizeof(a) ? out.cap : sizeof(a));
                        len = sizeof(a);
                    }
                    CommitOut(reply, out, len);
                    return ReplyRetLen(reply, rc < 0 ? -1 : 0, -rc, len);
                }

                Result DoGetSockOpt(ldn_nx::Request &req, ldn_nx::Reply &reply) {
                    if (!req.InSizeOk(12)) {
                        return Forward;
                    }
                    s32 in[3];
                    std::memcpy(in, req.in_data, sizeof(in));
                    if (in[1] != abi::SolSocket || in[2] != abi::SoError) {
                        return Forward;
                    }
                    SockEntry e;
                    if (!this->Lookup(in[0], &e) || e.mode != Mode::Virtual) {
                        return Forward;
                    }
                    int value = 0;
                    size_t vlen = sizeof(value);
                    const int rc = vnet::GetSockOpt(e.vfd, in[1], in[2], &value, &vlen);
                    OutBuf out = GetOut(req, 0, 12);
                    u32 len = 0;
                    if (rc == 0 && out.ptr != nullptr && out.cap >= sizeof(value)) {
                        std::memcpy(out.ptr, &value, sizeof(value));
                        len = sizeof(value);
                    }
                    CommitOut(reply, out, len);
                    return ReplyRetLen(reply, rc < 0 ? -1 : 0, -rc, len);
                }

                Result DoSetSockOpt(ldn_nx::Request &req) {
                    if (!req.InSizeOk(12)) {
                        return Forward;
                    }
                    s32 in[3];
                    std::memcpy(in, req.in_data, sizeof(in));
                    size_t size = 0;
                    const u8 *value = req.InAutoSelect(0, &size);
                    {
                        osc::ScopedLock lock(m_proc->mutex);
                        auto it = m_proc->socks.find(in[0]);
                        if (it != m_proc->socks.end() && value != nullptr && size <= sizeof(SavedOpt::value)) {
                            SockEntry &e = it->second;
                            SavedOpt *slot = nullptr;
                            for (u8 i = 0; i < e.num_opts; ++i) {
                                if (e.opts[i].level == in[1] && e.opts[i].name == in[2]) {
                                    slot = &e.opts[i];
                                }
                            }
                            if (slot == nullptr && e.num_opts < 8) {
                                slot = &e.opts[e.num_opts++];
                            }
                            if (slot != nullptr) {
                                slot->level = in[1];
                                slot->name = in[2];
                                slot->len = static_cast<u8>(size);
                                std::memcpy(slot->value, value, size);
                            }
                            if (in[1] == abi::SolSocket && in[2] == abi::SoRcvTimeo && size >= 16) {
                                s64 tv[2];
                                std::memcpy(tv, value, sizeof(tv));
                                e.rcvtimeo_ms = tv[0] * 1000 + tv[1] / 1000;
                            }
                            if (e.vfd >= 0) {
                                const bool emulated = e.mode == Mode::Hybrid;
                                if (!(emulated && in[1] == abi::SolSocket && (in[2] == abi::SoRcvTimeo || in[2] == abi::SoSndTimeo))) {
                                    vnet::SetSockOpt(e.vfd, in[1], in[2], value, size);
                                }
                            }
                        }
                    }
                    return Forward;
                }

                void SetNonBlocking(s32 fd, bool enable) {
                    osc::ScopedLock lock(m_proc->mutex);
                    auto it = m_proc->socks.find(fd);
                    if (it != m_proc->socks.end()) {
                        it->second.nonblocking = enable;
                        if (it->second.vfd >= 0 && it->second.mode == Mode::Virtual) {
                            vnet::SetNonBlocking(it->second.vfd, enable);
                        }
                    }
                }

                Result DoFcntl(ldn_nx::Request &req) {
                    if (req.InSizeOk(12)) {
                        s32 in[3];
                        std::memcpy(in, req.in_data, sizeof(in));
                        if (in[1] == abi::FSetFl) {
                            this->SetNonBlocking(in[0], (in[2] & abi::ONonBlock) != 0);
                        }
                    }
                    return Forward;
                }

                Result DoIoctl(ldn_nx::Request &req, ldn_nx::Reply &reply) {
                    if (!req.InSizeOk(12)) {
                        return Forward;
                    }
                    s32 in[3];
                    std::memcpy(in, req.in_data, sizeof(in));
                    const u32 request = static_cast<u32>(in[1]);
                    if (request == abi::FionBio) {
                        size_t size = 0;
                        const u8 *v = req.InAutoSelect(0, &size);
                        if (v != nullptr && size >= 4) {
                            s32 on;
                            std::memcpy(&on, v, 4);
                            this->SetNonBlocking(in[0], on != 0);
                        }
                        return Forward;
                    }
                    if (request == abi::FionRead) {
                        SockEntry e;
                        if (!this->Lookup(in[0], &e) || e.vfd < 0 || e.mode == Mode::Real) {
                            return Forward;
                        }
                        const int avail = vnet::BytesAvailable(e.vfd);
                        if (e.mode == Mode::Hybrid && avail <= 0) {
                            return Forward;
                        }
                        for (u32 i = 0; i < 4; ++i) {
                            OutBuf out = GetOut(req, i, 12);
                            if (i == 0 && out.ptr != nullptr && out.cap >= 4 && avail >= 0) {
                                std::memcpy(out.ptr, &avail, 4);
                                CommitOut(reply, out, 4);
                            } else {
                                CommitOut(reply, out, 0);
                            }
                        }
                        return ReplyVnet(reply, avail < 0 ? avail : 0);
                    }
                    return Forward;
                }

                Result DoShutdown(ldn_nx::Request &req) {
                    if (req.InSizeOk(8)) {
                        s32 in[2];
                        std::memcpy(in, req.in_data, sizeof(in));
                        SockEntry e;
                        if (this->Lookup(in[0], &e) && e.vfd >= 0) {
                            vnet::Shutdown(e.vfd, in[1]);
                        }
                    }
                    return Forward;
                }

                Result DoShutdownAll(ldn_nx::Request &req) {
                    s32 how = 2;
                    if (req.InSizeOk(4)) {
                        std::memcpy(&how, req.in_data, 4);
                    }
                    osc::ScopedLock lock(m_proc->mutex);
                    for (auto &kv : m_proc->socks) {
                        if (kv.second.vfd >= 0) {
                            vnet::Shutdown(kv.second.vfd, how);
                        }
                    }
                    return Forward;
                }

                Result DoClose(ldn_nx::Request &req) {
                    if (req.InSizeOk(4)) {
                        s32 fd;
                        std::memcpy(&fd, req.in_data, 4);
                        int vfd = -1;
                        {
                            osc::ScopedLock lock(m_proc->mutex);
                            auto it = m_proc->socks.find(fd);
                            if (it != m_proc->socks.end()) {
                                vfd = it->second.vfd;
                                m_proc->socks.erase(it);
                            }
                        }
                        if (vfd >= 0) {
                            vnet::Close(vfd);
                        }
                    }
                    return Forward;
                }

                struct PollItem {
                    s32   fd;
                    s16   events;
                    s16   revents;
                    int   vfd;
                    bool  real;
                };

                int PollMerged(PollItem *items, size_t count, int timeout_ms) {
                    constexpr size_t Max = 64;
                    if (count > Max) {
                        return -abi::EInval;
                    }
                    vnet::PollFd vfds[Max];
                    HzPollFd *rfds = reinterpret_cast<HzPollFd *>(m_scratch + 64);
                    size_t nv = 0, nr = 0;
                    size_t vmap[Max], rmap[Max];
                    for (size_t i = 0; i < count; ++i) {
                        if (items[i].vfd >= 0) {
                            vfds[nv] = {items[i].vfd, items[i].events, 0};
                            vmap[nv++] = i;
                        }
                        if (items[i].real) {
                            rfds[nr] = {items[i].fd, items[i].events, 0};
                            rmap[nr++] = i;
                        }
                    }
                    const u64 start = osc::NowMs();
                    while (true) {
                        for (size_t i = 0; i < count; ++i) {
                            items[i].revents = 0;
                        }
                        if (nv > 0) {
                            const int rc = vnet::Poll(vfds, nv, 0);
                            if (rc > 0) {
                                for (size_t k = 0; k < nv; ++k) {
                                    items[vmap[k]].revents |= vfds[k].revents;
                                }
                            }
                        }
                        if (nr > 0) {
                            s32 err = 0;
                            for (size_t k = 0; k < nr; ++k) {
                                rfds[k].revents = 0;
                            }
                            const s32 rc = m_real.Poll(rfds, static_cast<u32>(nr), 0, &err);
                            if (rc < 0) {
                                return -err;
                            }
                            if (rc > 0) {
                                for (size_t k = 0; k < nr; ++k) {
                                    items[rmap[k]].revents |= rfds[k].revents;
                                }
                            }
                        }
                        int ready = 0;
                        for (size_t i = 0; i < count; ++i) {
                            ready += items[i].revents != 0;
                        }
                        if (ready > 0 || timeout_ms == 0) {
                            return ready;
                        }
                        const u64 elapsed = osc::NowMs() - start;
                        if (timeout_ms > 0 && elapsed >= static_cast<u64>(timeout_ms)) {
                            return 0;
                        }
                        int slice = nr > 0 ? HybridSliceMs : 250;
                        if (timeout_ms > 0) {
                            const u64 left = static_cast<u64>(timeout_ms) - elapsed;
                            if (left < static_cast<u64>(slice)) {
                                slice = static_cast<int>(left);
                            }
                        }
                        if (nv > 0) {
                            vnet::Poll(vfds, nv, slice);
                        } else {
                            osc::SleepMs(static_cast<u64>(slice));
                        }
                    }
                }

                bool Classify(PollItem *items, size_t count) {
                    bool any_virtual = false;
                    osc::ScopedLock lock(m_proc->mutex);
                    for (size_t i = 0; i < count; ++i) {
                        items[i].vfd = -1;
                        items[i].real = items[i].fd >= 0;
                        auto it = m_proc->socks.find(items[i].fd);
                        if (items[i].fd >= 0 && it != m_proc->socks.end() && it->second.vfd >= 0 &&
                            it->second.mode != Mode::Real) {
                            items[i].vfd = it->second.vfd;
                            items[i].real = it->second.mode == Mode::Hybrid;
                            any_virtual = true;
                        }
                    }
                    return any_virtual;
                }

                Result DoPoll(ldn_nx::Request &req, ldn_nx::Reply &reply) {
                    if (!req.InSizeOk(8) || !VirtualLanReady()) {
                        return Forward;
                    }
                    u32 nfds;
                    s32 timeout;
                    std::memcpy(&nfds, req.in_data, 4);
                    std::memcpy(&timeout, req.in_data + 4, 4);
                    size_t size = 0;
                    const u8 *in = req.InAutoSelect(0, &size);
                    constexpr size_t Max = 64;
                    if (in == nullptr || nfds == 0 || nfds > Max || size < nfds * sizeof(HzPollFd)) {
                        return Forward;
                    }
                    PollItem items[Max];
                    for (u32 i = 0; i < nfds; ++i) {
                        HzPollFd p;
                        std::memcpy(&p, in + i * sizeof(p), sizeof(p));
                        items[i].fd = p.fd;
                        items[i].events = p.events;
                        items[i].revents = 0;
                    }
                    if (!this->Classify(items, nfds)) {
                        return Forward;
                    }
                    const int rc = this->PollMerged(items, nfds, timeout);
                    OutBuf out = GetOut(req, 0, 8);
                    if (out.ptr != nullptr && out.cap >= nfds * sizeof(HzPollFd)) {
                        for (u32 i = 0; i < nfds; ++i) {
                            HzPollFd p{items[i].fd, items[i].events, rc >= 0 ? items[i].revents : static_cast<s16>(0)};
                            std::memcpy(out.ptr + i * sizeof(p), &p, sizeof(p));
                        }
                    }
                    CommitOut(reply, out, nfds * sizeof(HzPollFd));
                    return rc < 0 ? ReplyRet(reply, -1, -rc) : ReplyRet(reply, rc, 0);
                }

                Result DoSelect(ldn_nx::Request &req, ldn_nx::Reply &reply) {
                    if (!req.InSizeOk(sizeof(SelectIn)) || !VirtualLanReady()) {
                        return Forward;
                    }
                    SelectIn sin;
                    std::memcpy(&sin, req.in_data, sizeof(sin));
                    const u8 *sets[3];
                    size_t sizes[3];
                    for (u32 k = 0; k < 3; ++k) {
                        sets[k] = req.InAutoSelect(k, &sizes[k]);
                    }
                    constexpr size_t Max = 64;
                    PollItem items[Max];
                    size_t count = 0;
                    for (s32 fd = 0; fd < sin.nfds; ++fd) {
                        s16 ev = 0;
                        for (u32 k = 0; k < 3; ++k) {
                            const size_t byte = static_cast<size_t>(fd) / 8;
                            if (sets[k] != nullptr && byte < sizes[k] && (sets[k][byte] & (1u << (fd % 8)))) {
                                ev |= k == 0 ? abi::PollIn : (k == 1 ? abi::PollOut : abi::PollPri);
                            }
                        }
                        if (ev == 0) {
                            continue;
                        }
                        if (count == Max) {
                            return Forward;
                        }
                        items[count].fd = fd;
                        items[count].events = ev;
                        items[count].revents = 0;
                        ++count;
                    }
                    if (count == 0 || !this->Classify(items, count)) {
                        return Forward;
                    }
                    int timeout = -1;
                    if (!sin.is_null) {
                        const s64 ms = sin.sec * 1000 + (sin.usec + 999) / 1000;
                        timeout = ms > 0x7FFFFFFF ? 0x7FFFFFFF : static_cast<int>(ms < 0 ? 0 : ms);
                    }
                    const int rc = this->PollMerged(items, count, timeout);

                    int total = 0;
                    for (u32 k = 0; k < 3; ++k) {
                        OutBuf out = GetOut(req, k, sizeof(SelectIn));
                        const size_t n = out.ptr != nullptr ? (out.cap < sizes[k] ? out.cap : sizes[k]) : 0;
                        if (n > 0) {
                            std::memset(out.ptr, 0, n);
                            for (size_t i = 0; rc > 0 && i < count; ++i) {
                                const s16 r = items[i].revents;
                                bool hit;
                                if (k == 0) {
                                    hit = (items[i].events & abi::PollIn) && (r & (abi::PollIn | abi::PollHup | abi::PollErr));
                                } else if (k == 1) {
                                    hit = (items[i].events & abi::PollOut) && (r & (abi::PollOut | abi::PollErr));
                                } else {
                                    hit = (items[i].events & abi::PollPri) && (r & abi::PollPri);
                                }
                                const size_t byte = static_cast<size_t>(items[i].fd) / 8;
                                if (hit && byte < n) {
                                    out.ptr[byte] |= static_cast<u8>(1u << (items[i].fd % 8));
                                    ++total;
                                }
                            }
                        }
                        CommitOut(reply, out, n);
                    }
                    return rc < 0 ? ReplyRet(reply, -1, -rc) : ReplyRet(reply, total, 0);
                }

                static constexpr size_t ScratchSize = 64 + 64 * sizeof(HzPollFd);

                ProcessState *m_proc;
                RealBsd m_real;
                bool m_registered;
                u8 *m_scratch = nullptr;
                s32 *m_scratch_int = nullptr;
        };

        constexpr size_t SessionStackSize = 0x8000;
        constexpr size_t MaxSessionThreads = 48;
        constexpr int SessionThreadPriority = 34;

        constexpr u32 MaxRequestLogLines = 1500;
        std::atomic<u32> g_request_log_lines{0};

        std::atomic<u32> g_quiet_skipped{0};

        void LogRequest(const ldn_nx::Request &req, bool control, bool forwarded, Result rc) {
            if (g_request_log_lines.load() >= MaxRequestLogLines) {
                return;
            }
            alignas(16) u8 saved[0x100];
            std::memcpy(saved, armGetTls(), sizeof(saved));

            u32 cmif_result = 0, w0 = 0, w1 = 0;
            bool found = false;
            {
                const HipcResponse resp = hipcParseResponse(saved);
                const u8 *words = reinterpret_cast<const u8 *>(resp.data_words);
                const size_t n = resp.num_data_words * 4;
                for (size_t off = 0; off + 24 <= n && off <= 48; off += 4) {
                    u32 magic;
                    std::memcpy(&magic, words + off, 4);
                    if (magic == CMIF_OUT_HEADER_MAGIC) {
                        std::memcpy(&cmif_result, words + off + 8, 4);
                        std::memcpy(&w0, words + off + 16, 4);
                        std::memcpy(&w1, words + off + 20, 4);
                        found = true;
                        break;
                    }
                }
            }
            const bool idle_receive = !control && (req.cmd_id == 8 || req.cmd_id == 9 || req.cmd_id == 25) &&
                                      static_cast<s32>(w0) == -1 && static_cast<s32>(w1) == abi::EAgain;
            const bool idle_poll = !control && (req.cmd_id == 5 || req.cmd_id == 6) && static_cast<s32>(w0) == 0;
            if ((idle_receive || idle_poll) && g_quiet_skipped.fetch_add(1) >= 20) {
                std::memcpy(armGetTls(), saved, sizeof(saved));
                return;
            }
            g_request_log_lines.fetch_add(1);
            LogFormat("bsd: %s %u%s rc=%x %s=%x ret=%d errno=%d", control ? "ctrl" : "cmd", req.cmd_id,
                      forwarded ? " (fwd)" : "", rc, found ? "result" : "noheader", cmif_result,
                      static_cast<s32>(w0), static_cast<s32>(w1));
            std::memcpy(armGetTls(), saved, sizeof(saved));
        }

        class SessionServer final : public ldn_nx::IpcServer {
            public:
                SessionServer() : ldn_nx::IpcServer(RelayAlloc, RelayFree) {}

                void OnRequestDone(Handle session_handle, const ldn_nx::Request &req, bool control, bool forwarded,
                                   Result rc) override {
                    (void)session_handle;
                    LogRequest(req, control, forwarded, rc);
                }
                static void *RelayAlloc(size_t size) { return osc::BigAlloc(size); }
                static void RelayFree(void *p) { osc::BigFree(p); }

                Result AdoptSession(Handle server_handle, ldn_nx::ServerObject *object, bool is_mitm, Handle forward_handle,
                                    u64 client_pid, u16 pointer_buffer_size, u32 domain_root_id = 0) override {
                    if (m_first) {
                        m_first = false;
                        return ldn_nx::IpcServer::AdoptSession(server_handle, object, is_mitm, forward_handle, client_pid,
                                                               pointer_buffer_size, domain_root_id);
                    }
                    return SpawnSessionThread(server_handle, object, is_mitm, forward_handle, client_pid, pointer_buffer_size,
                                              domain_root_id);
                }
            private:
                bool m_first = true;
        };

        struct Worker {
            osc::Thread thread;
            SessionServer *server = nullptr;
            volatile bool done = false;
        };

        osc::Mutex g_workers_mutex;
        std::vector<Worker *> g_workers;

        SessionServer *NewSessionServer() {
            void *memory = osc::BigAlloc(sizeof(SessionServer), alignof(SessionServer));
            return memory != nullptr ? new (memory) SessionServer() : nullptr;
        }

        void DeleteSessionServer(SessionServer *server) {
            if (server != nullptr) {
                server->~SessionServer();
                osc::BigFree(server);
            }
        }

        void WorkerMain(void *arg) {
            auto *w = static_cast<Worker *>(arg);
            w->server->Run();
            DeleteSessionServer(w->server);
            w->server = nullptr;
            w->done = true;
        }

        osc::Mutex g_should_mitm_mutex;
        std::map<u64, u32> g_sessions_seen;

    }

    void ReapSessionThreads() {
        std::vector<Worker *> finished;
        {
            osc::ScopedLock lock(g_workers_mutex);
            for (size_t i = 0; i < g_workers.size();) {
                if (g_workers[i]->done) {
                    finished.push_back(g_workers[i]);
                    g_workers[i] = g_workers.back();
                    g_workers.pop_back();
                } else {
                    ++i;
                }
            }
        }
        for (Worker *w : finished) {
            w->thread.Join();
            delete w;
        }
    }

    Result SpawnSessionThread(Handle server_handle, ldn_nx::ServerObject *object, bool is_mitm, Handle forward_handle,
                              u64 client_pid, u16 pointer_buffer_size, u32 domain_root_id) {
        ReapSessionThreads();
        auto *w = new (std::nothrow) Worker();
        SessionServer *server = NewSessionServer();
        if (w == nullptr || server == nullptr) {
            delete w;
            DeleteSessionServer(server);
            return ldn_nx::ResultServerOutOfResource;
        }
        {
            osc::ScopedLock lock(g_workers_mutex);
            if (g_workers.size() >= MaxSessionThreads) {
                LogFormat("bsd: too many sessions");
                delete w;
                DeleteSessionServer(server);
                return ldn_nx::ResultServerOutOfResource;
            }
        }
        if (R_FAILED(server->AdoptSession(server_handle, object, is_mitm, forward_handle, client_pid, pointer_buffer_size,
                                          domain_root_id))) {
            delete w;
            DeleteSessionServer(server);
            return ldn_nx::ResultServerOutOfResource;
        }
        w->server = server;
        {
            osc::ScopedLock lock(g_workers_mutex);
            g_workers.push_back(w);
        }
        LogFormat("bsd: session thread for pid %llu (pointer buffer 0x%x, domain root %u)",
                  static_cast<unsigned long long>(client_pid), pointer_buffer_size, domain_root_id);
        if (!w->thread.Start(WorkerMain, w, SessionStackSize, SessionThreadPriority)) {
            LogFormat("bsd: no thread for a session");
            {
                osc::ScopedLock lock(g_workers_mutex);
                for (auto &p : g_workers) {
                    if (p == w) {
                        p = g_workers.back();
                        g_workers.pop_back();
                        break;
                    }
                }
            }
            server->ForgetSession(server_handle);
            DeleteSessionServer(server);
            delete w;
            return ldn_nx::ResultServerOutOfResource;
        }
        return 0;
    }

    size_t LiveSessionThreads() {
        osc::ScopedLock lock(g_workers_mutex);
        size_t n = 0;
        for (Worker *w : g_workers) {
            n += !w->done;
        }
        return n;
    }

    bool IsIntercepting(u64 pid) {
        osc::ScopedLock lock(g_procs_mutex);
        return g_procs.find(pid) != g_procs.end();
    }

    size_t LiveProcesses() {
        osc::ScopedLock lock(g_procs_mutex);
        return g_procs.size();
    }

    Result AcceptServer::AdoptSession(Handle server_handle, ldn_nx::ServerObject *object, bool is_mitm, Handle forward_handle,
                                      u64 client_pid, u16 pointer_buffer_size, u32 domain_root_id) {
        return SpawnSessionThread(server_handle, object, is_mitm, forward_handle, client_pid, pointer_buffer_size,
                                  domain_root_id);
    }

    ldn_nx::ServerObject *AcceptServer::CreateMitmObject(Handle forward_session, const ldn_nx::MitmClientInfo &client) {
        return CreateService(forward_session, client);
    }

    ldn_nx::ServerObject *CreateService(Handle forward_session, const ldn_nx::MitmClientInfo &client) {
        ldn_net::PrepareVirtualStack(settings::VirtualIp(), settings::VirtualNetmask);
        ProcessState *proc = AcquireProcess(client.process_id);
        if (proc == nullptr) {
            return nullptr;
        }
        auto *service = new (std::nothrow) BsdService(proc, forward_session, false);
        if (service == nullptr) {
            ReleaseProcess(proc);
            return nullptr;
        }
        LogFormat("bsd: intercepting a session of %llx (pid %llu)", static_cast<unsigned long long>(client.program_id),
                  static_cast<unsigned long long>(client.process_id));
        return service;
    }

    bool ShouldMitm(const ldn_nx::MitmClientInfo &client) {
        if (client.program_id < 0x0100000000010000ull || client.program_id >= 0x0200000000000000ull) {
            return false;
        }
        settings::Load();
        if (!settings::RelayEnabled()) {
            return false;
        }
        const bool skip_first = settings::BsdSkipFirstSession();
        osc::ScopedLock lock(g_should_mitm_mutex);
        const u32 count = ++g_sessions_seen[client.process_id];
        const bool yes = count > 1 || !skip_first;
        LogFormat("bsd: should_mitm %llx pid %llu session %u -> %s", static_cast<unsigned long long>(client.program_id),
                  static_cast<unsigned long long>(client.process_id), count, yes ? "yes" : "no");
        return yes;
    }

    void ResetShouldMitmState() {
        osc::ScopedLock lock(g_should_mitm_mutex);
        g_sessions_seen.clear();
    }

}
