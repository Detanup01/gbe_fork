// GBE relay server
// - clients (the emulator) register with steam ids, appid, room and an optional password
// - the relay tells every client its public address and the other clients in the same group (appid + room)
// - the clients use that to hole punch to each other, and send through the relay (RELAY packets) until that works
//
// Built to run as a public service for many groups:
// - groups and ids are indexed, relaying a packet and building a peer list don't scan all clients
// - a registration needs a cookie (CHALLENGE) bound to the source address, so spoofed sources can't register
//   or make the relay send peer lists to someone else
// - an id can only be taken over from another address with the same (secret) auth token
// - limits for clients in total / per IP / per group, relay bandwidth per client and in total,
//   and registrations per IP
// - the password is never sent, clients prove that they know it (register_proof)
// The traffic between the players is end-to-end encrypted when they share a key (relay_room_key, or relay_password),
// the relay only forwards it. Without a key it is plain, then the relay and the network can see it.
//
// usage: gbe_relay [options], see print_help()

#include "dll/relay_protocol.h"

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iterator>
#include <random>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
    #define WIN32_LEAN_AND_MEAN
    #include <winsock2.h>
    #include <ws2tcpip.h>
    typedef SOCKET sock_t;
    typedef int socklen_t;
    #define INVALID_SOCK INVALID_SOCKET
    #define close_socket closesocket
#else
    #include <arpa/inet.h>
    #include <fcntl.h>
    #include <netinet/in.h>
    #include <sys/select.h>
    #include <sys/socket.h>
    #include <unistd.h>
    typedef int sock_t;
    #define INVALID_SOCK (-1)
    #define close_socket close
#endif

using relay_proto::Endpoint;
using relay_proto::Peer_Entry;
using clock_type = std::chrono::steady_clock;

constexpr auto CLIENT_TIMEOUT = std::chrono::seconds(15);
constexpr auto IP_STATE_TIMEOUT = std::chrono::seconds(60);
constexpr auto STATS_INTERVAL = std::chrono::seconds(60);
constexpr uint64_t COOKIE_BUCKET_SECONDS = 30;
constexpr int MAX_PACKETS_PER_WAKEUP = 1024;

struct Ep_Hash {
    size_t operator()(const Endpoint &e) const { return std::hash<uint64_t>()(((uint64_t)e.ip << 16) | e.port); }
};

struct Config {
    uint16_t port = relay_proto::DEFAULT_RELAY_PORT;
    std::string password{};
    bool verbose = false;
    size_t max_clients = 10000;
    size_t max_clients_per_ip = 64; // CGNAT: many players can share one public IP
    size_t max_group_size = 64;     // every client connects to every other one in its group
    double client_rate = 2048.0 * 1024; // relayed bytes/s per client, 0 = unlimited
    double total_rate = 0;          // relayed bytes/s for the whole relay, 0 = unlimited
    double register_rate = 30;      // REGISTER packets/s per IP (each client registers every 3s)
};

// classic token bucket, rate/burst in units per second
struct Bucket {
    double tokens = -1;
    clock_type::time_point last{};

    bool take(double cost, double rate, double burst, clock_type::time_point now)
    {
        if (rate <= 0) return true;
        if (tokens < 0) tokens = burst;
        tokens += std::chrono::duration<double>(now - last).count() * rate;
        if (tokens > burst) tokens = burst;
        last = now;
        if (tokens < cost) return false;
        tokens -= cost;
        return true;
    }
};

struct Client {
    Peer_Entry entry{}; // public_ep = the address the packets come from
    uint32_t appid = 0;
    std::string room{};
    std::string group_key{};
    uint64_t auth_token = 0;
    clock_type::time_point last_seen{};
    Bucket relay_bucket{};
    uint64_t relayed_packets = 0;
};

struct Group {
    std::unordered_set<Endpoint, Ep_Hash> members{};
    std::unordered_map<uint64_t, Endpoint> ids{}; // every steam id of every member -> its endpoint
};

struct Ip_State {
    size_t clients = 0;
    Bucket register_bucket{};
    clock_type::time_point last_seen{};
};

struct Stats {
    uint64_t relayed_packets = 0, relayed_bytes = 0, dropped_rate = 0, dropped_total_rate = 0;
    uint64_t challenges = 0, denied = 0, registers_dropped = 0;
};

static sock_t sock = INVALID_SOCK;
static Config cfg{};
static std::unordered_map<Endpoint, Client, Ep_Hash> clients{};
static std::unordered_map<std::string, Group> groups{};
static std::unordered_map<uint32_t, Ip_State> ips{};
static Bucket total_bucket{};
static Stats stats{};
static uint64_t cookie_key[2]{};

static std::string ep_str(const Endpoint &ep)
{
    char buf[32];
    snprintf(buf, sizeof(buf), "%u.%u.%u.%u:%u",
        (ep.ip >> 24) & 0xFF, (ep.ip >> 16) & 0xFF, (ep.ip >> 8) & 0xFF, ep.ip & 0xFF, ep.port);
    return buf;
}

static void log_line(const char *fmt, ...)
{
    char timebuf[32];
    std::time_t now = std::time(nullptr);
    std::strftime(timebuf, sizeof(timebuf), "%Y-%m-%d %H:%M:%S", std::localtime(&now));
    std::printf("[%s] ", timebuf);
    va_list args;
    va_start(args, fmt);
    std::vprintf(fmt, args);
    va_end(args);
    std::printf("\n");
    std::fflush(stdout);
}

static void send_to(const Endpoint &ep, const std::vector<char> &data)
{
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(ep.ip);
    addr.sin_port = htons(ep.port);
    sendto(sock, data.data(), (int)data.size(), 0, (sockaddr *)&addr, sizeof(addr));
}

// SipHash-2-4, keyed hash for the stateless registration cookies
static uint64_t siphash(const uint64_t key[2], uint64_t m0, uint64_t m1)
{
    auto rotl = [](uint64_t x, int b) { return (x << b) | (x >> (64 - b)); };
    uint64_t v0 = 0x736f6d6570736575ULL ^ key[0], v1 = 0x646f72616e646f6dULL ^ key[1];
    uint64_t v2 = 0x6c7967656e657261ULL ^ key[0], v3 = 0x7465646279746573ULL ^ key[1];
    auto round = [&]() {
        v0 += v1; v1 = rotl(v1, 13); v1 ^= v0; v0 = rotl(v0, 32);
        v2 += v3; v3 = rotl(v3, 16); v3 ^= v2;
        v0 += v3; v3 = rotl(v3, 21); v3 ^= v0;
        v2 += v1; v1 = rotl(v1, 17); v1 ^= v2; v2 = rotl(v2, 32);
    };
    const uint64_t blocks[3] = { m0, m1, (uint64_t)16 << 56 };
    for (uint64_t m : blocks) { v3 ^= m; round(); round(); v0 ^= m; }
    v2 ^= 0xff;
    round(); round(); round(); round();
    return v0 ^ v1 ^ v2 ^ v3;
}

static uint64_t make_cookie(const Endpoint &ep, uint64_t bucket)
{
    uint64_t c = siphash(cookie_key, ((uint64_t)ep.ip << 16) | ep.port, bucket);
    return c ? c : 1;
}

static uint64_t cookie_bucket()
{
    using namespace std::chrono;
    return (uint64_t)duration_cast<seconds>(clock_type::now().time_since_epoch()).count() / COOKIE_BUCKET_SECONDS;
}

// valid for the current and the previous period (30-60s), the client registers every 3s
static bool cookie_valid(const Endpoint &ep, uint64_t cookie)
{
    uint64_t b = cookie_bucket();
    return cookie && (cookie == make_cookie(ep, b) || cookie == make_cookie(ep, b - 1));
}

static void send_denied(const Endpoint &to, const char *reason)
{
    relay_proto::Writer w(relay_proto::REGISTER_DENIED);
    w.str(reason);
    send_to(to, w.data());
    ++stats.denied;
    if (cfg.verbose) log_line("denied %s (%s)", ep_str(to).c_str(), reason);
}

static void send_peers(const Client &to)
{
    auto g = groups.find(to.group_key);
    std::vector<const Client *> others{};
    if (g != groups.end()) {
        others.reserve(g->second.members.size());
        for (auto &ep : g->second.members) {
            if (ep == to.entry.public_ep) continue;
            auto c = clients.find(ep);
            if (c != clients.end()) others.push_back(&c->second);
        }
    }

    // always send at least one (maybe empty) list, so the client knows the group is empty
    size_t idx = 0;
    do {
        size_t count = others.size() - idx;
        if (count > relay_proto::MAX_PEERS_PER_PACKET) count = relay_proto::MAX_PEERS_PER_PACKET;
        relay_proto::Writer w(relay_proto::PEERS);
        w.u8((uint8_t)count);
        for (size_t i = 0; i < count; ++i) relay_proto::write_peer(w, others[idx + i]->entry);
        send_to(to.entry.public_ep, w.data());
        idx += count;
    } while (idx < others.size());
}

static void notify_group(const std::string &key, const Endpoint &except)
{
    auto g = groups.find(key);
    if (g == groups.end()) return;
    for (auto &ep : g->second.members) {
        if (ep == except) continue;
        auto c = clients.find(ep);
        if (c != clients.end()) send_peers(c->second);
    }
}

static std::string make_group_key(uint32_t appid, const std::string &room)
{
    std::string key(sizeof(appid), '\0');
    memcpy(&key[0], &appid, sizeof(appid));
    return key + room;
}

static void unindex_ids(Group &g, const Client &c)
{
    for (auto id : c.entry.ids) {
        auto it = g.ids.find(id);
        if (it != g.ids.end() && it->second == c.entry.public_ep) g.ids.erase(it);
    }
}

// ids already owned by another member of the group are skipped
static void index_ids(Group &g, Client &c)
{
    std::vector<uint64_t> kept{};
    for (auto id : c.entry.ids) {
        auto it = g.ids.find(id);
        if (it == g.ids.end() || it->second == c.entry.public_ep) {
            g.ids[id] = c.entry.public_ep;
            kept.push_back(id);
        }
    }
    c.entry.ids = std::move(kept);
}

static void remove_client(std::unordered_map<Endpoint, Client, Ep_Hash>::iterator it, const char *why, bool notify)
{
    Client &c = it->second;
    std::string key = c.group_key;
    Endpoint ep = it->first;
    auto g = groups.find(key);
    if (g != groups.end()) {
        unindex_ids(g->second, c);
        g->second.members.erase(ep);
        if (g->second.members.empty()) groups.erase(g);
    }

    auto ip = ips.find(ep.ip);
    if (ip != ips.end() && ip->second.clients) --ip->second.clients;

    log_line("client %llu (%s) %s, relayed %llu packets",
        (unsigned long long)c.entry.primary_id, ep_str(ep).c_str(), why, (unsigned long long)c.relayed_packets);
    clients.erase(it);
    if (notify) notify_group(key, ep);
}

static void handle_register(relay_proto::Reader &r, const Endpoint &from, clock_type::time_point now)
{
    Ip_State &ip = ips[from.ip];
    ip.last_seen = now;
    if (!ip.register_bucket.take(1, cfg.register_rate, cfg.register_rate * 2, now)) {
        ++stats.registers_dropped;
        return;
    }

    Peer_Entry entry{};
    entry.primary_id = r.u64();
    entry.session = r.u32();
    uint32_t appid = r.u32();
    entry.local_ep = r.endpoint();
    uint8_t id_count = r.u8();
    for (uint8_t i = 0; i < id_count && r.good(); ++i) {
        uint64_t id = r.u64();
        if (i < relay_proto::MAX_IDS_PER_PEER) entry.ids.push_back(id);
    }
    std::string room = r.str();
    const char *proof = r.rest();
    for (size_t i = 0; i < relay_proto::PROOF_SIZE; ++i) r.u8();
    if (!r.good() || !entry.primary_id) return;
    const std::string proof_bytes(proof, relay_proto::PROOF_SIZE);

    uint64_t cookie = r.u64();
    uint64_t auth_token = r.u64();
    if (!r.good()) {
        send_denied(from, "emulator too old for this relay, please update");
        return;
    }

    // prove the source address before anything else, the answer is smaller than the request (no amplification)
    if (!cookie_valid(from, cookie)) {
        relay_proto::Writer w(relay_proto::CHALLENGE);
        w.u64(make_cookie(from, cookie_bucket()));
        send_to(from, w.data());
        ++stats.challenges;
        return;
    }

    if (!cfg.password.empty() &&
        !relay_proto::same_secret(proof_bytes, relay_proto::register_proof(cfg.password, cookie, entry.primary_id, entry.session, appid, room))) {
        send_denied(from, "wrong password");
        return;
    }

    if (std::find(entry.ids.begin(), entry.ids.end(), entry.primary_id) == entry.ids.end()) {
        entry.ids.insert(entry.ids.begin(), entry.primary_id);
        if (entry.ids.size() > relay_proto::MAX_IDS_PER_PEER) entry.ids.pop_back();
    }
    entry.public_ep = from;
    const std::string key = make_group_key(appid, room);

    // the same instance may come back from a new address (NAT mapping changed): only with its auth token
    auto g = groups.find(key);
    if (g != groups.end()) {
        auto owner = g->second.ids.find(entry.primary_id);
        if (owner != g->second.ids.end() && owner->second != from) {
            auto old = clients.find(owner->second);
            if (old != clients.end()) {
                if (old->second.auth_token != auth_token) {
                    send_denied(from, "this id is already in use");
                    return;
                }
                remove_client(old, "moved to a new address", false);
            }
        }
    }

    auto it = clients.find(from);
    bool is_new = it == clients.end() || it->second.entry.session != entry.session ||
        it->second.entry.primary_id != entry.primary_id;
    bool group_changed = it != clients.end() && it->second.group_key != key;

    if (it != clients.end() && it->second.entry.primary_id != entry.primary_id) {
        // another instance behind the same address and port, the old one is gone
        if (it->second.auth_token != auth_token) {
            send_denied(from, "this address is already registered");
            return;
        }
        remove_client(it, "replaced", true);
        it = clients.end();
    }

    if (it == clients.end() || group_changed) {
        if (it == clients.end()) {
            if (clients.size() >= cfg.max_clients) return send_denied(from, "relay is full");
            if (ip.clients >= cfg.max_clients_per_ip) return send_denied(from, "too many clients from your address");
        }
        auto ng = groups.find(key);
        if (ng != groups.end() && ng->second.members.size() >= cfg.max_group_size) return send_denied(from, "room is full");
    }

    std::string old_key{};
    if (it == clients.end()) {
        Client c{};
        c.relay_bucket = Bucket{};
        it = clients.emplace(from, std::move(c)).first;
        ++ip.clients;
    } else {
        old_key = it->second.group_key;
        auto og = groups.find(old_key);
        if (og != groups.end()) {
            unindex_ids(og->second, it->second);
            if (group_changed) {
                og->second.members.erase(from);
                if (og->second.members.empty()) groups.erase(og);
            }
        }
    }

    Client &c = it->second;
    // e.g. the emulator adds the user's steam id shortly after the first register
    bool changed = is_new || group_changed || c.entry.ids != entry.ids || c.entry.local_ep != entry.local_ep;
    c.entry = entry;
    c.appid = appid;
    c.room = room;
    c.group_key = key;
    c.auth_token = auth_token;
    c.last_seen = now;

    Group &grp = groups[key];
    grp.members.insert(from);
    index_ids(grp, c);

    if (is_new) {
        log_line("client %llu joined from %s (local %s), appid %u, room '%s', %zu in group, %zu total",
            (unsigned long long)entry.primary_id, ep_str(from).c_str(), ep_str(entry.local_ep).c_str(),
            appid, room.c_str(), grp.members.size(), clients.size());
    }

    relay_proto::Writer w(relay_proto::REGISTER_OK);
    w.endpoint(from);
    send_to(from, w.data());
    send_peers(c);

    // tell the others right away instead of on their next register
    if (changed) notify_group(key, from);
    if (group_changed) notify_group(old_key, from);
}

static void handle_relay(relay_proto::Reader &r, const Endpoint &from, clock_type::time_point now)
{
    auto src = clients.find(from);
    if (src == clients.end()) return; // only registered clients may use the relay

    uint64_t dest_id = r.u64();
    if (!r.good() || r.rest_size() == 0) return;
    Client &s = src->second;
    s.last_seen = now;

    auto g = groups.find(s.group_key);
    if (g == groups.end()) return;
    auto dest = g->second.ids.find(dest_id);
    if (dest == g->second.ids.end() || dest->second == from) return;

    double size = (double)r.rest_size();
    if (!s.relay_bucket.take(size, cfg.client_rate, cfg.client_rate * 2, now)) {
        ++stats.dropped_rate;
        return;
    }
    if (!total_bucket.take(size, cfg.total_rate, cfg.total_rate, now)) {
        ++stats.dropped_total_rate;
        return;
    }

    relay_proto::Writer w(relay_proto::RELAY);
    w.u64(s.entry.primary_id).bytes(r.rest(), r.rest_size());
    send_to(dest->second, w.data());
    ++s.relayed_packets;
    ++stats.relayed_packets;
    stats.relayed_bytes += r.rest_size();
}

static void expire(clock_type::time_point now)
{
    for (auto it = clients.begin(); it != clients.end();) {
        if (now - it->second.last_seen > CLIENT_TIMEOUT) {
            auto next = std::next(it);
            remove_client(it, "timed out", true);
            it = next;
        } else {
            ++it;
        }
    }

    for (auto it = ips.begin(); it != ips.end();) {
        if (!it->second.clients && now - it->second.last_seen > IP_STATE_TIMEOUT) it = ips.erase(it);
        else ++it;
    }
}

static void print_stats()
{
    double secs = (double)std::chrono::duration_cast<std::chrono::seconds>(STATS_INTERVAL).count();
    log_line("stats: %zu clients, %zu groups, %zu IPs | relayed %.0f pkt/s %.1f KB/s | "
        "dropped by rate limit %llu (client) %llu (total) | challenges %llu, denied %llu, registers dropped %llu",
        clients.size(), groups.size(), ips.size(), stats.relayed_packets / secs, stats.relayed_bytes / secs / 1024.0,
        (unsigned long long)stats.dropped_rate, (unsigned long long)stats.dropped_total_rate,
        (unsigned long long)stats.challenges, (unsigned long long)stats.denied, (unsigned long long)stats.registers_dropped);
    stats = Stats{};
}

static void print_help(const char *exe)
{
    std::printf(
        "usage: %s [options]\n"
        "  --port <port>              UDP port to listen on, default %u\n"
        "  --password <password>      clients must send this password (relay_password in configs.main.ini)\n"
        "  --max-clients <n>          clients in total, default %zu\n"
        "  --max-clients-per-ip <n>   clients behind one public IP, default %zu\n"
        "  --max-group-size <n>       clients per game + room, default %zu\n"
        "  --client-rate <KB/s>       relayed data per client, default %.0f, 0 = unlimited\n"
        "  --total-rate <KB/s>        relayed data in total, default 0 = unlimited\n"
        "  --register-rate <n/s>      registrations per IP and second, default %.0f\n"
        "  --verbose                  log more details\n",
        exe, (unsigned)relay_proto::DEFAULT_RELAY_PORT, cfg.max_clients, cfg.max_clients_per_ip, cfg.max_group_size,
        cfg.client_rate / 1024, cfg.register_rate);
}

static bool parse_args(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        bool has_value = i + 1 < argc;
        auto num = [&]() { return std::strtod(argv[++i], nullptr); };
        if (arg == "--port" && has_value) cfg.port = (uint16_t)num();
        else if (arg == "--password" && has_value) cfg.password = argv[++i];
        else if (arg == "--max-clients" && has_value) cfg.max_clients = (size_t)num();
        else if (arg == "--max-clients-per-ip" && has_value) cfg.max_clients_per_ip = (size_t)num();
        else if (arg == "--max-group-size" && has_value) cfg.max_group_size = (size_t)num();
        else if (arg == "--client-rate" && has_value) cfg.client_rate = num() * 1024;
        else if (arg == "--total-rate" && has_value) cfg.total_rate = num() * 1024;
        else if (arg == "--register-rate" && has_value) cfg.register_rate = num();
        else if (arg == "--verbose") cfg.verbose = true;
        else return false;
    }
    return cfg.max_clients && cfg.max_clients_per_ip && cfg.max_group_size && cfg.register_rate > 0;
}

int main(int argc, char **argv)
{
    if (!parse_args(argc, argv)) {
        print_help(argv[0]);
        return argc > 1 && (std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h") ? 0 : 1;
    }

    std::random_device rd{};
    cookie_key[0] = ((uint64_t)rd() << 32) | rd();
    cookie_key[1] = ((uint64_t)rd() << 32) | rd();

#if defined(_WIN32)
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::fprintf(stderr, "WSAStartup failed\n");
        return 1;
    }
#endif

    sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCK) {
        std::fprintf(stderr, "could not create socket\n");
        return 1;
    }

#if defined(_WIN32)
    // don't let ICMP "port unreachable" from a gone client turn into recvfrom() errors
    BOOL report_reset = FALSE;
    DWORD bytes_returned = 0;
    WSAIoctl(sock, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &report_reset, sizeof(report_reset), nullptr, 0, &bytes_returned, nullptr, nullptr);
    u_long nonblocking = 1;
    ioctlsocket(sock, FIONBIO, &nonblocking);
#else
    fcntl(sock, F_SETFL, fcntl(sock, F_GETFL, 0) | O_NONBLOCK);
#endif

    int bufsize = 8 * 1024 * 1024;
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, (const char *)&bufsize, sizeof(bufsize));
    setsockopt(sock, SOL_SOCKET, SO_SNDBUF, (const char *)&bufsize, sizeof(bufsize));

    sockaddr_in bind_addr{};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    bind_addr.sin_port = htons(cfg.port);
    if (bind(sock, (sockaddr *)&bind_addr, sizeof(bind_addr)) != 0) {
        std::fprintf(stderr, "could not bind UDP port %u\n", (unsigned)cfg.port);
        close_socket(sock);
        return 1;
    }

    log_line("GBE relay listening on UDP port %u%s | max clients %zu, per IP %zu, per group %zu | client rate %.0f KB/s, total %.0f KB/s",
        (unsigned)cfg.port, cfg.password.empty() ? "" : " (password protected)", cfg.max_clients, cfg.max_clients_per_ip,
        cfg.max_group_size, cfg.client_rate / 1024, cfg.total_rate / 1024);

    std::vector<char> buffer(relay_proto::MAX_PACKET_SIZE + 1);
    auto last_expire = clock_type::now();
    auto last_stats = last_expire;
    while (true) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(sock, &fds);
        timeval tv{};
        tv.tv_sec = 1;
        int ready = select((int)sock + 1, &fds, nullptr, nullptr, &tv);

        // drain the socket, one select() per packet would cost more than handling it
        for (int n = 0; ready > 0 && n < MAX_PACKETS_PER_WAKEUP; ++n) {
            sockaddr_in from_addr{};
            socklen_t from_len = sizeof(from_addr);
            int len = recvfrom(sock, buffer.data(), (int)buffer.size(), 0, (sockaddr *)&from_addr, &from_len);
            if (len <= 0) break;

            Endpoint from{};
            from.ip = ntohl(from_addr.sin_addr.s_addr);
            from.port = ntohs(from_addr.sin_port);
            auto now = clock_type::now();

            relay_proto::Reader r(buffer.data(), (size_t)len);
            if (!r.good()) {
                // an older emulator, tell it in its own protocol version (REGISTER_DENIED kept its layout)
                if (len > (int)relay_proto::HEADER_SIZE && relay_proto::is_relay_packet(buffer.data(), (size_t)len) &&
                    (uint8_t)buffer[3] < relay_proto::VERSION && buffer[4] == relay_proto::REGISTER) {
                    relay_proto::Writer w(relay_proto::REGISTER_DENIED);
                    w.str("update GBE (relay protocol 2)"); // shorter than any old REGISTER, no amplification
                    std::vector<char> pkt = w.data();
                    pkt[3] = buffer[3];
                    send_to(from, pkt);
                }
                continue;
            }
            switch (r.type()) {
            case relay_proto::REGISTER: handle_register(r, from, now); break;
            case relay_proto::RELAY: handle_relay(r, from, now); break;
            default: break; // other types are only exchanged between clients
            }
        }

        auto now = clock_type::now();
        if (now - last_expire > std::chrono::seconds(1)) {
            expire(now);
            last_expire = now;
        }
        if (now - last_stats > STATS_INTERVAL) {
            print_stats();
            last_stats = now;
        }
    }
}
