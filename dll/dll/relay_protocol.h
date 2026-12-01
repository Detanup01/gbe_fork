// Wire format shared by the GBE relay client (dll/relay_client.cpp) and the relay server (tools/relay).
// Header only and without emulator dependencies, so the relay server can include it on its own.
//
// Every packet: 'G' 'B' 'R' <version> <type> <payload...>, integers little-endian, strings = u16 length + bytes.
// 'G' (0x47) can never start a valid protobuf message (wire type 7), so these packets can share
// the emulator's UDP socket with the old LAN packets.

#ifndef RELAY_PROTOCOL_INCLUDE
#define RELAY_PROTOCOL_INCLUDE

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace relay_proto {

constexpr uint8_t MAGIC_0 = 'G';
constexpr uint8_t MAGIC_1 = 'B';
constexpr uint8_t MAGIC_2 = 'R';
constexpr uint8_t VERSION = 1;
constexpr size_t HEADER_SIZE = 5;

constexpr uint16_t DEFAULT_RELAY_PORT = 27999;
constexpr size_t MAX_PACKET_SIZE = 65507;
// larger unreliable packets are sent reliably (KCP) to avoid IP fragmentation on the internet
constexpr size_t MAX_UNRELIABLE_PAYLOAD = 1200;
constexpr uint32_t KCP_MTU = 1200;
constexpr size_t MAX_PEERS_PER_PACKET = 16;
constexpr size_t MAX_IDS_PER_PEER = 8;

enum Type : uint8_t {
    // client -> relay: u64 primary_id, u32 session, u32 appid, u32 local_ip, u16 local_port,
    //                  u8 id_count, u64 ids[], str room, str password, u64 cookie, u64 auth_token
    // cookie: the last one from CHALLENGE (0 at first), proves the client receives packets at its address
    // auth_token: random per emulator instance, never sent to other clients, needed to take over
    //             the same primary_id from another address
    REGISTER = 1,
    // relay -> client: u32 public_ip, u16 public_port
    REGISTER_OK = 2,
    // relay -> client: str reason
    REGISTER_DENIED = 3,
    // relay -> client: u8 count, then per peer: u64 primary_id, u32 session, u32 public_ip, u16 public_port,
    //                  u32 local_ip, u16 local_port, u8 id_count, u64 ids[]
    PEERS = 4,
    // client -> relay: u64 dest_id, inner packet | relay -> client: u64 src_primary_id, inner packet
    RELAY = 5,
    // client -> client (direct): u64 src_primary_id, u32 src_session
    PUNCH = 6,
    PUNCH_ACK = 7,
    // client -> client (direct or inside RELAY): u64 src_primary_id, KCP segment(s)
    KCP = 8,
    // client -> client (direct or inside RELAY): u64 src_primary_id, serialized Common_Message
    UNRELIABLE = 9,
    // relay -> client: u64 cookie, answer to a REGISTER without a valid cookie, the client registers again with it
    CHALLENGE = 10,
};

// ip and port values are kept in host byte order inside the protocol helpers
struct Endpoint {
    uint32_t ip = 0;
    uint16_t port = 0;

    bool valid() const { return ip != 0 && port != 0; }
    bool operator==(const Endpoint &o) const { return ip == o.ip && port == o.port; }
    bool operator!=(const Endpoint &o) const { return !(*this == o); }
    bool operator<(const Endpoint &o) const { return ip < o.ip || (ip == o.ip && port < o.port); }
};

struct Peer_Entry {
    uint64_t primary_id = 0;
    uint32_t session = 0;
    Endpoint public_ep{};
    Endpoint local_ep{};
    std::vector<uint64_t> ids{};
};

inline bool is_relay_packet(const char *data, size_t len)
{
    return len >= HEADER_SIZE &&
        (uint8_t)data[0] == MAGIC_0 && (uint8_t)data[1] == MAGIC_1 && (uint8_t)data[2] == MAGIC_2;
}

class Writer {
    std::vector<char> buf{};

    void raw(const void *p, size_t n) { const char *c = (const char *)p; buf.insert(buf.end(), c, c + n); }

public:
    explicit Writer(Type type)
    {
        buf.reserve(64);
        u8(MAGIC_0); u8(MAGIC_1); u8(MAGIC_2); u8(VERSION); u8(type);
    }

    Writer &u8(uint8_t v) { buf.push_back((char)v); return *this; }
    Writer &u16(uint16_t v) { for (int i = 0; i < 2; ++i) buf.push_back((char)((v >> (8 * i)) & 0xFF)); return *this; }
    Writer &u32(uint32_t v) { for (int i = 0; i < 4; ++i) buf.push_back((char)((v >> (8 * i)) & 0xFF)); return *this; }
    Writer &u64(uint64_t v) { for (int i = 0; i < 8; ++i) buf.push_back((char)((v >> (8 * i)) & 0xFF)); return *this; }
    Writer &str(const std::string &s)
    {
        uint16_t n = (uint16_t)(s.size() > 0xFFFF ? 0xFFFF : s.size());
        u16(n);
        raw(s.data(), n);
        return *this;
    }
    Writer &bytes(const char *p, size_t n) { raw(p, n); return *this; }
    Writer &endpoint(const Endpoint &ep) { return u32(ep.ip).u16(ep.port); }

    const std::vector<char> &data() const { return buf; }
};

class Reader {
    const uint8_t *p;
    size_t len;
    size_t pos = 0;
    bool ok = true;

    bool need(size_t n) { if (!ok || pos + n > len) { ok = false; return false; } return true; }

public:
    Reader(const char *data, size_t size) : p((const uint8_t *)data), len(size)
    {
        if (!is_relay_packet(data, size) || p[3] != VERSION) ok = false;
        else pos = HEADER_SIZE;
    }

    bool good() const { return ok; }
    Type type() const { return (Type)p[4]; }

    uint8_t u8() { if (!need(1)) return 0; return p[pos++]; }
    uint16_t u16() { if (!need(2)) return 0; uint16_t v = (uint16_t)(p[pos] | (p[pos + 1] << 8)); pos += 2; return v; }
    uint32_t u32()
    {
        if (!need(4)) return 0;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= (uint32_t)p[pos + i] << (8 * i);
        pos += 4;
        return v;
    }
    uint64_t u64()
    {
        if (!need(8)) return 0;
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= (uint64_t)p[pos + i] << (8 * i);
        pos += 8;
        return v;
    }
    std::string str()
    {
        uint16_t n = u16();
        if (!need(n)) return {};
        std::string s((const char *)p + pos, n);
        pos += n;
        return s;
    }
    Endpoint endpoint() { Endpoint ep{}; ep.ip = u32(); ep.port = u16(); return ep; }

    // everything that was not read yet
    const char *rest() const { return (const char *)p + pos; }
    size_t rest_size() const { return ok ? len - pos : 0; }
};

inline void write_peer(Writer &w, const Peer_Entry &peer)
{
    w.u64(peer.primary_id).u32(peer.session).endpoint(peer.public_ep).endpoint(peer.local_ep);
    size_t count = peer.ids.size() > MAX_IDS_PER_PEER ? MAX_IDS_PER_PEER : peer.ids.size();
    w.u8((uint8_t)count);
    for (size_t i = 0; i < count; ++i) w.u64(peer.ids[i]);
}

inline Peer_Entry read_peer(Reader &r)
{
    Peer_Entry peer{};
    peer.primary_id = r.u64();
    peer.session = r.u32();
    peer.public_ep = r.endpoint();
    peer.local_ep = r.endpoint();
    uint8_t count = r.u8();
    for (uint8_t i = 0; i < count && i < MAX_IDS_PER_PEER && r.good(); ++i) peer.ids.push_back(r.u64());
    return peer;
}

}

#endif // RELAY_PROTOCOL_INCLUDE
