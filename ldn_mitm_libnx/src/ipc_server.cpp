#include "ipc_server.hpp"

#include "sm_mitm.h"

#include <cstring>
#include <new>

namespace ldn_nx {
namespace {
constexpr u32 ControlCommand_ConvertCurrentObjectToDomain = 0;
constexpr u32 ControlCommand_CopyFromCurrentDomain        = 1;
constexpr u32 ControlCommand_CloneCurrentObject           = 2;
constexpr u32 ControlCommand_QueryPointerBufferSize       = 3;
constexpr u32 ControlCommand_CloneCurrentObjectEx         = 4;

constexpr u64 MitmProcessIdTag   = 0xFFFE000000000000ull;
constexpr u64 OldProcessIdMask   = 0x0000FFFFFFFFFFFFull;

void ParseCmif(Request *req, bool session_is_domain) {
    u8 *const base = static_cast<u8 *>(req->base);
    req->hipc = hipcParseRequest(base);
    req->type = req->hipc.meta.type;

    u8 *const start = static_cast<u8 *>(cmifGetAlignedDataStart(req->hipc.data.data_words, base));

    if (req->IsControl()) {
        auto *hdr = reinterpret_cast<CmifInHeader *>(start);
        req->cmd_id  = hdr->command_id;
        req->token   = hdr->token;
        req->version = hdr->version;
        req->in_data = reinterpret_cast<const u8 *>(hdr + 1);
        const size_t data_bytes = req->hipc.meta.num_data_words * sizeof(u32);
        const size_t off = static_cast<size_t>(reinterpret_cast<u8 *>(hdr) - reinterpret_cast<u8 *>(req->hipc.data.data_words));
        req->in_size = data_bytes > off + sizeof(CmifInHeader)
            ? static_cast<u32>(data_bytes - off - sizeof(CmifInHeader))
            : 0;
        return;
    }

    if (!req->IsRequest()) {
        return;
    }

    if (session_is_domain) {
        auto *dh = reinterpret_cast<CmifDomainInHeader *>(start);
        req->is_domain = true;
        req->object_id = dh->object_id;
        if (dh->type == CmifDomainRequestType_Close) {
            req->close_object = true;
            return;
        }
        if (dh->type != CmifDomainRequestType_SendMessage) {
            return;
        }
        req->num_in_objects = dh->num_in_objects;
        auto *hdr = reinterpret_cast<CmifInHeader *>(dh + 1);
        req->cmd_id  = hdr->command_id;
        req->token   = hdr->token;
        req->version = hdr->version;
        req->in_data = reinterpret_cast<const u8 *>(hdr + 1);
        req->in_size = dh->data_size >= sizeof(CmifInHeader)
            ? static_cast<u32>(dh->data_size - sizeof(CmifInHeader))
            : 0;
        return;
    }

    auto *hdr = reinterpret_cast<CmifInHeader *>(start);
    req->cmd_id  = hdr->command_id;
    req->token   = hdr->token;
    req->version = hdr->version;
    req->in_data = reinterpret_cast<const u8 *>(hdr + 1);
    const size_t data_bytes = req->hipc.meta.num_data_words * sizeof(u32);
    const size_t off = static_cast<size_t>(reinterpret_cast<u8 *>(hdr) - reinterpret_cast<u8 *>(req->hipc.data.data_words));
    req->in_size = data_bytes > off + sizeof(CmifInHeader)
        ? static_cast<u32>(data_bytes - off - sizeof(CmifInHeader))
        : 0;
}

}

const u8 *Request::InPointer(u32 index, size_t *out_size) const {
    if (index >= this->hipc.meta.num_send_statics || this->hipc.data.send_statics == nullptr) {
        *out_size = 0;
        return nullptr;
    }
    const HipcStaticDescriptor *desc = &this->hipc.data.send_statics[index];
    *out_size = hipcGetStaticSize(desc);
    return static_cast<const u8 *>(hipcGetStaticAddress(desc));
}

const u8 *Request::InBuffer(u32 index, size_t *out_size) const {
    if (index >= this->hipc.meta.num_send_buffers || this->hipc.data.send_buffers == nullptr) {
        *out_size = 0;
        return nullptr;
    }
    const HipcBufferDescriptor *desc = &this->hipc.data.send_buffers[index];
    *out_size = hipcGetBufferSize(desc);
    return static_cast<const u8 *>(hipcGetBufferAddress(desc));
}

const u8 *Request::InAutoSelect(u32 index, size_t *out_size) const {
    size_t size = 0;
    const u8 *pointer = this->InPointer(index, &size);
    if (pointer != nullptr && size != 0) {
        *out_size = size;
        return pointer;
    }
    return this->InBuffer(index, out_size);
}

u8 *Request::AllocOutPointer(size_t size) const {
    if (this->pointer_scratch == nullptr || size == 0) {
        return nullptr;
    }
    const size_t offset = AlignUp(this->pointer_scratch_used, 16);
    if (offset > this->pointer_scratch_size || size > this->pointer_scratch_size - offset) {
        return nullptr;
    }
    this->pointer_scratch_used = offset + size;
    u8 *const out = this->pointer_scratch + offset;
    std::memset(out, 0, size);
    return out;
}

u8 *Request::OutPointer(u32 index, size_t in_data_size, size_t *out_capacity) const {
    *out_capacity = 0;
    if (this->pointer_scratch == nullptr || this->base == nullptr || this->hipc.data.data_words == nullptr) {
        return nullptr;
    }

    size_t table_offset = 16 + sizeof(CmifInHeader) + in_data_size;
    if (this->is_domain) {
        table_offset += sizeof(CmifDomainInHeader) + static_cast<size_t>(this->num_in_objects) * sizeof(u32);
    }
    table_offset = AlignUp(table_offset, sizeof(u16));

    const u8 *const words = reinterpret_cast<const u8 *>(this->hipc.data.data_words);
    const size_t words_offset = static_cast<size_t>(words - static_cast<const u8 *>(this->base));
    const size_t entry_end = table_offset + (static_cast<size_t>(index) + 1) * sizeof(u16);
    if (entry_end > this->hipc.meta.num_data_words * sizeof(u32) || words_offset + entry_end > TlsMessageBufferSize) {
        return nullptr;
    }

    const u8 *const table = words + table_offset;
    u16 size = 0;
    std::memcpy(&size, table + static_cast<size_t>(index) * sizeof(u16), sizeof(size));
    u8 *const out = this->AllocOutPointer(size);
    if (out != nullptr) {
        *out_capacity = size;
    }
    return out;
}

u8 *Request::OutBuffer(u32 index, size_t *out_capacity) const {
    if (index >= this->hipc.meta.num_recv_buffers || this->hipc.data.recv_buffers == nullptr) {
        *out_capacity = 0;
        return nullptr;
    }
    const HipcBufferDescriptor *desc = &this->hipc.data.recv_buffers[index];
    *out_capacity = hipcGetBufferSize(desc);
    return static_cast<u8 *>(hipcGetBufferAddress(desc));
}

u8 *Request::OutAutoSelect(u32 index, size_t in_data_size, size_t *out_capacity, bool *is_pointer) const {
    u8 *pointer = this->OutPointer(index, in_data_size, out_capacity);
    if (pointer != nullptr && *out_capacity != 0) {
        *is_pointer = true;
        return pointer;
    }
    *is_pointer = false;
    return this->OutBuffer(index, out_capacity);
}

Handle Request::InHandle(u32 index) const {
    if (index >= this->hipc.meta.num_copy_handles || this->hipc.data.copy_handles == nullptr) {
        return 0;
    }
    return this->hipc.data.copy_handles[index];
}

void *Reply::Alloc(size_t size, size_t alignment) {
    const size_t offset = AlignUp(m_used, alignment);
    if (offset + size > sizeof(m_scratch)) {
        return nullptr;
    }
    std::memset(m_scratch + offset, 0, size);
    m_used = offset + size;
    return m_scratch + offset;
}

void Reply::AddObject(ServerObject *object) {
    if (object == nullptr) {
        m_failed = true;
        return;
    }
    if (m_num_objects >= MaxOutObjects) {
        delete object;
        m_failed = true;
        return;
    }
    if (m_req.is_domain) {
        u32 id = 0;
        if (R_FAILED(m_server.AllocateDomainObject(m_req.session, object, &id))) {
            delete object;
            m_failed = true;
            return;
        }
        m_object_ids[m_num_objects] = id;
    } else {
        Handle client = 0;
        if (R_FAILED(m_server.CreateOutSession(object, &client))) {
            delete object;
            m_failed = true;
            return;
        }
        m_object_handles[m_num_objects] = client;
    }
    m_num_objects++;
}

void Reply::AddMoveHandle(Handle handle) {
    if (m_num_move_handles < MaxOutHandles) {
        m_move_handles[m_num_move_handles++] = handle;
    }
}

void Reply::AddCopyHandle(Handle handle) {
    if (m_num_copy_handles < MaxOutHandles) {
        m_copy_handles[m_num_copy_handles++] = handle;
    }
}

void Reply::AddOutPointer(const void *address, size_t size) {
    if (m_num_out_pointers < MaxOutObjects) {
        m_out_pointers[m_num_out_pointers] = address;
        m_out_pointer_sizes[m_num_out_pointers] = size;
        ++m_num_out_pointers;
    }
}

Result Reply::Finish(Result rc) {
    u8 *const base = static_cast<u8 *>(armGetTls());
    const bool domain = m_req.is_domain;

    if (m_failed && R_SUCCEEDED(rc)) {
        rc = ResultServerOutOfResource;
    }

    auto compute = [&](size_t *out_raw_size, u32 *out_words, size_t *out_move) {
        const size_t header_bytes = sizeof(CmifOutHeader) + (domain ? sizeof(CmifDomainOutHeader) : 0);
        const size_t object_bytes = domain ? m_num_objects * sizeof(u32) : 0;
        const size_t table_bytes  = m_num_out_pointers * sizeof(u16);
        const size_t raw_size     = header_bytes + m_used + object_bytes + table_bytes;
        const size_t num_move     = m_num_move_handles + (domain ? 0 : m_num_objects);
        const size_t handle_words = m_num_copy_handles + num_move;
        const size_t prefix       = sizeof(HipcHeader)
                                  + (handle_words != 0 ? sizeof(HipcSpecialHeader) + handle_words * sizeof(u32) : 0)
                                  + m_num_out_pointers * sizeof(HipcStaticDescriptor);
        *out_raw_size = raw_size;
        *out_words    = static_cast<u32>((AlignUp(raw_size, sizeof(u32)) + 0x10) / sizeof(u32));
        *out_move     = num_move;
        return prefix + *out_words * sizeof(u32);
    };

    size_t raw_size = 0, num_move = 0;
    u32 num_data_words = 0;
    if (compute(&raw_size, &num_data_words, &num_move) > TlsMessageBufferSize) {
        m_used = 0;
        m_num_objects = 0;
        m_num_move_handles = 0;
        m_num_copy_handles = 0;
        m_num_out_pointers = 0;
        rc = ResultServerOutOfResource;
        compute(&raw_size, &num_data_words, &num_move);
    }
    const size_t object_bytes = domain ? m_num_objects * sizeof(u32) : 0;
    (void)raw_size;

    const HipcRequest response = hipcMakeRequestInline(base,
        .type             = CmifCommandType_Invalid,
        .num_send_statics = static_cast<u32>(m_num_out_pointers),
        .num_data_words   = num_data_words,
        .num_copy_handles = static_cast<u32>(m_num_copy_handles),
        .num_move_handles = static_cast<u32>(num_move));

    u8 *data = static_cast<u8 *>(cmifGetAlignedDataStart(response.data_words, base));
    u8 *cursor = data;

    if (domain) {
        auto *domain_header = reinterpret_cast<CmifDomainOutHeader *>(cursor);
        std::memset(domain_header, 0, sizeof(*domain_header));
        domain_header->num_out_objects = static_cast<u32>(m_num_objects);
        cursor += sizeof(*domain_header);
    }

    auto *out_header = reinterpret_cast<CmifOutHeader *>(cursor);
    cursor += sizeof(*out_header);

    if (m_used > 0) {
        std::memcpy(cursor, m_scratch, m_used);
        cursor += m_used;
    }

    if (domain && m_num_objects > 0) {
        std::memcpy(cursor, m_object_ids, object_bytes);
        cursor += object_bytes;
    }

    if (m_num_out_pointers > 0) {
        auto *sizes = reinterpret_cast<u16 *>(cursor);
        for (size_t i = 0; i < m_num_out_pointers; ++i) {
            sizes[i] = static_cast<u16>(m_out_pointer_sizes[i]);
            response.send_statics[i] = hipcMakeSendStatic(m_out_pointers[i], m_out_pointer_sizes[i], static_cast<u8>(i));
        }
    }

    out_header->magic   = CmifOutHeaderMagic;
    out_header->version = 0;
    out_header->result  = rc;
    out_header->token   = m_req.token;

    size_t index = 0;
    if (!domain) {
        for (size_t i = 0; i < m_num_objects; ++i) {
            response.move_handles[index++] = m_object_handles[i];
        }
    }
    for (size_t i = 0; i < m_num_move_handles; ++i) {
        response.move_handles[index++] = m_move_handles[i];
    }
    for (size_t i = 0; i < m_num_copy_handles; ++i) {
        response.copy_handles[i] = m_copy_handles[i];
    }

    return 0;
}

IpcServer::IpcServer(AllocFn alloc, FreeFn free) : m_free(free) {
    if (alloc != nullptr && free != nullptr) {
        m_pointer_buffer = static_cast<u8 *>(alloc(PointerBufferSize));
        m_out_scratch    = static_cast<u8 *>(alloc(PointerBufferSize));
    } else {
        m_free = nullptr;
        m_pointer_buffer = new (std::nothrow) u8[PointerBufferSize]();
        m_out_scratch    = new (std::nothrow) u8[PointerBufferSize]();
    }
}

IpcServer::~IpcServer() {
    if (m_free != nullptr) {
        m_free(m_pointer_buffer);
        m_free(m_out_scratch);
    } else {
        delete[] m_pointer_buffer;
        delete[] m_out_scratch;
    }
    for (auto &session : m_sessions) {
        if (session.object != nullptr) {
            session.object->Release();
            delete session.object;
            session.object = nullptr;
        }
        for (size_t i = 0; i < MaxDomainObjects; ++i) {
            if (session.domain_objects[i] != nullptr) {
                session.domain_objects[i]->Release();
                delete session.domain_objects[i];
                session.domain_objects[i] = nullptr;
            }
        }
    }
}

void IpcServer::AttachPort(Handle port, const char *name) {
    m_port = port;
    std::strncpy(m_name, name, sizeof(m_name) - 1);
}

IpcServer::Session *IpcServer::FindSession(Handle handle) {
    for (auto &session : m_sessions) {
        if (session.handle == handle && session.handle != 0) {
            return &session;
        }
    }
    return nullptr;
}

Result IpcServer::RegisterSession(Handle server_handle, ServerObject *object, bool is_mitm, Handle forward_handle, u64 client_pid) {
    for (auto &session : m_sessions) {
        if (session.handle == 0) {
            session.handle         = server_handle;
            session.object         = object;
            session.is_mitm        = is_mitm;
            session.forward_handle = forward_handle;
            session.client_pid     = client_pid;
            session.is_domain      = false;
            session.num_domain_objects = 0;
            session.pointer_buffer_size = static_cast<u16>(PointerBufferSize);
            return 0;
        }
    }
    return 1;
}

Result IpcServer::CreateOutSession(ServerObject *object, Handle *out_client_handle) {
    Handle server_handle = 0;
    Handle client_handle = 0;
    if (R_FAILED(svcCreateSession(&server_handle, &client_handle, 0, 0))) {
        return 1;
    }
    if (R_FAILED(this->RegisterSession(server_handle, object, false, 0, 0))) {
        svcCloseHandle(server_handle);
        svcCloseHandle(client_handle);
        return 1;
    }
    *out_client_handle = client_handle;
    return 0;
}

Result IpcServer::AllocateDomainObject(Handle session_handle, ServerObject *object, u32 *out_id) {
    Session *session = this->FindSession(session_handle);
    if (session == nullptr || !session->is_domain) {
        return 1;
    }
    u32 id = 1;
    while (FindDomainSlot(session, id) != nullptr) {
        ++id;
    }
    for (size_t i = 0; i < MaxDomainObjects; ++i) {
        if (session->domain_objects[i] == nullptr) {
            session->domain_ids[i]     = id;
            session->domain_objects[i] = object;
            ++session->num_domain_objects;
            *out_id = id;
            return 0;
        }
    }
    return 1;
}

Result IpcServer::AdoptDomainObject(Handle session_handle, u32 object_id, ServerObject *object) {
    Session *session = this->FindSession(session_handle);
    if (session == nullptr || !session->is_domain || object_id == 0 || object == nullptr ||
        FindDomainSlot(session, object_id) != nullptr) {
        return 1;
    }
    for (size_t i = 0; i < MaxDomainObjects; ++i) {
        if (session->domain_objects[i] == nullptr) {
            session->domain_ids[i]     = object_id;
            session->domain_objects[i] = object;
            ++session->num_domain_objects;
            return 0;
        }
    }
    return 1;
}

ServerObject **IpcServer::FindDomainSlot(Session *session, u32 object_id) {
    if (object_id == 0) {
        return nullptr;
    }
    for (size_t i = 0; i < MaxDomainObjects; ++i) {
        if (session->domain_objects[i] != nullptr && session->domain_ids[i] == object_id) {
            return &session->domain_objects[i];
        }
    }
    return nullptr;
}

void IpcServer::ForgetSession(Handle session_handle) {
    Session *session = this->FindSession(session_handle);
    if (session != nullptr) {
        *session = Session{};
    }
}

ServerObject *IpcServer::GetObject(Handle session_handle) {
    Session *session = this->FindSession(session_handle);
    return session != nullptr ? session->object : nullptr;
}

Result IpcServer::ConvertToDomain(Session *session, Reply &reply) {
    if (session->is_domain || session->object == nullptr) {
        return 1;
    }

    u32 root_id = 1;
    if (session->is_mitm && session->forward_handle != 0) {
        const Result rc = cmifConvertCurrentObjectToDomain(session->forward_handle, &root_id);
        if (R_FAILED(rc)) {
            return rc;
        }
    }

    auto *id = reply.Out<u32>();
    if (id == nullptr) {
        return 1;
    }
    for (size_t i = 0; i < MaxDomainObjects; ++i) {
        session->domain_objects[i] = nullptr;
        session->domain_ids[i] = 0;
    }
    session->num_domain_objects = 1;
    session->domain_ids[0]      = root_id;
    session->domain_objects[0]  = session->object;
    if (session->is_mitm && session->object != nullptr) {
        session->object->OnConvertedToDomain(root_id);
    }
    session->object             = nullptr;
    session->is_domain          = true;
    *id = root_id;
    return 0;
}

Result IpcServer::CopyFromDomain(Session *session, u32 object_id, Reply &reply) {
    if (object_id == 0 || object_id > MaxDomainObjects) {
        return 1;
    }
    ServerObject **slot = FindDomainSlot(session, object_id);
    if (slot == nullptr) {
        return session->is_mitm ? ResultShouldForwardToSession : 1;
    }
    ServerObject *object = *slot;
    if (session->is_mitm && object->IsForwardingProxy()) {
        return ResultShouldForwardToSession;
    }
    Handle client = 0;
    if (R_FAILED(this->CreateOutSession(object, &client))) { return 1; }
    reply.AddMoveHandle(client);
    return 0;
}

Result IpcServer::AdoptSession(Handle server_handle, ServerObject *object, bool is_mitm, Handle forward_handle,
                               u64 client_pid, u16 pointer_buffer_size, u32 domain_root_id) {
    const Result rc = this->RegisterSession(server_handle, object, is_mitm, forward_handle, client_pid);
    if (R_FAILED(rc)) {
        return rc;
    }
    Session *session = this->FindSession(server_handle);
    if (session != nullptr) {
        session->pointer_buffer_size = pointer_buffer_size;
        if (domain_root_id != 0) {
            session->num_domain_objects = 1;
            session->domain_ids[0]      = domain_root_id;
            session->domain_objects[0]  = session->object;
            if (session->is_mitm && session->object != nullptr) {
                session->object->OnConvertedToDomain(domain_root_id);
            }
            session->object    = nullptr;
            session->is_domain = true;
        }
    }
    return 0;
}

Result IpcServer::CloneSession(Request &req, Session *session, Reply &reply, bool ex) {
    ServerObject *root = session->object;
    u32 root_id = 0;
    if (session->is_domain) {
        root = nullptr;
        for (size_t i = 0; i < MaxDomainObjects; ++i) {
            if (session->domain_objects[i] != nullptr) {
                root = session->domain_objects[i];
                root_id = session->domain_ids[i];
                break;
            }
        }
    }
    if (root == nullptr) {
        return 1;
    }
    u32 tag = 0;
    if (ex) {
        if (!req.InSizeOk(sizeof(u32))) {
            return 1;
        }
        std::memcpy(&tag, req.in_data, sizeof(tag));
    }

    Handle forward = 0;
    if (session->is_mitm && session->forward_handle != 0) {
        const Result rc = ex ? cmifCloneCurrentObjectEx(session->forward_handle, tag, &forward)
                             : cmifCloneCurrentObject(session->forward_handle, &forward);
        if (R_FAILED(rc)) {
            return rc;
        }
    }

    ServerObject *clone = root->Clone(forward);
    if (clone == nullptr) {
        if (forward != 0) {
            svcCloseHandle(forward);
        }
        return 1;
    }

    Handle server_handle = 0, client_handle = 0;
    if (R_FAILED(svcCreateSession(&server_handle, &client_handle, 0, 0))) {
        if (forward != 0) {
            svcCloseHandle(forward);
        }
        delete clone;
        return ResultServerOutOfResource;
    }

    const Result rc = this->AdoptSession(server_handle, clone, session->is_mitm, forward, session->client_pid,
                                         session->pointer_buffer_size, root_id);
    if (R_FAILED(rc)) {
        svcCloseHandle(server_handle);
        svcCloseHandle(client_handle);
        if (forward != 0) {
            svcCloseHandle(forward);
        }
        delete clone;
        return ResultServerOutOfResource;
    }
    if (session->is_domain) {
        for (size_t i = 0; i < MaxDomainObjects; ++i) {
            ServerObject *object = session->domain_objects[i];
            if (object == nullptr || session->domain_ids[i] == root_id || !object->IsForwardingProxy()) {
                continue;
            }
            ServerObject *copy = object->Clone(0);
            if (copy != nullptr && R_FAILED(this->AdoptDomainObject(server_handle, session->domain_ids[i], copy))) {
                delete copy;
            }
        }
    }
    reply.AddMoveHandle(client_handle);
    return 0;
}

Result IpcServer::HandleControl(Request &req, Session *session, Reply &reply) {
    switch (req.cmd_id) {
        case ControlCommand_CloneCurrentObject:
            return this->CloneSession(req, session, reply, false);
        case ControlCommand_CloneCurrentObjectEx:
            return this->CloneSession(req, session, reply, true);
        case ControlCommand_ConvertCurrentObjectToDomain:
            return this->ConvertToDomain(session, reply);
        case ControlCommand_CopyFromCurrentDomain: {
            if (!req.InSizeOk(sizeof(u32))) {
                return 1;
            }
            return this->CopyFromDomain(session, *reinterpret_cast<const u32 *>(req.in_data), reply);
        }
        case ControlCommand_QueryPointerBufferSize: {
            auto *size = reply.Out<u16>();
            if (size == nullptr) {
                return 1;
            }
            *size = session->pointer_buffer_size;
            return 0;
        }
        default:
            return 1;
    }
}

Result IpcServer::HandleDomainRequest(Request &req, Session *session, Reply &reply) {
    ServerObject **slot = FindDomainSlot(session, req.object_id);

    if (slot == nullptr) {
        return session->is_mitm ? ResultShouldForwardToSession : (req.close_object ? 0 : 1);
    }

    if (req.close_object) {
        ServerObject *object = *slot;
        const bool forward = session->is_mitm && object->IsForwardingProxy();
        *slot = nullptr;
        if (session->num_domain_objects > 0) {
            --session->num_domain_objects;
        }
        object->Release();
        delete object;
        return forward ? ResultShouldForwardToSession : 0;
    }
    return (*slot)->Invoke(req, reply);
}

Result IpcServer::Dispatch(Request &req, Session *session, Reply &reply) {
    if (session->object == nullptr) {
        return 1;
    }
    return session->object->Invoke(req, reply);
}

Result IpcServer::ForwardRequest(Session *session, Request &req, Reply &reply) {
    (void)req;
    if (session->forward_handle == 0) {
        return reply.Finish(ResultServerOutOfResource);
    }

    alignas(8) u8 message[TlsMessageBufferSize];
    std::memcpy(message, session->saved_request, sizeof(message));

    HipcParsedRequest parsed = hipcParseRequest(message);

    if (parsed.meta.send_pid) {
        auto *pid = reinterpret_cast<u64 *>(message + sizeof(HipcHeader) + sizeof(HipcSpecialHeader));
        *pid = MitmProcessIdTag | (*pid & OldProcessIdMask);
    }

    {
        HipcMetadata meta = parsed.meta;
        meta.num_recv_statics = HIPC_AUTO_RECV_STATIC;
        alignas(8) u8 patched[TlsMessageBufferSize];
        std::memcpy(patched, message, sizeof(patched));
        const HipcRequest layout = hipcMakeRequest(patched, meta);
        if (m_out_scratch != nullptr &&
            reinterpret_cast<u8 *>(layout.recv_list) + sizeof(HipcRecvListEntry) <= patched + sizeof(patched)) {
            layout.recv_list[0] = hipcMakeRecvStatic(m_out_scratch, PointerBufferSize);
            std::memcpy(message, patched, sizeof(message));
            parsed = hipcParseRequest(message);
        }
    }

    Handle copies[16] = {};
    u32 num_copies = parsed.meta.num_copy_handles;
    if (num_copies > 16) {
        num_copies = 16;
    }
    for (u32 i = 0; i < num_copies; ++i) {
        copies[i] = parsed.data.copy_handles[i];
    }

    std::memcpy(armGetTls(), message, sizeof(message));
    const Result rc = svcSendSyncRequest(session->forward_handle);

    for (u32 i = 0; i < num_copies; ++i) {
        if (copies[i] == 0) {
            continue;
        }
        bool held = false;
        for (Handle &slot : session->held_copies) {
            if (slot == 0) {
                slot = copies[i];
                held = true;
                break;
            }
        }
        if (!held) {
            svcCloseHandle(copies[i]);
        }
    }

    if (R_FAILED(rc)) {
        return reply.Finish(rc);
    }

    return 0;
}

void IpcServer::CloseSession(Handle session_handle) {
    Session *session = this->FindSession(session_handle);
    if (session == nullptr) {
        return;
    }

    ServerObject *object = session->object;
    session->object = nullptr;
    bool keep_forward = false;
    ServerObject *root = object;
    if (root == nullptr && session->is_domain) {
        for (size_t i = 0; i < MaxDomainObjects && root == nullptr; ++i) {
            root = session->domain_objects[i];
        }
    }
    if (root != nullptr && session->forward_handle != 0) {
        keep_forward = root->KeepForwardHandle(session->forward_handle);
    }
    if (object != nullptr) {
        object->Release();
        delete object;
    }
    for (size_t i = 0; i < MaxDomainObjects; ++i) {
        ServerObject *domain_object = session->domain_objects[i];
        session->domain_objects[i] = nullptr;
        session->domain_ids[i] = 0;
        if (domain_object != nullptr) {
            domain_object->Release();
            delete domain_object;
        }
    }

    const Handle forward_handle = session->forward_handle;
    session->handle = 0;
    session->forward_handle = 0;
    session->is_mitm = false;
    session->is_domain = false;
    session->client_pid = 0;
    session->num_domain_objects = 0;

    if (forward_handle != 0 && !keep_forward) {
        svcCloseHandle(forward_handle);
    }
    for (Handle &held : session->held_copies) {
        if (held != 0) {
            svcCloseHandle(held);
            held = 0;
        }
    }
    svcCloseHandle(session_handle);
}

Result IpcServer::ProcessSession(Handle session_handle) {
    Session *session = this->FindSession(session_handle);
    if (session == nullptr) {
        return 1;
    }
    if (session->object == nullptr && !session->is_domain) {
        this->CloseSession(session_handle);
        return 1;
    }

    std::memcpy(session->saved_request, armGetTls(), TlsMessageBufferSize);

    Request req{};
    req.base    = session->saved_request;
    req.session = session_handle;
    req.pointer_scratch      = m_out_scratch;
    req.pointer_scratch_size = m_out_scratch != nullptr ? PointerBufferSize : 0;
    ParseCmif(&req, session->is_domain);

    Reply reply(*this, req);

    if (req.IsClose()) {
        this->CloseSession(session_handle);
        return 0;
    }

    Result rc;
    if (req.IsControl()) {
        rc = this->HandleControl(req, session, reply);
    } else if (!req.IsRequest()) {
        rc = ResultUnknownCommandId;
    } else if (session->is_domain) {
        rc = this->HandleDomainRequest(req, session, reply);
    } else {
        rc = this->Dispatch(req, session, reply);
    }

    const bool control = req.IsControl();
    if (rc == ResultShouldForwardToSession && session->is_mitm) {
        const Result frc = this->ForwardRequest(session, req, reply);
        if (R_SUCCEEDED(frc) && req.IsRequest()) {
            ServerObject *handler = session->object;
            if (session->is_domain) {
                ServerObject **slot = FindDomainSlot(session, req.object_id);
                handler = slot != nullptr ? *slot : nullptr;
            }
            if (handler != nullptr) {
                handler->OnForwarded(*this, session_handle, req);
            }
        }
        this->OnRequestDone(session_handle, req, control, true, frc);
        return frc;
    }

    const Result frc = reply.Finish(rc);
    this->OnRequestDone(session_handle, req, control, false, rc);
    return frc;
}

Result IpcServer::AttachSession(Handle server_handle, ServerObject *object) {
    return this->RegisterSession(server_handle, object, false, 0, 0);
}

Result IpcServer::AcceptMitmSession() {
    if (m_port == 0) {
        return 1;
    }

    Handle session_handle = 0;
    if (R_FAILED(svcAcceptSession(&session_handle, m_port))) {
        return 1;
    }

    Handle forward_handle = 0;
    LdnMitmProcessInfo process_info{};
    if (R_FAILED(ldn_sm_mitm_acknowledge(&forward_handle, &process_info, m_name))) {
        svcCloseHandle(session_handle);
        return 1;
    }

    MitmClientInfo client_info{};
    client_info.process_id = process_info.process_id;
    client_info.program_id = process_info.program_id;

    ServerObject *object = this->CreateMitmObject(forward_handle, client_info);
    if (object == nullptr) {
        svcCloseHandle(forward_handle);
        svcCloseHandle(session_handle);
        return 1;
    }

    u16 pointer_size = static_cast<u16>(PointerBufferSize);
    u16 forward_pointer_size = 0;
    if (R_SUCCEEDED(cmifQueryPointerBufferSize(forward_handle, &forward_pointer_size))) {
        pointer_size = forward_pointer_size < PointerBufferSize ? forward_pointer_size : static_cast<u16>(PointerBufferSize);
    }

    if (R_FAILED(this->AdoptSession(session_handle, object, true, forward_handle, client_info.process_id, pointer_size))) {
        svcCloseHandle(forward_handle);
        svcCloseHandle(session_handle);
        delete object;
        return 1;
    }

    return 0;
}

void IpcServer::SetReceiveList() {
    const HipcRequest request = hipcMakeRequestInline(armGetTls(),
        .num_recv_statics = HIPC_AUTO_RECV_STATIC);
    request.recv_list[0] = hipcMakeRecvStatic(m_pointer_buffer, PointerBufferSize);
}

void IpcServer::ServeSession(Handle handle) {
    s32 index = -1;
    Handle target = handle;

    this->SetReceiveList();
    Result rc = svcReplyAndReceive(&index, &target, 1, 0, 0);
    if (R_FAILED(rc)) {
        if (rc == ResultKernelSessionClosed) {
            this->CloseSession(handle);
        } else if (rc != ResultKernelCancelled) {
            svcSleepThread(1'000'000);
        }
        return;
    }

    this->ProcessSession(handle);
    if (this->FindSession(handle) == nullptr) {
        return;
    }

    rc = svcReplyAndReceive(&index, nullptr, 0, handle, 0);
    if (rc == ResultKernelSessionClosed) {
        this->CloseSession(handle);
    }
}

void IpcServer::Run() {
    if (m_pointer_buffer == nullptr || m_out_scratch == nullptr) {
        return;
    }

    Handle handles[MaxSessions + 1] = {};

    while (!m_stop) {
        s32 count = 0;
        if (m_port != 0) {
            handles[count++] = m_port;
        }
        for (auto &session : m_sessions) {
            if (session.handle != 0) {
                handles[count++] = session.handle;
            }
        }
        if (count == 0) {
            return;
        }

        s32 index = -1;
        const Result rc = svcWaitSynchronization(&index, handles, count, UINT64_MAX);
        if (R_FAILED(rc) || index < 0 || index >= count) {
            if (m_stop) {
                break;
            }
            if (rc != ResultKernelCancelled) {
                svcSleepThread(1'000'000);
            }
            continue;
        }

        const Handle ready = handles[index];
        if (m_port != 0 && ready == m_port) {
            this->AcceptMitmSession();
            continue;
        }
        this->ServeSession(ready);
    }
}

}
