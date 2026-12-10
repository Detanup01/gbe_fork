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
// 2: password proof instead of the password, SEALED (end-to-end encrypted) packets between clients
constexpr uint8_t VERSION = 2;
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
    //                  u8 id_count, u64 ids[], str room, u8 proof[32], u64 cookie, u64 auth_token
    // proof: register_proof(), shows that the client knows the relay password without sending it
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
    // client -> client (direct or inside RELAY), when the players share a key (relay_room_key or relay_password):
    // u64 src_primary_id, u32 src_session, u64 counter, then ChaCha20-Poly1305 of (u8 inner type KCP/UNRELIABLE/
    // PUNCH/PUNCH_ACK, inner payload) with a 16 byte tag; the key is per sender and session, see dll/relay_client.cpp.
    // With a key, plain KCP/UNRELIABLE/PUNCH/PUNCH_ACK packets are ignored
    SEALED = 11,
};

// ---------------------------------------------------------------- SHA-256 / HMAC
// header only, so the relay server needs no crypto library

class Sha256 {
    uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    uint8_t block[64]{};
    size_t used = 0;
    uint64_t bits = 0;

    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void compress()
    {
        static const uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
        };
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (uint32_t)block[i * 4] << 24 | (uint32_t)block[i * 4 + 1] << 16 | (uint32_t)block[i * 4 + 2] << 8 | block[i * 4 + 3];
        }
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

public:
    Sha256 &update(const void *data, size_t len)
    {
        const uint8_t *p = (const uint8_t *)data;
        bits += (uint64_t)len * 8;
        while (len--) {
            block[used++] = *p++;
            if (used == 64) {
                compress();
                used = 0;
            }
        }
        return *this;
    }

    std::string digest() // 32 raw bytes, ends the calculation
    {
        uint64_t total = bits;
        uint8_t pad = 0x80;
        update(&pad, 1);
        pad = 0;
        while (used != 56) update(&pad, 1);
        for (int i = 7; i >= 0; --i) {
            uint8_t b = (uint8_t)(total >> (8 * i));
            update(&b, 1);
        }
        std::string out(32, '\0');
        for (int i = 0; i < 32; ++i) out[i] = (char)(h[i / 4] >> (24 - 8 * (i % 4)));
        return out;
    }
};

inline std::string hmac_sha256(const std::string &key, const std::string &msg)
{
    std::string k = key.size() > 64 ? Sha256().update(key.data(), key.size()).digest() : key;
    k.resize(64, '\0');
    std::string ipad = k, opad = k;
    for (int i = 0; i < 64; ++i) {
        ipad[i] ^= 0x36;
        opad[i] ^= 0x5c;
    }
    std::string inner = Sha256().update(ipad.data(), 64).update(msg.data(), msg.size()).digest();
    return Sha256().update(opad.data(), 64).update(inner.data(), inner.size()).digest();
}

constexpr size_t PROOF_SIZE = 32;

// bound to the relay's cookie, so a recorded REGISTER can't be used from another address or later
inline std::string register_proof(const std::string &password, uint64_t cookie, uint64_t primary_id, uint32_t session,
    uint32_t appid, const std::string &room)
{
    std::string msg = "gbe relay register";
    for (int i = 0; i < 8; ++i) msg += (char)(cookie >> (8 * i));
    for (int i = 0; i < 8; ++i) msg += (char)(primary_id >> (8 * i));
    for (int i = 0; i < 4; ++i) msg += (char)(session >> (8 * i));
    for (int i = 0; i < 4; ++i) msg += (char)(appid >> (8 * i));
    msg += room;
    return hmac_sha256(password, msg);
}

// compares without leaking where the first difference is
inline bool same_secret(const std::string &a, const std::string &b)
{
    if (a.size() != b.size()) return false;
    uint8_t diff = 0;
    for (size_t i = 0; i < a.size(); ++i) diff |= (uint8_t)(a[i] ^ b[i]);
    return diff == 0;
}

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
