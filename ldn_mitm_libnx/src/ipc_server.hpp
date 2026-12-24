#pragma once

#include <switch.h>

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace ldn_nx {
constexpr u32 CmifInHeaderMagic  = 0x49434653u;
constexpr u32 CmifOutHeaderMagic = 0x4F434653u;

constexpr Result ResultShouldForwardToSession = (21u << 9) | 1000u;

constexpr Result ResultUnknownCommandId = 10u | (221u << 9);

constexpr size_t TlsMessageBufferSize = 0x100;

constexpr size_t PointerBufferSize = 0x1000;

constexpr Result ResultKernelInvalidHandle      = 0xE401;
constexpr Result ResultKernelTimedOut           = 0xEA01;
constexpr Result ResultKernelCancelled          = 0xEC01;
constexpr Result ResultKernelSessionClosed      = 0xF601;
constexpr Result ResultKernelReceiveListBroken  = 0x20401;

constexpr Result ResultServerOutOfResource = 10u | (131u << 9);

constexpr size_t MaxOutObjects    = 4;
constexpr size_t MaxOutHandles    = 4;
constexpr size_t ReplyScratchSize = 0x2000;

constexpr inline size_t AlignUp(size_t value, size_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

class ServerObject;
class IpcServer;

struct Request {
    void *base    = nullptr;
    Handle session = 0;
    HipcParsedRequest hipc{};

    u16  type         = 0;
    bool is_domain    = false;
    bool close_object = false;
    u32  object_id    = 0;
    u32  num_in_objects = 0;
    u32  cmd_id    = 0;
    u32  token     = 0;
    u32  version   = 0;

    const u8 *in_data = nullptr;
    u32  in_size      = 0;

    u8    *pointer_scratch      = nullptr;
    size_t pointer_scratch_size = 0;
    mutable size_t pointer_scratch_used = 0;

    bool IsRequest() const {
        return this->type == CmifCommandType_Request || this->type == CmifCommandType_RequestWithContext;
    }
    bool IsControl() const {
        return this->type == CmifCommandType_Control || this->type == CmifCommandType_ControlWithContext;
    }
    bool IsClose() const {
        return this->type == CmifCommandType_Close;
    }

    template<typename T>
    const T *In() const { return reinterpret_cast<const T *>(this->in_data); }

    bool InSizeOk(size_t size) const { return this->in_size >= size; }

    const u8 *InPointer(u32 index, size_t *out_size) const;
    const u8 *InBuffer(u32 index, size_t *out_size) const;
    const u8 *InAutoSelect(size_t *out_size) const { return this->InAutoSelect(0, out_size); }
    const u8 *InAutoSelect(u32 index, size_t *out_size) const;

    u8 *AllocOutPointer(size_t size) const;
    u8 *OutPointer(u32 unfixed_index, size_t in_data_size, size_t *out_capacity) const;
    u8 *OutBuffer(u32 index, size_t *out_capacity) const;

    u8 *OutAutoSelect(size_t in_data_size, size_t *out_capacity, bool *is_pointer) const {
        return this->OutAutoSelect(0, in_data_size, out_capacity, is_pointer);
    }
    u8 *OutAutoSelect(u32 index, size_t in_data_size, size_t *out_capacity, bool *is_pointer) const;

    Handle InHandle(u32 index) const;
    u32 InHandleCount() const { return this->hipc.meta.num_copy_handles; }
};

class Reply {
public:
    Reply(IpcServer &server, Request &req) : m_server(server), m_req(req) {}

    template<typename T>
    T *Out() {
        return static_cast<T *>(this->Alloc(sizeof(T), alignof(T)));
    }
    void *Alloc(size_t size, size_t alignment = 4);

    void AddObject(ServerObject *object);
    bool Failed() const { return m_failed; }

    void AddMoveHandle(Handle handle);

    void AddCopyHandle(Handle handle);

    void AddOutPointer(const void *address, size_t size);

    Result Finish(Result rc);

private:
    IpcServer &m_server;
    Request &m_req;

    alignas(16) u8 m_scratch[ReplyScratchSize] = {};
    size_t m_used = 0;
    bool   m_failed = false;

    u32    m_object_ids[MaxOutObjects] = {};
    Handle m_object_handles[MaxOutObjects] = {};
    size_t m_num_objects = 0;

    Handle m_move_handles[MaxOutHandles] = {};
    Handle m_copy_handles[MaxOutHandles] = {};
    size_t m_num_move_handles = 0;
    size_t m_num_copy_handles = 0;

    const void *m_out_pointers[MaxOutObjects] = {};
    size_t m_out_pointer_sizes[MaxOutObjects] = {};
    size_t m_num_out_pointers = 0;
};

class ServerObject {
public:
    virtual ~ServerObject() = default;

    virtual Result Invoke(Request &req, Reply &reply) = 0;

    virtual void Release() {}

    virtual ServerObject *Clone(Handle forward_handle) { (void)forward_handle; return nullptr; }

    virtual bool KeepForwardHandle(Handle forward_handle) { (void)forward_handle; return false; }

    virtual void OnConvertedToDomain(u32 forward_object_id) { (void)forward_object_id; }

    virtual bool IsForwardingProxy() const { return false; }

    virtual void OnForwarded(IpcServer &server, Handle session, const Request &req) {
        (void)server;
        (void)session;
        (void)req;
    }
};

struct MitmClientInfo {
    u64 process_id = 0;
    u64 program_id = 0;
};

class IpcServer {
public:
    static constexpr size_t MaxSessions      = 8;
    static constexpr size_t MaxDomainObjects = 16;

    using AllocFn = void *(*)(size_t size);
    using FreeFn = void (*)(void *pointer);
    IpcServer() : IpcServer(nullptr, nullptr) {}
    IpcServer(AllocFn alloc, FreeFn free);
    virtual ~IpcServer();
    IpcServer(const IpcServer &) = delete;
    IpcServer &operator=(const IpcServer &) = delete;

    void AttachPort(Handle port, const char *name);

    Result AcceptMitmSession();

    Result AttachSession(Handle server_handle, ServerObject *object);

    void Run();

    void Stop() { m_stop = true; }

    Result ProcessSession(Handle session_handle);

    void CloseSession(Handle session_handle);

    Result RegisterSession(Handle server_handle, ServerObject *object, bool is_mitm, Handle forward_handle, u64 client_pid);
    Result CreateOutSession(ServerObject *object, Handle *out_client_handle);
    Result AllocateDomainObject(Handle session, ServerObject *object, u32 *out_id);
    Result AdoptDomainObject(Handle session, u32 object_id, ServerObject *object);

    size_t NumSessions() const {
        size_t count = 0;
        for (const auto &session : m_sessions) {
            if (session.handle != 0) {
                ++count;
            }
        }
        return count;
    }

    ServerObject *GetObject(Handle session_handle);

    void ForgetSession(Handle session_handle);
    Handle GetPortHandle() const { return m_port; }

    virtual Result AdoptSession(Handle server_handle, ServerObject *object, bool is_mitm, Handle forward_handle,
                                u64 client_pid, u16 pointer_buffer_size, u32 domain_root_id = 0);

    virtual void OnRequestDone(Handle session_handle, const Request &req, bool control, bool forwarded, Result rc) {
        (void)session_handle; (void)req; (void)control; (void)forwarded; (void)rc;
    }

protected:
    virtual ServerObject *CreateMitmObject(Handle forward_session, const MitmClientInfo &client_info) {
        (void)forward_session;
        (void)client_info;
        return nullptr;
    }

private:
    struct Session {
        Handle        handle = 0;
        ServerObject *object = nullptr;
        bool          is_mitm = false;
        Handle        forward_handle = 0;
        u64           client_pid = 0;
        bool          is_domain = false;
        u32           domain_ids[MaxDomainObjects] = {};
        ServerObject *domain_objects[MaxDomainObjects] = {};
        size_t        num_domain_objects = 0;
        u16           pointer_buffer_size = PointerBufferSize;
        static constexpr size_t MaxHeldCopies = 8;
        Handle        held_copies[MaxHeldCopies] = {};
        alignas(8) u8 saved_request[TlsMessageBufferSize] = {};
    };

    Session *FindSession(Handle handle);
    Result ForwardRequest(Session *session, Request &req, Reply &reply);
    void SetReceiveList();
    void ServeSession(Handle handle);
    Result Dispatch(Request &req, Session *session, Reply &reply);

    Result HandleControl(Request &req, Session *session, Reply &reply);
    Result HandleDomainRequest(Request &req, Session *session, Reply &reply);
    Result ConvertToDomain(Session *session, Reply &reply);
    Result CopyFromDomain(Session *session, u32 object_id, Reply &reply);
    Result CloneSession(Request &req, Session *session, Reply &reply, bool ex);
    static ServerObject **FindDomainSlot(Session *session, u32 object_id);

    u8 *m_pointer_buffer = nullptr;
    u8 *m_out_scratch    = nullptr;
    FreeFn m_free        = nullptr;

    Session m_sessions[MaxSessions] = {};
    Handle  m_port = 0;
    char    m_name[9] = {};
    std::atomic<bool> m_stop{false};
};

}
