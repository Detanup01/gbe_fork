#include "dll/relay_client.h"
#include "dll/common_includes.h"
#include "kcp/ikcp.h"

#if defined(__WINDOWS__)
    #pragma warning(push, 0)
    #include "mbedtls/chachapoly.h"
    #pragma warning(pop)
#else
    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wall"
    #include "mbedtls/chachapoly.h"
    #pragma GCC diagnostic pop
#endif

#include <random>

using relay_proto::Reader;
using relay_proto::Writer;

constexpr auto REGISTER_INTERVAL = std::chrono::seconds(3);
constexpr auto REGISTER_TIMEOUT = std::chrono::seconds(10);
constexpr auto DENIED_RETRY_INTERVAL = std::chrono::seconds(30);
constexpr auto PEER_TIMEOUT = std::chrono::seconds(20);
constexpr auto PUNCH_INTERVAL = std::chrono::milliseconds(250);
constexpr auto PUNCH_BURST_DURATION = std::chrono::seconds(10);
constexpr auto PUNCH_RETRY_INTERVAL = std::chrono::seconds(30);
constexpr auto DIRECT_KEEPALIVE_INTERVAL = std::chrono::seconds(4);
constexpr auto DIRECT_TIMEOUT = std::chrono::seconds(15);
constexpr auto KCP_KEEPALIVE_INTERVAL = std::chrono::seconds(5);
// 3 missed KCP keepalives
constexpr auto PEER_ALIVE_TIMEOUT = std::chrono::seconds(15);
// sealed: session (4) + counter (8) + inner type (1) + tag (16)
constexpr uint32_t SEALED_OVERHEAD = 4 + 8 + 1 + 16;
// a packet header (5) + source id (8), and when relayed: another header (5) + destination id (8)
constexpr uint32_t KCP_SEGMENT_MTU = relay_proto::KCP_MTU - 26 - SEALED_OVERHEAD;
// Steam P2P messages are at most ~1 MB, this leaves plenty of room
constexpr uint32_t MAX_FRAME_SIZE = 16 * 1024 * 1024;
// reliable data waiting for an ack per peer (~5 MB), further reliable sends fail like a full Steam send buffer
constexpr uint32_t MAX_WAITSND_SEGMENTS = 4096;

static std::string ep_str(const relay_proto::Endpoint &ep)
{
    char buf[32];
    snprintf(buf, sizeof(buf), "%u.%u.%u.%u:%u",
        (ep.ip >> 24) & 0xFF, (ep.ip >> 16) & 0xFF, (ep.ip >> 8) & 0xFF, ep.ip & 0xFF, ep.port);
    return buf;
}

// both sides must derive the same KCP conversation id, a new session (restart) gives a new one
static uint32_t make_conv(uint32_t session_a, uint32_t session_b)
{
    uint32_t lo = session_a < session_b ? session_a : session_b;
    uint32_t hi = session_a < session_b ? session_b : session_a;
    uint32_t conv = lo ^ (hi * 0x9E3779B1u);
    return conv ? conv : 1;
}

static void put_le(std::string &out, uint64_t v, int bytes)
{
    for (int i = 0; i < bytes; ++i) out += (char)(v >> (8 * i));
}

// HKDF-SHA256 (RFC 5869) for one 32 byte key
static std::string hkdf(const std::string &secret, const std::string &salt, const std::string &info)
{
    const std::string prk = relay_proto::hmac_sha256(salt, secret);
    return relay_proto::hmac_sha256(prk, info + '\x01');
}

void Relay_Client::derive_master_key()
{
    const std::string &secret = room_key.size() ? room_key : password;
    master_key.clear();
    send_key.clear();
    if (secret.empty()) return;
    std::string info{};
    put_le(info, appid, 4);
    info += room;
    master_key = hkdf(secret, "gbe relay e2e v2", info);
}

// every sender has its own key per session, so counters (nonces) of different senders never meet under one key
std::string Relay_Client::sender_key(uint64_t primary_id, uint32_t peer_session) const
{
    std::string info = "sender";
    put_le(info, primary_id, 8);
    put_le(info, peer_session, 4);
    return relay_proto::hmac_sha256(master_key, info);
}

static void make_nonce(unsigned char nonce[12], uint64_t counter)
{
    memset(nonce, 0, 12);
    for (int i = 0; i < 8; ++i) nonce[4 + i] = (unsigned char)(counter >> (8 * i));
}

std::vector<char> Relay_Client::data_packet(relay_proto::Type type, const char *data, size_t len)
{
    const uint64_t me = ids.empty() ? 0 : ids[0];
    if (master_key.empty()) {
        Writer w(type);
        w.u64(me).bytes(data, len);
        return w.data();
    }

    if (send_key.empty() || send_key_id != me || send_key_session != session) {
        send_key = sender_key(me, session);
        send_key_id = me;
        send_key_session = session;
        send_counter = 0;
    }
    Writer w(relay_proto::SEALED);
    w.u64(me).u32(session).u64(++send_counter);
    std::vector<char> pkt = w.data();
    const size_t aad_len = pkt.size();

    std::vector<unsigned char> plain(1 + len);
    plain[0] = (unsigned char)type;
    if (len) memcpy(plain.data() + 1, data, len);
    pkt.resize(aad_len + plain.size() + 16);

    unsigned char nonce[12];
    make_nonce(nonce, send_counter);
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    mbedtls_chachapoly_setkey(&ctx, (const unsigned char *)send_key.data());
    mbedtls_chachapoly_encrypt_and_tag(&ctx, plain.size(), nonce, (const unsigned char *)pkt.data(), aad_len,
        plain.data(), (unsigned char *)pkt.data() + aad_len, (unsigned char *)pkt.data() + aad_len + plain.size());
    mbedtls_chachapoly_free(&ctx);
    return pkt;
}

// r is behind the source id; plain gets inner type + payload
bool Relay_Client::open_sealed(Peer &peer, Reader &r, std::string &plain)
{
    if (master_key.empty()) return false;
    const char *aad = r.rest() - (relay_proto::HEADER_SIZE + 8);
    const uint32_t peer_session = r.u32();
    const uint64_t counter = r.u64();
    if (!r.good() || peer_session != peer.entry.session || !counter || r.rest_size() < 1 + 16) return false;

    if (peer.recv_key.empty() || peer.recv_key_session != peer_session) {
        peer.recv_key = sender_key(peer.entry.primary_id, peer_session);
        peer.recv_key_session = peer_session;
        peer.replay_top = 0;
        peer.replay_mask = 0;
    }
    // replay window of 64 packets, KCP retransmits get new counters so only real duplicates are dropped
    const uint64_t behind = peer.replay_top >= counter ? peer.replay_top - counter : 0;
    if (counter <= peer.replay_top && (behind >= 64 || (peer.replay_mask >> behind) & 1)) return false;

    const size_t len = r.rest_size() - 16;
    plain.resize(len);
    unsigned char nonce[12];
    make_nonce(nonce, counter);
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    mbedtls_chachapoly_setkey(&ctx, (const unsigned char *)peer.recv_key.data());
    const int res = mbedtls_chachapoly_auth_decrypt(&ctx, len, nonce, (const unsigned char *)aad, relay_proto::HEADER_SIZE + 8 + 4 + 8,
        (const unsigned char *)r.rest() + len, (const unsigned char *)r.rest(), (unsigned char *)&plain[0]);
    mbedtls_chachapoly_free(&ctx);
    if (res != 0) return false; // wrong key or changed on the way

    if (counter > peer.replay_top) {
        const uint64_t shift = counter - peer.replay_top;
        peer.replay_mask = (shift >= 64 ? 0 : peer.replay_mask << shift) | 1;
        peer.replay_top = counter;
    } else {
        peer.replay_mask |= 1ull << behind;
    }
    return true;
}

void Relay_Client::send_to_peer(Peer &peer, const std::vector<char> &pkt)
{
    if (peer.direct_ok) {
        send_fn(peer.direct_ep, pkt.data(), pkt.size());
    } else if (registered) {
        Writer r(relay_proto::RELAY);
        r.u64(peer.entry.primary_id).bytes(pkt.data(), pkt.size());
        send_fn(server, r.data().data(), r.data().size());
    }
}

Relay_Client::Relay_Client(const Endpoint &server, const std::string &room, const std::string &password, const std::string &room_key,
    uint32_t appid, Send_Fn send_fn)
    : send_fn(std::move(send_fn)), server(server), room(room), password(password), room_key(room_key), appid(appid)
{
    derive_master_key();
    std::random_device rd{};
    do {
        session = rd();
    } while (!session);
    auth_token = ((uint64_t)rd() << 32) | rd();

    start_time = clock_type::now();
    const char *force = std::getenv("GBE_RELAY_FORCE_RELAY");
    force_relay = force && force[0] == '1';
    PRINT_DEBUG("relay client for %s, room '%s', session %u, force relay %i, encrypted %i", ep_str(server).c_str(), room.c_str(), session,
        (int)force_relay, (int)encrypted());
}

Relay_Client::~Relay_Client()
{
    for (auto &kv : peers) release_kcp(*kv.second);
}

uint32_t Relay_Client::now_ms() const
{
    return (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(clock_type::now() - start_time).count();
}

void Relay_Client::set_ids(const std::vector<uint64_t> &ids)
{
    bool changed = this->ids != ids;
    this->ids = ids;
    if (changed && server.valid()) send_register();
}

void Relay_Client::set_local_endpoint(const Endpoint &ep)
{
    local_ep = ep;
}

void Relay_Client::set_appid(uint32_t appid)
{
    if (this->appid == appid) return;
    this->appid = appid;
    derive_master_key(); // the key belongs to the game too
    // a different appid means a different group, start over
    for (auto &kv : peers) release_kcp(*kv.second);
    peers.clear();
    if (server.valid()) send_register();
}

void Relay_Client::set_server(const Endpoint &ep)
{
    server = ep;
    if (server.valid()) send_register();
}

Relay_Client::clock_type::duration Relay_Client::registration_lost_for() const
{
    if (registered) return clock_type::duration::zero();
    auto since = last_register_ok == clock_type::time_point{} ? start_time : last_register_ok;
    return clock_type::now() - since;
}

void Relay_Client::reset_session(const char *reason)
{
    std::random_device rd{};
    uint32_t old = session;
    do {
        session = rd();
    } while (!session || session == old);
    PRINT_DEBUG("[X] resetting relay session (%s), new session %u", reason, session);

    // the relay pushes our new session to the others, they restart their side when they see it
    for (auto &kv : peers) {
        kv.second->direct_ok = false;
        kv.second->punch_burst_start = clock_type::now();
        create_kcp(*kv.second);
    }
    send_register();
}

Relay_Client::Peer *Relay_Client::find_peer(uint64_t any_id)
{
    auto it = peers.find(any_id);
    if (it != peers.end()) return it->second.get();

    for (auto &kv : peers) {
        for (auto id : kv.second->entry.ids) {
            if (id == any_id) return kv.second.get();
        }
    }

    return nullptr;
}

int Relay_Client::kcp_output(const char *buf, int len, IKCPCB *kcp, void *user)
{
    Peer *peer = (Peer *)user;
    Relay_Client *self = peer->owner;
    self->send_to_peer(*peer, self->data_packet(relay_proto::KCP, buf, (size_t)len));
    return 0;
}

void Relay_Client::create_kcp(Peer &peer)
{
    release_kcp(peer);
    peer.stream_in.clear();
    peer.received_data = false;
    peer.kcp = ikcp_create(make_conv(session, peer.entry.session), &peer);
    if (!peer.kcp) {
        PRINT_DEBUG("[X] ikcp_create failed for peer %llu", (unsigned long long)peer.entry.primary_id);
        return;
    }
    ikcp_setoutput(peer.kcp, &Relay_Client::kcp_output);
    ikcp_nodelay(peer.kcp, 1, 10, 2, 1); // fast mode, like the KCP readme recommends for games
    ikcp_wndsize(peer.kcp, 256, 256);
    if (ikcp_setmtu(peer.kcp, KCP_SEGMENT_MTU) != 0) {
        PRINT_DEBUG("[X] ikcp_setmtu failed for peer %llu", (unsigned long long)peer.entry.primary_id);
        release_kcp(peer);
        return;
    }
    peer.kcp->stream = 1; // emulator messages can be bigger than KCP's message mode allows

    // empty frame = hello / keepalive, lets the other side know we're reachable
    send_kcp_frame(peer, nullptr, 0);
    peer.last_keepalive_tx = clock_type::now();
}

void Relay_Client::release_kcp(Peer &peer)
{
    if (peer.kcp) {
        ikcp_release(peer.kcp);
        peer.kcp = nullptr;
    }
}

bool Relay_Client::send_kcp_frame(Peer &peer, const char *data, size_t len)
{
    if (!peer.kcp || len > MAX_FRAME_SIZE) return false;

    std::vector<char> frame(sizeof(uint32_t) + len);
    uint32_t size = (uint32_t)len;
    memcpy(frame.data(), &size, sizeof(size));
    if (len) memcpy(frame.data() + sizeof(size), data, len);

    // ikcp_send() refuses anything that needs IKCP_WND_RCV (128) segments or more, even in stream mode
    const size_t chunk = (size_t)peer.kcp->mss * 64;
    for (size_t pos = 0; pos < frame.size(); pos += chunk) {
        size_t n = frame.size() - pos < chunk ? frame.size() - pos : chunk;
        if (ikcp_send(peer.kcp, frame.data() + pos, (int)n) < 0) {
            // part of the frame is queued already, the stream framing is broken from here on
            if (pos) reset_session("partial KCP frame");
            return false;
        }
    }
    ikcp_flush(peer.kcp);
    return true;
}

void Relay_Client::read_kcp(Peer &peer)
{
    if (!peer.kcp) return;

    char buf[16 * 1024];
    int n;
    while ((n = ikcp_recv(peer.kcp, buf, sizeof(buf))) > 0) {
        peer.stream_in.insert(peer.stream_in.end(), buf, buf + n);
    }

    size_t pos = 0;
    while (peer.stream_in.size() - pos >= sizeof(uint32_t)) {
        uint32_t size = 0;
        memcpy(&size, peer.stream_in.data() + pos, sizeof(size));
        if (size > MAX_FRAME_SIZE) {
            PRINT_DEBUG("[X] bad frame size %u from peer %llu", size, (unsigned long long)peer.entry.primary_id);
            // a one-sided KCP reset would leave the other side with old sequence numbers
            reset_session("bad frame size");
            return;
        }
        if (peer.stream_in.size() - pos - sizeof(uint32_t) < size) break;

        if (size) {
            Message msg{};
            msg.peer_id = peer.entry.primary_id;
            msg.data.assign(peer.stream_in.data() + pos + sizeof(uint32_t), size);
            msg.reliable = true;
            received.push_back(std::move(msg));
        }
        pos += sizeof(uint32_t) + size;
    }

    if (pos) peer.stream_in.erase(peer.stream_in.begin(), peer.stream_in.begin() + pos);
    // give back the memory of a big message
    if (peer.stream_in.empty() && peer.stream_in.capacity() > 1024 * 1024) std::vector<char>().swap(peer.stream_in);
}

void Relay_Client::send_register()
{
    if (!server.valid() || ids.empty()) return;

    Writer w(relay_proto::REGISTER);
    w.u64(ids[0]).u32(session).u32(appid).endpoint(local_ep);
    size_t count = ids.size() > relay_proto::MAX_IDS_PER_PEER ? relay_proto::MAX_IDS_PER_PEER : ids.size();
    w.u8((uint8_t)count);
    for (size_t i = 0; i < count; ++i) w.u64(ids[i]);
    w.str(room);
    // the password itself never leaves the PC, a relay without a password ignores the proof
    const std::string proof = password.empty() ? std::string(relay_proto::PROOF_SIZE, '\0')
                                               : relay_proto::register_proof(password, cookie, ids[0], session, appid, room);
    w.bytes(proof.data(), proof.size()).u64(cookie).u64(auth_token);

    send_fn(server, w.data().data(), w.data().size());
    last_register_tx = clock_type::now();
}

void Relay_Client::send_punch(Peer &peer, relay_proto::Type type, const Endpoint &to)
{
    if (!to.valid() || ids.empty()) return;

    // with a key the punch is sealed like the data, so nobody without it can point our direct traffic elsewhere
    if (encrypted()) {
        const auto pkt = data_packet(type, nullptr, 0);
        send_fn(to, pkt.data(), pkt.size());
        return;
    }
    Writer w(type);
    w.u64(ids[0]).u32(session);
    send_fn(to, w.data().data(), w.data().size());
}

void Relay_Client::mark_direct(Peer &peer, const Endpoint &from)
{
    if (force_relay) return;

    if (!peer.direct_ok || peer.direct_ep != from) {
        PRINT_DEBUG("direct connection to peer %llu via %s", (unsigned long long)peer.entry.primary_id, ep_str(from).c_str());
    }

    peer.direct_ok = true;
    peer.direct_ep = from;
    peer.last_direct_rx = clock_type::now();
}

void Relay_Client::handle_peers(Reader &r)
{
    uint8_t count = r.u8();
    auto now = clock_type::now();

    for (uint8_t i = 0; i < count && r.good(); ++i) {
        relay_proto::Peer_Entry entry = relay_proto::read_peer(r);
        if (!r.good()) break;
        if (!entry.primary_id || (!ids.empty() && entry.primary_id == ids[0])) continue;

        auto &slot = peers[entry.primary_id];
        bool restart = false;
        if (!slot) {
            slot = std::make_unique<Peer>();
            slot->owner = this;
            restart = true;
            PRINT_DEBUG("new peer %llu, public %s, local %s", (unsigned long long)entry.primary_id,
                ep_str(entry.public_ep).c_str(), ep_str(entry.local_ep).c_str());
        } else if (slot->entry.session != entry.session) {
            restart = true;
            PRINT_DEBUG("peer %llu restarted (new session)", (unsigned long long)entry.primary_id);
        } else if (slot->entry.public_ep != entry.public_ep) {
            // NAT mapping changed, punch again
            slot->direct_ok = false;
            slot->punch_burst_start = now;
        }

        Peer &peer = *slot;
        peer.entry = entry;
        peer.last_listed = now;
        if (restart) {
            peer.direct_ok = false;
            peer.punch_burst_start = now;
            create_kcp(peer);
        }
    }
}

void Relay_Client::handle_peer_packet(const char *data, size_t len, const Endpoint &from, bool via_relay, uint64_t relay_src)
{
    Reader r(data, len);
    if (!r.good()) return;

    relay_proto::Type type = r.type();
    uint64_t src = r.u64();
    if (!r.good() || !src) return;
    if (via_relay && src != relay_src) return; // the relay vouches for relay_src only

    Peer *peer = find_peer(src);
    if (!peer) return; // only talk to peers the relay told us about

    switch (type) {
    // only a PUNCH/PUNCH_ACK with the peer's session can set the direct address,
    // other direct packets only count when they come from the address we already use
    case relay_proto::PUNCH:
    case relay_proto::PUNCH_ACK: {
        uint32_t peer_session = r.u32();
        if (encrypted() || via_relay || !r.good() || peer_session != peer->entry.session) return;
        handle_punch(*peer, type, from);
        break;
    }

    case relay_proto::KCP:
    case relay_proto::UNRELIABLE:
        // with a key only sealed data counts, so nobody without it can inject anything
        if (master_key.empty()) handle_peer_data(*peer, type, r.rest(), r.rest_size(), from, via_relay);
        break;

    case relay_proto::SEALED: {
        std::string plain{};
        if (!open_sealed(*peer, r, plain)) return;
        const relay_proto::Type inner = (relay_proto::Type)(uint8_t)plain[0];
        if (inner == relay_proto::KCP || inner == relay_proto::UNRELIABLE) handle_peer_data(*peer, inner, plain.data() + 1, plain.size() - 1, from, via_relay);
        // open_sealed() checked the session, and the replay window stops a recorded punch sent from another address
        else if ((inner == relay_proto::PUNCH || inner == relay_proto::PUNCH_ACK) && !via_relay) handle_punch(*peer, inner, from);
        break;
    }

    default:
        break;
    }
}

// only a punch with the peer's session (sealed when there is a key) can set the direct address
void Relay_Client::handle_punch(Peer &peer, relay_proto::Type type, const Endpoint &from)
{
    mark_direct(peer, from);
    peer.last_rx = clock_type::now();
    if (type == relay_proto::PUNCH) send_punch(peer, relay_proto::PUNCH_ACK, from);
}

void Relay_Client::handle_peer_data(Peer &peer, relay_proto::Type type, const char *data, size_t len, const Endpoint &from, bool via_relay)
{
    if (type == relay_proto::KCP) {
        if (!peer.kcp) return;
        // ikcp_input() checks the conversation id, which is derived from both sessions
        if (ikcp_input(peer.kcp, data, (long)len) == 0) {
            if (!via_relay && peer.direct_ok && from == peer.direct_ep) peer.last_direct_rx = clock_type::now();
            peer.received_data = true;
            peer.last_rx = clock_type::now();
            read_kcp(peer);
        }
        return;
    }

    if (!via_relay && !(peer.direct_ok && from == peer.direct_ep)) return;
    if (!via_relay) peer.last_direct_rx = clock_type::now();
    peer.received_data = true;
    peer.last_rx = clock_type::now();
    Message msg{};
    msg.peer_id = peer.entry.primary_id;
    msg.data.assign(data, len);
    msg.reliable = false;
    received.push_back(std::move(msg));
}

bool Relay_Client::handle_packet(const char *data, size_t len, const Endpoint &from)
{
    if (!relay_proto::is_relay_packet(data, len)) return false;

    Reader r(data, len);
    if (!r.good()) return true;

    bool from_server = from == server;
    switch (r.type()) {
    case relay_proto::REGISTER_OK:
        if (!from_server) break;
        public_ep = r.endpoint();
        if (!registered) PRINT_DEBUG("registered at relay, public address %s", ep_str(public_ep).c_str());
        registered = true;
        denied_logged = false;
        last_register_ok = clock_type::now();
        break;

    case relay_proto::REGISTER_DENIED:
        if (!from_server) break;
        denied_reason = r.str();
        if (!denied_logged) {
            PRINT_DEBUG("[X] relay denied registration: %s", denied_reason.c_str());
            denied_logged = true;
        }
        registered = false;
        break;

    case relay_proto::CHALLENGE: {
        if (!from_server) break;
        uint64_t c = r.u64();
        if (!r.good() || !c || c == cookie) break; // the same cookie again would only loop
        cookie = c;
        send_register();
        break;
    }

    case relay_proto::PEERS:
        if (from_server) handle_peers(r);
        break;

    case relay_proto::RELAY: {
        if (!from_server) break;
        uint64_t src = r.u64();
        if (r.good()) handle_peer_packet(r.rest(), r.rest_size(), from, true, src);
        break;
    }

    default:
        handle_peer_packet(data, len, from, false, 0);
        break;
    }

    return true;
}

void Relay_Client::update_peer(Peer &peer, clock_type::time_point now)
{
    if (peer.direct_ok && now - peer.last_direct_rx > DIRECT_TIMEOUT) {
        PRINT_DEBUG("direct connection to peer %llu lost, using relay", (unsigned long long)peer.entry.primary_id);
        peer.direct_ok = false;
        peer.punch_burst_start = now;
    }

    if (peer.direct_ok) {
        if (now - peer.last_punch_tx > DIRECT_KEEPALIVE_INTERVAL) {
            send_punch(peer, relay_proto::PUNCH, peer.direct_ep);
            peer.last_punch_tx = now;
        }
    } else if (!force_relay) {
        if (now - peer.punch_burst_start > PUNCH_RETRY_INTERVAL) peer.punch_burst_start = now;
        if (now - peer.punch_burst_start < PUNCH_BURST_DURATION && now - peer.last_punch_tx > PUNCH_INTERVAL) {
            send_punch(peer, relay_proto::PUNCH, peer.entry.public_ep);
            if (peer.entry.local_ep.valid() && peer.entry.local_ep != peer.entry.public_ep) {
                send_punch(peer, relay_proto::PUNCH, peer.entry.local_ep);
            }
            peer.last_punch_tx = now;
        }
    }

    if (peer.kcp) {
        if (now - peer.last_keepalive_tx > KCP_KEEPALIVE_INTERVAL) {
            send_kcp_frame(peer, nullptr, 0);
            peer.last_keepalive_tx = now;
        }
        ikcp_update(peer.kcp, now_ms());
        read_kcp(peer);
    }
}

void Relay_Client::update()
{
    auto now = clock_type::now();

    if (registered && now - last_register_ok > REGISTER_TIMEOUT) {
        PRINT_DEBUG("[X] lost connection to relay");
        registered = false;
    }

    auto register_interval = denied_logged ? std::chrono::duration_cast<clock_type::duration>(DENIED_RETRY_INTERVAL)
                                           : std::chrono::duration_cast<clock_type::duration>(REGISTER_INTERVAL);
    if (now - last_register_tx > register_interval) send_register();

    for (auto it = peers.begin(); it != peers.end();) {
        Peer &peer = *it->second;
        if (now - peer.last_listed > PEER_TIMEOUT && !peer.direct_ok) {
            PRINT_DEBUG("peer %llu gone", (unsigned long long)peer.entry.primary_id);
            release_kcp(peer);
            it = peers.erase(it);
            continue;
        }

        update_peer(peer, now);
        ++it;
    }
}

bool Relay_Client::can_send(uint64_t dest_id)
{
    Peer *peer = find_peer(dest_id);
    return peer && peer->kcp && (peer->direct_ok || registered);
}

bool Relay_Client::is_direct(uint64_t dest_id)
{
    Peer *peer = find_peer(dest_id);
    return peer && peer->direct_ok;
}

bool Relay_Client::is_idle(uint64_t dest_id)
{
    Peer *peer = find_peer(dest_id);
    return !peer || !peer->kcp || ikcp_waitsnd(peer->kcp) == 0;
}

bool Relay_Client::send(uint64_t dest_id, const char *data, size_t len, bool reliable)
{
    Peer *peer = find_peer(dest_id);
    if (!peer || !peer->kcp || ids.empty()) return false;
    if (!peer->direct_ok && !registered) return false;

    if (!reliable && len <= relay_proto::MAX_UNRELIABLE_PAYLOAD) {
        send_to_peer(*peer, data_packet(relay_proto::UNRELIABLE, data, len));
        return true;
    }

    // reject the whole message instead of letting the queue grow while the peer doesn't ack
    uint32_t segments = (uint32_t)((sizeof(uint32_t) + len) / peer->kcp->mss + 1);
    if ((uint32_t)ikcp_waitsnd(peer->kcp) + segments > MAX_WAITSND_SEGMENTS) {
        PRINT_DEBUG("[X] send queue to peer %llu full, dropping %zu bytes", (unsigned long long)peer->entry.primary_id, len);
        return false;
    }

    return send_kcp_frame(*peer, data, len);
}

std::vector<Relay_Client::Peer_Info> Relay_Client::get_peers() const
{
    std::vector<Peer_Info> out{};
    out.reserve(peers.size());
    auto now = clock_type::now();
    for (auto &kv : peers) {
        const Peer &peer = *kv.second;
        Peer_Info info{};
        info.primary_id = peer.entry.primary_id;
        info.ids = peer.entry.ids;
        if (std::find(info.ids.begin(), info.ids.end(), info.primary_id) == info.ids.end()) {
            info.ids.insert(info.ids.begin(), info.primary_id);
        }
        info.public_ep = peer.entry.public_ep;
        info.alive = peer.received_data && now - peer.last_rx < PEER_ALIVE_TIMEOUT;
        info.since_rx = now - peer.last_rx;
        info.direct = peer.direct_ok;
        out.push_back(std::move(info));
    }
    return out;
}

std::string Relay_Client::status(bool &ok) const
{
    ok = registered;
    if (!server.valid()) return "server address not resolved";
    if (denied_logged) return "rejected: " + (denied_reason.empty() ? std::string("unknown reason") : denied_reason);
    if (!registered) return "connecting...";

    size_t direct = 0;
    for (auto &kv : peers) direct += kv.second->direct_ok ? 1 : 0;
    char buf[192];
    snprintf(buf, sizeof(buf), "connected (room '%s'), public address %s, %zu other player(s), %zu via P2P, %s",
        room.c_str(), ep_str(public_ep).c_str(), peers.size(), direct, encrypted() ? "end-to-end encrypted" : "not encrypted");
    return buf;
}

std::vector<Relay_Client::Message> Relay_Client::take_messages()
{
    std::vector<Message> out{};
    out.swap(received);
    return out;
}
