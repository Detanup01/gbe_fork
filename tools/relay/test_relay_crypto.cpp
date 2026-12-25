// standalone self-check for the end-to-end encryption of dll/relay_client.cpp, not part of the normal build, needs no network
// build like tools\settings_schema\test_workshop_mods.cpp (same flags), sources:
//   tools\relay\test_relay_crypto.cpp dll\relay_client.cpp libs\kcp\ikcp.c, libs: mbedcrypto.lib
// run: test_relay_crypto.exe
#include "dll/relay_client.h"
#include <algorithm>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <thread>

using relay_proto::Endpoint;

#define CHECK(x) do { if (!(x)) { std::cerr << "FAIL line " << __LINE__ << ": " #x "\n"; std::exit(1); } } while (0)

static std::string hex(const std::string &s)
{
    static const char d[] = "0123456789abcdef";
    std::string out{};
    for (unsigned char c : s) {
        out += d[c >> 4];
        out += d[c & 15];
    }
    return out;
}

static Endpoint ep(uint32_t ip, uint16_t port)
{
    Endpoint e{};
    e.ip = ip;
    e.port = port;
    return e;
}

static const Endpoint SERVER = ep(0x01010101, 27999);
static const std::string SECRET = "SECRET-PAYLOAD-0123456789";

// two (or three) clients, a relay that forwards RELAY packets and a wire that sees everything
struct World {
    struct Packet { Endpoint from, to; std::vector<char> data; };
    std::deque<Packet> wire{};
    std::vector<Packet> seen{};
    std::map<uint64_t, Endpoint> where{}; // primary id -> address
    std::map<Endpoint, Relay_Client *> clients{};
    std::function<bool(Packet &)> filter{}; // false = lost

    Relay_Client::Send_Fn sender(Endpoint self)
    {
        return [this, self](const Endpoint &to, const char *data, size_t len) { wire.push_back({ self, to, std::vector<char>(data, data + len) }); };
    }

    void pump()
    {
        while (wire.size()) {
            Packet p = std::move(wire.front());
            wire.pop_front();
            seen.push_back(p);
            if (filter && !filter(p)) continue;
            if (p.to == SERVER) {
                relay_proto::Reader r(p.data.data(), p.data.size());
                if (!r.good() || r.type() != relay_proto::RELAY) continue; // registrations are answered by join()
                uint64_t dest = r.u64();
                uint64_t src = 0;
                for (auto &w : where) if (w.second == p.from) src = w.first;
                if (!where.count(dest) || !src) continue;
                relay_proto::Writer w(relay_proto::RELAY);
                w.u64(src).bytes(r.rest(), r.rest_size());
                wire.push_back({ SERVER, where[dest], w.data() });
            } else if (clients.count(p.to)) {
                clients[p.to]->handle_packet(p.data.data(), p.data.size(), p.from);
            }
        }
    }

    void run(int ms)
    {
        for (int i = 0; i < ms / 5; ++i) {
            for (auto &c : clients) c.second->update();
            pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    // what the relay would do: confirm the registration and list the others
    void join(std::vector<std::pair<uint64_t, Relay_Client *>> members, std::map<uint64_t, uint32_t> sessions)
    {
        for (auto &m : members) {
            relay_proto::Writer ok(relay_proto::REGISTER_OK);
            ok.endpoint(where[m.first]);
            m.second->handle_packet(ok.data().data(), ok.data().size(), SERVER);
            relay_proto::Writer peers(relay_proto::PEERS);
            peers.u8((uint8_t)(members.size() - 1));
            for (auto &o : members) {
                if (o.first == m.first) continue;
                relay_proto::Peer_Entry e{};
                e.primary_id = o.first;
                e.session = sessions[o.first];
                e.public_ep = e.local_ep = where[o.first];
                e.ids = { o.first };
                relay_proto::write_peer(peers, e);
            }
            m.second->handle_packet(peers.data().data(), peers.data().size(), SERVER);
        }
    }

    bool wire_contains(const std::string &needle) const
    {
        for (const auto &p : seen) {
            if (std::search(p.data.begin(), p.data.end(), needle.begin(), needle.end()) != p.data.end()) return true;
        }
        return false;
    }
};

// the session is random, read it from the client's first REGISTER
static uint32_t session_of(World &w, Endpoint who)
{
    for (auto &p : w.wire) {
        relay_proto::Reader r(p.data.data(), p.data.size());
        if (p.from == who && r.good() && r.type() == relay_proto::REGISTER) {
            r.u64();
            return r.u32();
        }
    }
    return 0;
}

struct Pair {
    World w{};
    Endpoint ea = ep(0x0A000001, 1000), eb = ep(0x0A000002, 2000);
    std::unique_ptr<Relay_Client> a{}, b{};
    uint32_t sa = 0, sb = 0;

    Pair(const std::string &key_a, const std::string &key_b, const std::string &password = "")
    {
        a = std::make_unique<Relay_Client>(Endpoint{}, "room", password, key_a, 10, w.sender(ea));
        b = std::make_unique<Relay_Client>(Endpoint{}, "room", password, key_b, 10, w.sender(eb));
        w.clients = { { ea, a.get() }, { eb, b.get() } };
        w.where = { { 1, ea }, { 2, eb } };
        a->set_ids({ 1 });
        b->set_ids({ 2 });
        a->set_server(SERVER);
        b->set_server(SERVER);
        sa = session_of(w, ea);
        sb = session_of(w, eb);
        CHECK(sa && sb);
        w.wire.clear();
        w.join({ { 1, a.get() }, { 2, b.get() } }, { { 1, sa }, { 2, sb } });
    }

    std::vector<Relay_Client::Message> to_b(const std::string &data, bool reliable, int ms = 300)
    {
        a->send(2, data.data(), data.size(), reliable);
        w.run(ms);
        return b->take_messages();
    }
};

static void test_primitives()
{
    CHECK(hex(relay_proto::Sha256().update("abc", 3).digest()) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    std::string million(1000000, 'a');
    CHECK(hex(relay_proto::Sha256().update(million.data(), million.size()).digest()) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    // RFC 4231 test cases 2 and 6 (key longer than a block)
    CHECK(hex(relay_proto::hmac_sha256("Jefe", "what do ya want for nothing?")) == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    CHECK(hex(relay_proto::hmac_sha256(std::string(131, '\xaa'), "Test Using Larger Than Block-Size Key - Hash Key First")) ==
        "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");

    auto p = relay_proto::register_proof("pw", 5, 1, 2, 10, "room");
    CHECK(p.size() == relay_proto::PROOF_SIZE && relay_proto::same_secret(p, relay_proto::register_proof("pw", 5, 1, 2, 10, "room")));
    CHECK(!relay_proto::same_secret(p, relay_proto::register_proof("pw", 6, 1, 2, 10, "room"))); // other cookie
    CHECK(!relay_proto::same_secret(p, relay_proto::register_proof("pX", 5, 1, 2, 10, "room")));
}

static void test_register()
{
    World w{};
    Relay_Client c(Endpoint{}, "room", "my password", "", 10, w.sender(ep(0x0A000001, 1000)));
    c.set_ids({ 1 });
    c.set_server(SERVER);
    CHECK(w.wire.size() == 1 && !w.wire_contains("my password"));
    w.pump();
    CHECK(!w.wire_contains("my password"));
}

static void test_encrypted(bool force_relay)
{
#ifdef _WIN32
    _putenv_s("GBE_RELAY_FORCE_RELAY", force_relay ? "1" : "0");
#else
    setenv("GBE_RELAY_FORCE_RELAY", force_relay ? "1" : "0", 1);
#endif
    Pair p("room key", "room key");
    CHECK(p.a->encrypted() && p.b->encrypted());
    p.w.run(300);
    CHECK(p.a->is_direct(2) == !force_relay);

    std::string big = SECRET;
    while (big.size() < 300000) big += big;
    auto got = p.to_b(big, true, 1500);
    CHECK(got.size() == 1 && got[0].data == big && got[0].reliable);
    got = p.to_b(SECRET, false);
    CHECK(got.size() == 1 && got[0].data == SECRET && !got[0].reliable);
    CHECK(!p.w.wire_contains(SECRET) && !p.w.wire_contains("room key"));

    // a replayed packet is not delivered again
    std::vector<char> last{};
    for (auto &pk : p.w.seen) {
        if (pk.to == p.eb) last = pk.data;
    }
    CHECK(last.size());
    p.b->handle_packet(last.data(), last.size(), force_relay ? SERVER : p.ea);
    CHECK(p.b->take_messages().empty());

    // a changed byte (ciphertext or header) drops the packet
    for (size_t at : { (size_t)20, (size_t)40 }) {
        p.w.filter = [at, eb = p.eb](World::Packet &pk) {
            if (pk.to != eb) return true; // a relayed packet passes the wire twice
            relay_proto::Reader r(pk.data.data(), pk.data.size());
            const size_t base = r.good() && r.type() == relay_proto::RELAY ? 13 : 0;
            if (pk.data.size() > base + at) pk.data[base + at] ^= 1;
            return true;
        };
        CHECK(p.to_b(SECRET, false).empty());
    }
    p.w.filter = {};
    CHECK(p.to_b("still works", false).size() == 1);

    // someone who knows ids and sessions (the relay, or anyone on the way) tries to take over the direct path:
    // a plain punch, and a recorded sealed punch of b sent again from another address
    const Endpoint evil = ep(0x0B000001, 666);
    relay_proto::Writer forged(relay_proto::PUNCH);
    forged.u64(2).u32(p.sb);
    std::vector<char> recorded{};
    for (auto &pk : p.w.seen) {
        relay_proto::Reader r(pk.data.data(), pk.data.size());
        if (pk.from == p.eb && pk.to == p.ea && r.good() && r.type() == relay_proto::SEALED && pk.data.size() == 5 + 8 + 4 + 8 + 1 + 16) recorded = pk.data;
    }
    CHECK(force_relay || recorded.size()); // no direct punches when forced through the relay
    p.a->handle_packet(forged.data().data(), forged.data().size(), evil);
    if (recorded.size()) p.a->handle_packet(recorded.data(), recorded.size(), evil);
    p.w.pump();
    for (auto &pk : p.w.wire) CHECK(pk.to != evil);
    auto msgs = p.to_b(SECRET, false);
    CHECK(msgs.size() == 1);
    for (auto &pk : p.w.seen) CHECK(pk.to != evil); // nothing was sent to the attacker
}

// without a key a forged punch does redirect, that is what the sealed punches prevent
static void test_plain_punch_is_open()
{
    _putenv_s("GBE_RELAY_FORCE_RELAY", "0");
    Pair p("", "");
    p.w.run(300);
    const Endpoint evil = ep(0x0B000001, 666);
    relay_proto::Writer forged(relay_proto::PUNCH);
    forged.u64(2).u32(p.sb);
    p.a->handle_packet(forged.data().data(), forged.data().size(), evil);
    p.w.pump();
    CHECK(p.to_b(SECRET, false).empty());
}

static void test_mismatch()
{
    _putenv_s("GBE_RELAY_FORCE_RELAY", "0");
    // other key: nothing gets through, in either direction
    Pair wrong("room key", "other key");
    wrong.w.run(300);
    CHECK(wrong.to_b(SECRET, true).empty() && wrong.to_b(SECRET, false).empty());

    // without a key it is plain, as before, and a keyed client ignores plain data
    Pair plain("", "");
    CHECK(!plain.a->encrypted());
    plain.w.run(300);
    CHECK(plain.to_b(SECRET, false).size() == 1 && plain.w.wire_contains(SECRET));
    Pair half("", "room key");
    half.w.run(300);
    CHECK(half.to_b(SECRET, false).empty() && half.to_b(SECRET, true).empty());

    // the password is the key when there is no room key
    Pair by_password("", "", "pw");
    CHECK(by_password.a->encrypted());
    by_password.w.run(300);
    CHECK(by_password.to_b(SECRET, true).size() == 1 && !by_password.w.wire_contains(SECRET));
}

int main()
{
    test_primitives();
    test_register();
    test_encrypted(false);
    test_encrypted(true);
    test_mismatch();
    test_plain_punch_is_open();
    std::cout << "OK\n";
    return 0;
}
