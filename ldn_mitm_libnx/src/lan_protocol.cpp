#include "lan_protocol.hpp"
#include "debug.hpp"
#include <memory>
#include <cstring>
// Only used when debuging
#define DISABLE_COMPRESS 0

int Pollable::Poll(ldn_net::Backend &net, Pollable *fds[], size_t nfds, int timeout) {
    ldn_net::PollEntry pfds[nfds];
    for (size_t i = 0; i < nfds; i++) {
        pfds[i].fd = fds[i] ? fds[i]->getFd() : -1;
        pfds[i].revents = 0;
    }
    int rc = net.Poll(pfds, nfds, timeout);
    if (rc < 0) {
        LogFormat("Pollable::Poll failed %d", rc);
        return -1;
    }
    if (rc == 0) {
        return 0;
    }
    for (size_t i = 0; i < nfds; i++) {
        const ldn_net::PollEntry &pfd = pfds[i];

        if (pfd.revents != 0 && pfd.fd >= 0) {
            if (pfd.revents & (ldn_net::PollErr | ldn_net::PollHup)) {
                LogFormat("Poll: (POLLERR | POLLHUP) %zu(%d) revents=0x%x", i, pfd.fd, pfd.revents);
                fds[i]->onClose();
            } else if (pfd.revents & ldn_net::PollIn) {
                int rc = fds[i]->onRead();
                if (rc != 0) {
                    LogFormat("Pollable::Poll close %d", rc);
                    fds[i]->onClose();
                }
            }
        }
    }

    return 0;
}

LanSocket::~LanSocket() {
    this->close();
}

void LanSocket::close() {
    if (this->fd != -1) {
        this->net.Close(this->fd);
        this->fd = -1;
    }
}

void LanSocket::resetRecvSize() {
    this->recvSize = 0;
}

int LanSocket::recvPartPacket(u8 *buffer, size_t bufLen, ldn_net::Addr *addr) {
	(void)(bufLen);
    constexpr int HeaderSize = sizeof(LANPacketHeader);
    ssize_t len = this->recvfrom((void *)(this->buffer + this->recvSize), sizeof(this->buffer) - this->recvSize, addr);
    if (len <= 0) {
        return static_cast<int>(len);
    }
    this->recvSize += len;

    if (this->recvSize < HeaderSize) {
        LogFormat("recvPartPacket this->recvSize < HeaderSize");
        return 0;
    }

    LANPacketHeader *header = (decltype(header))this->buffer;
    if (header->magic != LANMagic) {
        LogFormat("recvPartPacket header->magic != LANMagic");
        this->resetRecvSize();
        return 0;
    }

    const size_t total = HeaderSize + header->length;
    if (total > bufLen) {
        LogFormat("recvPartPacket total > bufLen");
        this->resetRecvSize();
        return 0;
    }
    if (this->recvSize < total) {
        LogFormat("recvPartPacket this->recvSize < total. len: %d total: %d", static_cast<int>(len), static_cast<int>(total));
        return 0;
    }

    std::memcpy(buffer, this->buffer, total);
    this->recvSize -= total;
    std::memmove(this->buffer, this->buffer + total, this->recvSize);

    return total;
}

int LanSocket::recvPacket(MessageCallback callback) {
    constexpr int HeaderSize = sizeof(LANPacketHeader);
    u8 buffer[BufferSize];
    u8 decompressBuffer[BufferSize];

    ssize_t len;
    ldn_net::Addr addr;

    len = this->recvPartPacket(buffer, sizeof(buffer), &addr);

    if (len <= 0) {
        return len;
    }

    LANPacketHeader *header = (decltype(header))buffer;

    auto body = buffer + HeaderSize;
    auto bodyLen = len - HeaderSize;
    if (header->compressed) {
        size_t outSize = sizeof(decompressBuffer);
        if (decompress(body, bodyLen, decompressBuffer, &outSize) != 0) {
            LogFormat("Decompress error");
            LogHex(header, HeaderSize);
            LogHex(body, bodyLen);
            return -1;
        }
        if (outSize != header->decompress_length) {
            LogFormat("Decompress error length not match");
            return -1;
        }
        body = decompressBuffer;
        bodyLen = outSize;
    }

    m_lastSender = addr;
    ReplyFunc reply = [&](LANPacketType type, const void *data, size_t size) {
        return this->sendPacket(type, data, size, &addr);
    };
    return callback(header->type, body, bodyLen, reply);
}
int LanSocket::sendPacket(LANPacketType type, const void *data, size_t size) {
    return this->sendPacket(type, data, size, nullptr);
}
int LanSocket::sendPacket(LANPacketType type, const void *data, size_t size, const ldn_net::Addr *addr) {
    LANPacketHeader header;
    this->prepareHeader(header, type);
    if (data == NULL) {
        size = 0;
    }
    header.length = size;
    u8 buf[size + sizeof(header)];
    if (size > 0) {
        u8 compressed[size];
        size_t outSize = size;
        if (this->compress(data, size, compressed, &outSize) == 0) {
            std::memcpy(buf + sizeof(header), compressed, outSize);
            header.decompress_length = header.length;
            header.length = outSize;
            header.compressed = true;
        } else {
            std::memcpy(buf + sizeof(header), data, size);
        }
    }
    std::memcpy(buf, &header, sizeof(header));

    return this->sendto(buf, header.length + sizeof(header), addr);
}

void LanSocket::prepareHeader(LANPacketHeader &header, LANPacketType type) {
    header.magic = LANMagic;
    header.type = type;
    header.compressed = false;
    header.length = 0;
    header.decompress_length = 0;
    header._reserved[0] = 0;
    header._reserved[1] = 0;
}

ssize_t TcpLanSocketBase::recvfrom(void *buf, size_t len, ldn_net::Addr *addr) {
	(void)(addr);
    auto rc = this->net.Recv(this->fd, buf, len, nullptr);
    if (rc == 0) {
        return -0xFD23;
    }
    return rc;
}
int TcpLanSocketBase::sendto(const void *buf, size_t len, const ldn_net::Addr *addr) {
	(void)(addr);
    return this->net.Send(this->fd, buf, len, nullptr);
}

ssize_t UdpLanSocketBase::recvfrom(void *buf, size_t len, ldn_net::Addr *addr) {
    return this->net.Recv(this->fd, buf, len, addr);
}
int UdpLanSocketBase::sendto(const void *buf, size_t len, const ldn_net::Addr *addr) {
    return this->net.Send(this->fd, buf, len, addr);
}

int UdpLanSocketBase::sendBroadcast(LANPacketType type, const void *data, size_t size) {
    ldn_net::Addr addr;
    addr.ip = this->getBroadcast();
    addr.port = this->listenPort;

    return this->sendPacket(type, data, size, &addr);
}
int UdpLanSocketBase::sendBroadcast(LANPacketType type) {
    return this->sendBroadcast(type, nullptr, 0);
}

int LanSocket::compress(const void *input, size_t input_size, uint8_t *output, size_t *output_size) {
#if DISABLE_COMPRESS
    return -1;
#endif
    const uint8_t *in = (decltype(in))input;
    const uint8_t *in_end = in + input_size;
    uint8_t *out = output;
    uint8_t *out_end = output + *output_size;

    while (out < out_end && in < in_end) {
        uint8_t c = *in++;
        uint8_t count = 0;

        if (c == 0) {
            while (in < in_end && *in == 0 && count < 0xFF) {
                count += 1;
                in++;
            }
        }

        if (c == 0x00) {
            *out++ = 0;

            if (out == out_end)
                return -1;
            *out++ = count;
        } else {
            *out++ = c;
        }
    }

    *output_size = out - output;

    return in == in_end ? 0 : -1;
}

int LanSocket::decompress(const void *input, size_t input_size, uint8_t *output, size_t *output_size) {
    const uint8_t *in = (decltype(in))input;
    const uint8_t *in_end = in + input_size;
    uint8_t *out = output;
    uint8_t *out_end = output + *output_size;

    while (in < in_end && out < out_end) {
        uint8_t c = *in++;

        *out++ = c;
        if (c == 0) {
            if (in == in_end) {
                return -1;
            }
            uint8_t count = *in++;
            for (int i = 0; i < count; i++) {
                if (out == out_end) {
                    break;
                }
                *out++ = c;
            }
        }
    }

    *output_size = out - output;

    return in == in_end ? 0 : -1;
}