// GBE relay server
// - clients (the emulator) register with steam ids, appid, room and optional password
// - the relay tells every client its public address and the other clients in the same group (appid + room)
// - the clients use that to hole punch to each other, and send through the relay (RELAY packets) until that works
//
// usage: gbe_relay [--port <udp port>] [--password <password>] [--verbose]

#include "dll/relay_protocol.h"

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <string>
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

struct Client {
    Peer_Entry entry{}; // public_ep = the address the packets come from
    uint32_t appid = 0;
    std::string room{};
    clock_type::time_point last_seen{};
    uint64_t relayed_packets = 0;
};

static sock_t sock = INVALID_SOCK;
static std::string server_password{};
static bool verbose = false;
static std::map<Endpoint, Client> clients{};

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

static bool same_group(const Client &a, const Client &b)
{
    return a.appid == b.appid && a.room == b.room;
}

static void send_peers(const Client &to)
{
    std::vector<const Client *> others{};
    for (auto &kv : clients) {
        if (&kv.second != &to && same_group(kv.second, to)) others.push_back(&kv.second);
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

static void handle_register(relay_proto::Reader &r, const Endpoint &from)
{
    Peer_Entry entry{};
    entry.primary_id = r.u64();
    entry.session = r.u32();
    uint32_t appid = r.u32();
    entry.local_ep = r.endpoint();
    uint8_t id_count = r.u8();
    for (uint8_t i = 0; i < id_count && i < relay_proto::MAX_IDS_PER_PEER && r.good(); ++i) entry.ids.push_back(r.u64());
    std::string room = r.str();
    std::string password = r.str();
    if (!r.good() || !entry.primary_id) return;

    if (!server_password.empty() && password != server_password) {
        relay_proto::Writer w(relay_proto::REGISTER_DENIED);
        w.str("wrong password");
        send_to(from, w.data());
        if (verbose) log_line("denied %s (wrong password)", ep_str(from).c_str());
        return;
    }

    // the same instance may come back from a new address (NAT mapping changed),
    // only within its own game and room so it can't affect other groups
    for (auto it = clients.begin(); it != clients.end();) {
        const Client &o = it->second;
        if (it->first != from && o.entry.primary_id == entry.primary_id && o.appid == appid && o.room == room) it = clients.erase(it);
        else ++it;
    }

    entry.public_ep = from;
    auto it = clients.find(from);
    bool is_new = it == clients.end() || it->second.entry.session != entry.session;
    // e.g. the emulator adds the user's steam id shortly after the first register
    bool changed = is_new || it->second.entry.ids != entry.ids || it->second.entry.local_ep != entry.local_ep ||
        it->second.appid != appid || it->second.room != room;
    Client &c = clients[from];
    c.entry = entry;
    c.appid = appid;
    c.room = room;
    c.last_seen = clock_type::now();

    if (is_new) {
        log_line("client %llu joined from %s (local %s), appid %u, room '%s'",
            (unsigned long long)entry.primary_id, ep_str(from).c_str(), ep_str(entry.local_ep).c_str(), appid, room.c_str());
    }

    relay_proto::Writer w(relay_proto::REGISTER_OK);
    w.endpoint(from);
    send_to(from, w.data());
    send_peers(c);

    // tell the others right away instead of on their next register
    if (changed) {
        for (auto &kv : clients) {
            if (&kv.second != &c && same_group(kv.second, c)) send_peers(kv.second);
        }
    }
}

static void handle_relay(relay_proto::Reader &r, const Endpoint &from)
{
    auto src = clients.find(from);
    if (src == clients.end()) return; // only registered clients may use the relay

    uint64_t dest_id = r.u64();
    if (!r.good() || r.rest_size() == 0) return;
    src->second.last_seen = clock_type::now();

    for (auto &kv : clients) {
        Client &dest = kv.second;
        if (&dest == &src->second || !same_group(dest, src->second)) continue;
        bool match = dest.entry.primary_id == dest_id;
        for (auto id : dest.entry.ids) match = match || id == dest_id;
        if (!match) continue;

        relay_proto::Writer w(relay_proto::RELAY);
        w.u64(src->second.entry.primary_id).bytes(r.rest(), r.rest_size());
        send_to(dest.entry.public_ep, w.data());
        ++src->second.relayed_packets;
        return;
    }
}

static void expire_clients()
{
    auto now = clock_type::now();
    for (auto it = clients.begin(); it != clients.end();) {
        if (now - it->second.last_seen > CLIENT_TIMEOUT) {
            log_line("client %llu (%s) timed out, relayed %llu packets",
                (unsigned long long)it->second.entry.primary_id, ep_str(it->first).c_str(),
                (unsigned long long)it->second.relayed_packets);
            it = clients.erase(it);
        } else {
            ++it;
        }
    }
}

static void print_help(const char *exe)
{
    std::printf(
        "usage: %s [--port <udp port>] [--password <password>] [--verbose]\n"
        "  --port      UDP port to listen on, default %u\n"
        "  --password  clients must send this password (relay_password in configs.main.ini)\n"
        "  --verbose   log more details\n",
        exe, (unsigned)relay_proto::DEFAULT_RELAY_PORT);
}

int main(int argc, char **argv)
{
    uint16_t port = relay_proto::DEFAULT_RELAY_PORT;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--port" && i + 1 < argc) {
            port = (uint16_t)std::atoi(argv[++i]);
        } else if (arg == "--password" && i + 1 < argc) {
            server_password = argv[++i];
        } else if (arg == "--verbose") {
            verbose = true;
        } else {
            print_help(argv[0]);
            return arg == "--help" || arg == "-h" ? 0 : 1;
        }
    }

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
#endif

    int bufsize = 4 * 1024 * 1024;
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, (const char *)&bufsize, sizeof(bufsize));
    setsockopt(sock, SOL_SOCKET, SO_SNDBUF, (const char *)&bufsize, sizeof(bufsize));

    sockaddr_in bind_addr{};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    bind_addr.sin_port = htons(port);
    if (bind(sock, (sockaddr *)&bind_addr, sizeof(bind_addr)) != 0) {
        std::fprintf(stderr, "could not bind UDP port %u\n", (unsigned)port);
        close_socket(sock);
        return 1;
    }

    log_line("GBE relay listening on UDP port %u%s", (unsigned)port, server_password.empty() ? "" : " (password protected)");

    std::vector<char> buffer(relay_proto::MAX_PACKET_SIZE + 1);
    auto last_expire = clock_type::now();
    while (true) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(sock, &fds);
        timeval tv{};
        tv.tv_sec = 1;
        int ready = select((int)sock + 1, &fds, nullptr, nullptr, &tv);

        if (ready > 0 && FD_ISSET(sock, &fds)) {
            sockaddr_in from_addr{};
            socklen_t from_len = sizeof(from_addr);
            int len = recvfrom(sock, buffer.data(), (int)buffer.size(), 0, (sockaddr *)&from_addr, &from_len);
            if (len > 0) {
                Endpoint from{};
                from.ip = ntohl(from_addr.sin_addr.s_addr);
                from.port = ntohs(from_addr.sin_port);

                relay_proto::Reader r(buffer.data(), (size_t)len);
                if (r.good()) {
                    switch (r.type()) {
                    case relay_proto::REGISTER: handle_register(r, from); break;
                    case relay_proto::RELAY: handle_relay(r, from); break;
                    default: break; // other types are only exchanged between clients
                    }
                }
            }
        }

        auto now = clock_type::now();
        if (now - last_expire > std::chrono::seconds(1)) {
            expire_clients();
            last_expire = now;
        }
    }
}
