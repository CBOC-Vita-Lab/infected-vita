// app_adhoc_vita.h - PS Vita SceNetAdhoc / SceNetAdhocctl / SceNetAdhocMatching backend.
//
// Ported from VitAdhoc's bring-up and teardown sequence:
//   1. Gated behind config.txt adhoc=1 (off by default; zero allocations, zero sysmodule loads when off).
//   2. Ownership-tracked bring-up: SCE_SYSMODULE_NET -> SCE_SYSMODULE_PSPNET_ADHOC -> sceNetInit (1 MiB pool,
//      tolerates EBUSY) -> sceNetCtlInit (tolerates already-up) -> sceNetAdhocInit -> sceNetAdhocctlInit.
//   3. NetCheck PSP_ADHOC cell dialog lifecycle (start/poll/abort/end/GXM update).
//   4. Peer discovery (local MAC + sceNetAdhocctlGetPeerList) & PDP datagram sockets (with broadcast + peer unicast).
//   5. Optional SceNetAdhocMatching P2P/Parent/Child session matching.
//   6. Clean reverse-order teardown unwinding only what this module initialized/loaded.
//   7. PortableKitOps vtable ready to bind into PortableKit/host/adhoc/.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace app::adhoc {

inline constexpr uint16_t kDefaultPdpPort = 0x4A4B;
inline constexpr size_t kMaxPdpPayload = 1444;  // SCE_NET_ADHOC_PDP_MFS
inline constexpr int kMaxPeers = 8;

enum class Status : int {
    Disabled = 0,
    Ready,      // stack + adhocctl initialized, not yet in an ad-hoc cell
    CellOpen,   // NetCheck dialog succeeded / cell active
    Error,
};

enum class DialogMode : int {
    Conn = 0,    // SCE_NETCHECK_DIALOG_MODE_PSP_ADHOC_CONN
    Create = 1,  // SCE_NETCHECK_DIALOG_MODE_PSP_ADHOC_CREATE
    Join = 2,    // SCE_NETCHECK_DIALOG_MODE_PSP_ADHOC_JOIN
};

enum class DialogState : int {
    Idle = 0,
    Running,
    Ok,
    Cancelled,
    Error,
};

enum class MatchingMode : int {
    Parent = 1,
    Child = 2,
    P2P = 3,
};

struct Config {
    const char* adhoc_id = nullptr;          // 9-char id (defaults to config.txt adhoc_id or INFECTED_VITA_TITLEID)
    size_t net_pool_bytes = 1024u * 1024u;   // SceNetInitParam pool when we own sceNetInit
    size_t matching_pool_bytes = 64u * 1024u;
    bool respect_config = true;              // when true, requires config.txt adhoc=1
};

struct PeerInfo {
    uint8_t mac[6]{};
    char nickname[32]{};
    uint64_t last_recv = 0;
};

struct Stats {
    uint32_t tx_pkts = 0;
    uint32_t tx_would_block = 0;
    uint32_t tx_fail = 0;
    uint32_t rx_pkts = 0;
    uint32_t rx_err = 0;
    uint32_t bcast_calls = 0;
    uint32_t bcast_unicast = 0;
};

using MatchingHandler = void (*)(int matching_id, int event_type, uint32_t peer_ipv4, size_t opt_len,
                                 const void* opt, void* user);

// Seam struct ready to bind into PortableKit/host/adhoc/ on Vita.
struct PortableKitOps {
    bool (*is_ready)() = nullptr;
    bool (*local_mac)(uint8_t out_mac[6]) = nullptr;
    int (*peers)(PeerInfo* out, int max_peers) = nullptr;
    int (*pdp_create)(uint16_t port, uint32_t buf_bytes) = nullptr;
    void (*pdp_delete)(int pdp_id) = nullptr;
    int (*pdp_send)(int pdp_id, const uint8_t dst_mac[6], uint16_t dst_port, const void* data, int len,
                    bool nonblock) = nullptr;
    int (*pdp_broadcast)(int pdp_id, uint16_t dst_port, const void* data, int len) = nullptr;
    int (*pdp_recv)(int pdp_id, uint8_t src_mac[6], uint16_t* src_port, void* buf, int* len, uint32_t timeout_us,
                    bool nonblock) = nullptr;
};

// Returns true iff config.txt sets adhoc=1 (off by default).
bool enabled();

// Brings up the Vita ad-hoc stack when enabled (or unconditionally if cfg.respect_config == false).
// When disabled, performs zero allocations and zero module loads and returns false.
bool init(const Config& cfg = {});

// Safe teardown: deletes open PDP sockets, aborts/ends dialog, disconnects cell, tears down matching,
// and unwinds only the SCE layers/modules this module initialized/loaded.
void shutdown();

Status status();
uint32_t last_sce_error();
const char* stage();
Stats stats();

// ---- NetCheck Ad-Hoc Cell Dialog ---------------------------------------------------------------
bool dialog_start(DialogMode mode, const char* group_name = nullptr, uint32_t timeout_us = 0);
DialogState dialog_poll();
void dialog_abort();
void dialog_end();
int dialog_update(void* color_surface, void* depth_surface, void* display_sync, unsigned width, unsigned height,
                  unsigned stride_px, unsigned gxm_color_format);
bool cell_connected();
void cell_disconnect();

// ---- Peer Discovery & PDP Sockets --------------------------------------------------------------
bool local_mac(uint8_t out_mac[6]);
int peers(PeerInfo* out, int max_peers);

// Returns PDP socket id (>= 0) on success, < 0 on error.
int pdp_create(uint16_t port = kDefaultPdpPort, uint32_t buf_bytes = 65536u);
void pdp_delete(int pdp_id);

// Returns: 0 = sent, 1 = would block (dropped), -1 = error.
int pdp_send(int pdp_id, const uint8_t dst_mac[6], uint16_t dst_port, const void* data, int len,
             bool nonblock = true);
// Broadcasts to FF:FF:FF:FF:FF:FF and unicasts to each peer in the cell (VitAdhoc H2 safety).
int pdp_broadcast(int pdp_id, uint16_t dst_port, const void* data, int len);
// Returns: > 0 = payload bytes received, 0 = no data / timeout / would block, -1 = error.
int pdp_recv(int pdp_id, uint8_t src_mac[6], uint16_t* src_port, void* buf, int* len, uint32_t timeout_us = 0,
             bool nonblock = true);

// ---- SceNetAdhocMatching -----------------------------------------------------------------------
bool matching_init(uint32_t pool_bytes = 64u * 1024u);
void matching_term();
int matching_create(MatchingMode mode, int max_members, uint16_t port, int rx_buf_len, uint32_t hello_interval_us,
                    uint32_t keep_alive_interval_us, int retry_count, uint32_t rexmt_interval_us,
                    MatchingHandler cb, void* user = nullptr);
bool matching_start(int id, int thread_prio = 0x10000100, int stack_bytes = 0x4000, int cpu_mask = 0x10000,
                    int hello_opt_len = 0, const void* hello_opt = nullptr);
void matching_stop(int id);
void matching_delete(int id);
int matching_get_members(int id, uint32_t* out_ipv4, int max_members);
bool matching_select_target(int id, uint32_t target_ipv4, int opt_len = 0, const void* opt = nullptr);
bool matching_send_data(int id, uint32_t target_ipv4, int data_len, const void* data);

// Returns a populated PortableKitOps vtable for binding into PortableKit/host/adhoc/.
PortableKitOps portablekit_ops();

}  // namespace app::adhoc
