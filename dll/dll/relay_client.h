// Client side of the GBE relay (NAT hole punching with relay fallback).
// Owned and driven by Networking: it feeds received relay packets in, calls update() every Run(),
// and sends emulator messages to peers through send(). All packets go out through the
// emulator's UDP socket via the Send_Fn callback, so the relay sees the same NAT mapping
// that is used for hole punching.
// With a shared key (relay_room_key, else relay_password) all data between the players is end-to-end
// encrypted and authenticated (SEALED packets), the relay server can neither read nor change it.

#ifndef RELAY_CLIENT_INCLUDE
#define RELAY_CLIENT_INCLUDE

#include "relay_protocol.h"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

struct IKCPCB;

class Relay_Client
{
public:
    using Endpoint = relay_proto::Endpoint;
    using Send_Fn = std::function<void(const Endpoint &to, const char *data, size_t len)>;

    struct Message {
        uint64_t peer_id = 0; // primary id of the peer instance
        std::string data{}; // serialized Common_Message
        bool reliable = false;
    };

    struct Peer_Info {
        uint64_t primary_id = 0;
        std::vector<uint64_t> ids{};
        Endpoint public_ep{};
        bool alive = false; // got valid traffic from this peer recently
        std::chrono::steady_clock::duration since_rx{}; // time since that traffic
        bool direct = false; // hole punch succeeded
    };

private:
    using clock_type = std::chrono::steady_clock;

    struct Peer {
        Relay_Client *owner = nullptr;
        relay_proto::Peer_Entry entry{};
        IKCPCB *kcp = nullptr;
        std::vector<char> stream_in{};
        bool received_data = false;
        clock_type::time_point last_rx{}; // last valid packet from this peer, direct or relayed

        bool direct_ok = false;
        Endpoint direct_ep{};
        clock_type::time_point last_listed{};
        clock_type::time_point last_direct_rx{};
        clock_type::time_point punch_burst_start{};
        clock_type::time_point last_punch_tx{};
        clock_type::time_point last_keepalive_tx{};

        // end-to-end encryption: key of this peer's current session and the replay window for it
        std::string recv_key{};
        uint32_t recv_key_session = 0;
        uint64_t replay_top = 0;
        uint64_t replay_mask = 0;
    };

    Send_Fn send_fn;
    Endpoint server{};
    std::string room{};
    std::string password{};
    std::string room_key{};
    uint32_t appid = 0;
    // end-to-end encryption, empty master_key = plain packets
    std::string master_key{};
    std::string send_key{};
    uint64_t send_key_id = 0;
    uint32_t send_key_session = 0;
    uint64_t send_counter = 0;
    uint32_t session = 0;
    std::vector<uint64_t> ids{};
    Endpoint local_ep{};

    bool registered = false;
    bool denied_logged = false;
    std::string denied_reason{};
    uint64_t cookie = 0; // from the relay's CHALLENGE, proves we receive at our address
    uint64_t auth_token = 0; // secret, lets only this instance take over its id from a new address
    bool force_relay = false; // env GBE_RELAY_FORCE_RELAY=1, no hole punching (diagnostics)
    Endpoint public_ep{};
    clock_type::time_point start_time{};
    clock_type::time_point last_register_tx{};
    clock_type::time_point last_register_ok{};

    std::map<uint64_t, std::unique_ptr<Peer>> peers{};
    std::vector<Message> received{};

    uint32_t now_ms() const;
    Peer *find_peer(uint64_t any_id);
    void create_kcp(Peer &peer);
    void release_kcp(Peer &peer);
    void handle_peers(relay_proto::Reader &r);
    void handle_peer_packet(const char *data, size_t len, const Endpoint &from, bool via_relay, uint64_t relay_src);
    void mark_direct(Peer &peer, const Endpoint &from);
    void send_register();
    // new session id: every peer sees a restart and both sides recreate their KCP state
    void reset_session(const char *reason);
    void send_punch(Peer &peer, relay_proto::Type type, const Endpoint &to);
    void update_peer(Peer &peer, clock_type::time_point now);
    void read_kcp(Peer &peer);
    bool send_kcp_frame(Peer &peer, const char *data, size_t len);
    void derive_master_key();
    std::string sender_key(uint64_t primary_id, uint32_t session) const;
    // KCP or UNRELIABLE packet, sealed when there is a key
    std::vector<char> data_packet(relay_proto::Type type, const char *data, size_t len);
    void send_to_peer(Peer &peer, const std::vector<char> &pkt);
    bool open_sealed(Peer &peer, relay_proto::Reader &r, std::string &plain);
    void handle_punch(Peer &peer, relay_proto::Type type, const Endpoint &from);
    void handle_peer_data(Peer &peer, relay_proto::Type type, const char *data, size_t len, const Endpoint &from, bool via_relay);

    static int kcp_output(const char *buf, int len, IKCPCB *kcp, void *user);

public:
    // room_key: shared by the players only, never sent anywhere; empty: relay_password is the key, both empty: no encryption
    Relay_Client(const Endpoint &server, const std::string &room, const std::string &password, const std::string &room_key,
        uint32_t appid, Send_Fn send_fn);
    ~Relay_Client();

    void set_ids(const std::vector<uint64_t> &ids);
    void set_local_endpoint(const Endpoint &ep);
    void set_appid(uint32_t appid);
    void set_server(const Endpoint &ep);
    const Endpoint &get_server() const { return server; }
    // zero while registered at the relay
    clock_type::duration registration_lost_for() const;

    // returns true when the packet belonged to the relay protocol (and was consumed)
    bool handle_packet(const char *data, size_t len, const Endpoint &from);
    void update();

    // dest_id may be any steam id of the peer instance
    bool send(uint64_t dest_id, const char *data, size_t len, bool reliable);
    bool can_send(uint64_t dest_id);
    // the hole punch to this peer succeeded
    bool is_direct(uint64_t dest_id);
    // all reliable data sent to this peer was acknowledged
    bool is_idle(uint64_t dest_id);

    std::vector<Peer_Info> get_peers() const;
    std::vector<Message> take_messages();
    // short state text for the overlay, ok = registered at the relay
    std::string status(bool &ok) const;
    bool encrypted() const { return !master_key.empty(); }
};

#endif // RELAY_CLIENT_INCLUDE
