#include "app_adhoc_vita.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>

#include "app_config.h"
#include "platform.h"

#if defined(__vita__)
#include <psp2/appmgr.h>
#include <psp2/apputil.h>
#include <psp2/common_dialog.h>
#include <psp2/gxm.h>
#include <psp2/net/adhoc_matching.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/netcheck_dialog.h>
#include <psp2/pspnet_adhoc.h>
#include <psp2/pspnet_adhocctl.h>
#include <psp2/sysmodule.h>
#include <psp2/system_param.h>
#endif

#ifndef INFECTED_VITA_TITLEID
#define INFECTED_VITA_TITLEID "INFC00001"
#endif

namespace app::adhoc {
namespace {

constexpr int kMaxTrackedPdp = 8;
constexpr int kMaxMatchingSlots = 4;

enum InitLevel {
    LVL_DOWN = 0,
    LVL_MOD_NET,
    LVL_MOD_ADHOC,
    LVL_NET,
    LVL_NETCTL,
    LVL_ADHOC,
    LVL_CTL,
};

struct MatchingSlot {
    int id = -1;
    MatchingHandler cb = nullptr;
    void* user = nullptr;
};

struct State {
    InitLevel level = LVL_DOWN;
    bool mod_net_ours = false;
    bool mod_adhoc_ours = false;
    bool mod_matching_ours = false;
    bool net_ours = false;
    bool netctl_ours = false;
    bool adhoc_ours = false;
    bool ctl_ours = false;
    bool matching_ours = false;

    void* net_pool = nullptr;
    void* matching_pool = nullptr;

    char adhoc_id[9]{};
    char group[8]{};
    bool dlg_open = false;
    DialogState dlg_state = DialogState::Idle;
    bool cell_joined = false;
    bool has_mac = false;
    uint8_t mac[6]{};

    int pdp_ids[kMaxTrackedPdp]{};
    MatchingSlot matching_slots[kMaxMatchingSlots]{};

    std::atomic<uint32_t> last_sce{0};
    const char* stage = "down";
    Status status = Status::Disabled;

    std::atomic<uint32_t> tx_pkts{0};
    std::atomic<uint32_t> tx_would_block{0};
    std::atomic<uint32_t> tx_fail{0};
    std::atomic<uint32_t> rx_pkts{0};
    std::atomic<uint32_t> rx_err{0};
    std::atomic<uint32_t> rx_err_run{0};
    std::atomic<uint32_t> bcast_calls{0};
    std::atomic<uint32_t> bcast_unicast{0};
};

State g_st;
plat::Mutex* g_lock = nullptr;
plat::Mutex* g_slots_lock = nullptr;

void ensure_lock() {
    if (!g_lock) g_lock = plat::mutex_create("app_adhoc");
    if (!g_slots_lock) g_slots_lock = plat::mutex_create("app_adhoc_slots");
}

struct LockGuard {
    explicit LockGuard() {
        ensure_lock();
        if (g_lock) plat::mutex_lock(g_lock);
    }
    ~LockGuard() {
        if (g_lock) plat::mutex_unlock(g_lock);
    }
    LockGuard(const LockGuard&) = delete;
    LockGuard& operator=(const LockGuard&) = delete;
};

void reset_pdp_tracking() {
    for (int& id : g_st.pdp_ids) id = -1;
}

void shutdown_locked();

#if defined(__vita__)
constexpr uint32_t kNetctlAlreadyUp = 0x80412102u;

void track_pdp(int id) {
    for (int& slot : g_st.pdp_ids) {
        if (slot < 0) {
            slot = id;
            return;
        }
    }
}

void untrack_pdp(int id) {
    for (int& slot : g_st.pdp_ids) {
        if (slot == id) {
            slot = -1;
            return;
        }
    }
}

// Kept in static BSS because sceNetCheckDialogInit seals the block with its address.
SceNetCheckDialogParam g_dlg_param;
SceNetAdhocctlGroupName g_dlg_group;
bool g_apputil_ready = false;
bool g_dlg_cfg_ready = false;

bool query_running_title_id(char out[10]) {
    out[0] = '\0';
    char t[16]{};
    if (sceAppMgrAppParamGetString(0, 12, t, sizeof(t)) >= 0 && strlen(t) == 9) {
        memcpy(out, t, 10);
        return true;
    }
    return false;
}

bool ensure_common_dialog_configured() {
    if (!g_apputil_ready) {
        SceAppUtilInitParam init{};
        SceAppUtilBootParam boot{};
        const int rc = sceAppUtilInit(&init, &boot);
        if (rc >= 0 || (uint32_t)rc == (uint32_t)SCE_APPUTIL_ERROR_BUSY) {
            g_apputil_ready = true;
        } else {
            plat::logf("adhoc: sceAppUtilInit failed (0x%08X)", (unsigned)rc);
            g_st.last_sce.store((uint32_t)rc, std::memory_order_relaxed);
            return false;
        }
    }
    if (!g_dlg_cfg_ready) {
        SceCommonDialogConfigParam config{};
        sceCommonDialogConfigParamInit(&config);
        int lang = -1, enter = -1;
        if (sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &lang) >= 0) {
            config.language = static_cast<SceSystemParamLang>(lang);
        }
        if (sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, &enter) >= 0) {
            config.enterButtonAssign = static_cast<SceSystemParamEnterButtonAssign>(enter);
        }
        int rc = sceCommonDialogSetConfigParam(&config);
        if (rc < 0 && (lang >= 0 || enter >= 0)) {
            sceCommonDialogConfigParamInit(&config);
            const int second = sceCommonDialogSetConfigParam(&config);
            if (second >= 0) rc = second;
        }
        if (rc >= 0) {
            g_dlg_cfg_ready = true;
        } else {
            plat::logf("adhoc: sceCommonDialogSetConfigParam failed (0x%08X)", (unsigned)rc);
            g_st.last_sce.store((uint32_t)rc, std::memory_order_relaxed);
            return false;
        }
    }
    return true;
}

template <typename Fn>
void soft_teardown(const char* what, Fn&& fn) {
    int rc = 0;
    for (int attempt = 0; attempt < 3; ++attempt) {
        rc = fn();
        if (rc >= 0) return;
        if (attempt + 1 < 3) plat::sleep_us(20000);
    }
    plat::logf("adhoc: %s failed 0x%08X after 3 tries: continuing teardown", what, (unsigned)rc);
}

void matching_trampoline(int id, int type, SceNetInAddr* addr, SceSize opt_len, void* opt) {
    MatchingHandler cb = nullptr;
    void* user = nullptr;
    if (g_slots_lock) plat::mutex_lock(g_slots_lock);
    for (const MatchingSlot& s : g_st.matching_slots) {
        if (s.id == id) {
            cb = s.cb;
            user = s.user;
            break;
        }
    }
    if (g_slots_lock) plat::mutex_unlock(g_slots_lock);
    if (cb) {
        const uint32_t ipv4 = addr ? (uint32_t)addr->s_addr : 0u;
        cb(id, type, ipv4, (size_t)opt_len, opt, user);
    }
}

bool fail_init(const char* stg, int sce_rc) {
    const char* saved_stage = stg;
    const uint32_t saved_err = (uint32_t)sce_rc;
    shutdown_locked();
    g_st.stage = saved_stage;
    g_st.last_sce.store(saved_err, std::memory_order_relaxed);
    g_st.status = Status::Error;
    plat::logf("adhoc: init failed at stage '%s' (rc=0x%08X)", saved_stage, (unsigned)saved_err);
    return false;
}

void sanitize_nick(char dst[32], const void* src) {
    memcpy(dst, src, 31);
    dst[31] = '\0';
    for (size_t i = 0; dst[i] != '\0'; i++) {
        if ((unsigned char)dst[i] < 0x20u) dst[i] = '?';
    }
}

int query_peers_locked(PeerInfo* out, int max_peers) {
    if (g_st.level < LVL_CTL) return -1;
    SceNetAdhocctlPeerInfo raw[kMaxPeers];
    memset(raw, 0, sizeof(raw));
    int bytes = (int)sizeof(raw);
    const int rc = sceNetAdhocctlGetPeerList(&bytes, raw);
    if (rc < 0) {
        g_st.last_sce.store((uint32_t)rc, std::memory_order_relaxed);
        return -1;
    }
    if (bytes < 0 || bytes > (int)sizeof(raw) || (bytes % (int)sizeof(raw[0])) != 0) {
        plat::logf("adhoc: sceNetAdhocctlGetPeerList returned invalid size %d", bytes);
        return -1;
    }
    int count = bytes / (int)sizeof(raw[0]);
    if (count > kMaxPeers) count = kMaxPeers;
    if (max_peers > 0 && count > max_peers) count = max_peers;
    if (out && max_peers > 0) {
        for (int i = 0; i < count; i++) {
            memcpy(out[i].mac, raw[i].macAddr.data, 6);
            sanitize_nick(out[i].nickname, raw[i].nickname.data);
            out[i].last_recv = raw[i].lastRecv;
        }
    }
    return count;
}
#endif  // __vita__

bool ops_is_ready() {
    const Status s = status();
    return s == Status::Ready || s == Status::CellOpen;
}

void shutdown_locked() {
    if (g_st.level == LVL_DOWN && !g_st.matching_ours && !g_st.mod_matching_ours) {
        g_st.status = Status::Disabled;
        g_st.stage = "down";
        return;
    }

#if defined(__vita__)
    // Close any lingering PDP sockets first.
    for (int& id : g_st.pdp_ids) {
        if (id >= 0) {
            const int del_id = id;
            soft_teardown("sceNetAdhocPdpDelete", [&] { return sceNetAdhocPdpDelete(del_id, 0); });
            id = -1;
        }
    }

    if (g_st.dlg_open) {
        sceNetCheckDialogAbort();
        soft_teardown("sceNetCheckDialogTerm", [] { return sceNetCheckDialogTerm(); });
        g_st.dlg_open = false;
    }
    g_st.dlg_state = DialogState::Idle;

    if (g_st.cell_joined) {
        soft_teardown("sceNetCtlAdhocDisconnect", [] { return sceNetCtlAdhocDisconnect(); });
        g_st.cell_joined = false;
    }

    for (MatchingSlot& s : g_st.matching_slots) {
        if (s.id >= 0) {
            const int mid = s.id;
            if (g_slots_lock) plat::mutex_lock(g_slots_lock);
            s.id = -1;
            s.cb = nullptr;
            s.user = nullptr;
            if (g_slots_lock) plat::mutex_unlock(g_slots_lock);
            soft_teardown("sceNetAdhocMatchingStop", [&] { return sceNetAdhocMatchingStop(mid); });
            soft_teardown("sceNetAdhocMatchingDelete", [&] { return sceNetAdhocMatchingDelete(mid); });
        }
    }
    if (g_st.matching_ours) {
        soft_teardown("sceNetAdhocMatchingTerm", [] { return sceNetAdhocMatchingTerm(); });
        g_st.matching_ours = false;
    }
    free(g_st.matching_pool);
    g_st.matching_pool = nullptr;
    if (g_st.mod_matching_ours) {
        soft_teardown("sceSysmoduleUnloadModule(ADHOC_MATCHING)",
                      [] { return sceSysmoduleUnloadModule(SCE_SYSMODULE_NET_ADHOC_MATCHING); });
        g_st.mod_matching_ours = false;
    }

    if (g_st.level >= LVL_CTL && g_st.ctl_ours) {
        soft_teardown("sceNetAdhocctlTerm", [] { return sceNetAdhocctlTerm(); });
    }
    if (g_st.level >= LVL_ADHOC && g_st.adhoc_ours) {
        soft_teardown("sceNetAdhocTerm", [] { return sceNetAdhocTerm(); });
    }
    if (g_st.level >= LVL_NETCTL && g_st.netctl_ours && g_st.net_ours) sceNetCtlTerm();
    if (g_st.level >= LVL_NET && g_st.net_ours) {
        if (sceNetTerm() >= 0) {
            free(g_st.net_pool);
            g_st.net_pool = nullptr;
        }
    }
    if (g_st.level >= LVL_MOD_ADHOC && g_st.mod_adhoc_ours) {
        soft_teardown("sceSysmoduleUnloadModule(PSPNET_ADHOC)",
                      [] { return sceSysmoduleUnloadModule(SCE_SYSMODULE_PSPNET_ADHOC); });
    }
    if (g_st.level >= LVL_MOD_NET && g_st.mod_net_ours && g_st.net_ours) {
        sceSysmoduleUnloadModule(SCE_SYSMODULE_NET);
    }
#endif

    g_st.mod_net_ours = false;
    g_st.mod_adhoc_ours = false;
    g_st.mod_matching_ours = false;
    g_st.net_ours = false;
    g_st.netctl_ours = false;
    g_st.adhoc_ours = false;
    g_st.ctl_ours = false;
    g_st.has_mac = false;
    g_st.cell_joined = false;
    g_st.level = LVL_DOWN;
    g_st.stage = "down";
    g_st.status = Status::Disabled;
}

}  // namespace

bool enabled() { return app::cfg_bool("adhoc", false); }

bool init(const Config& cfg) {
    if (cfg.respect_config && !enabled()) {
        g_st.status = Status::Disabled;
        g_st.stage = "disabled";
        return false;
    }

    LockGuard guard;
    if (g_st.level != LVL_DOWN) return true;

    reset_pdp_tracking();
    g_st.last_sce.store(0, std::memory_order_relaxed);
    g_st.tx_pkts.store(0, std::memory_order_relaxed);
    g_st.tx_would_block.store(0, std::memory_order_relaxed);
    g_st.tx_fail.store(0, std::memory_order_relaxed);
    g_st.rx_pkts.store(0, std::memory_order_relaxed);
    g_st.rx_err.store(0, std::memory_order_relaxed);
    g_st.rx_err_run.store(0, std::memory_order_relaxed);
    g_st.bcast_calls.store(0, std::memory_order_relaxed);
    g_st.bcast_unicast.store(0, std::memory_order_relaxed);
    g_st.has_mac = false;
    g_st.cell_joined = false;
    g_st.dlg_open = false;
    g_st.dlg_state = DialogState::Idle;

#if defined(__vita__)
    std::string id_str = (cfg.adhoc_id && *cfg.adhoc_id) ? std::string(cfg.adhoc_id)
                                                         : app::cfg_str("adhoc_id", INFECTED_VITA_TITLEID);
    memset(g_st.adhoc_id, '0', sizeof(g_st.adhoc_id));
    const size_t copy_len = id_str.size() < sizeof(g_st.adhoc_id) ? id_str.size() : sizeof(g_st.adhoc_id);
    memcpy(g_st.adhoc_id, id_str.data(), copy_len);

    // 1. Load required sysmodules only if not already loaded.
    g_st.stage = "module_net";
    g_st.mod_net_ours = false;
    if (sceSysmoduleIsLoaded(SCE_SYSMODULE_NET) != SCE_SYSMODULE_LOADED) {
        const int rc = sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
        if (rc < 0) return fail_init("module_net", rc);
        g_st.mod_net_ours = true;
    }
    g_st.level = LVL_MOD_NET;

    g_st.stage = "module_adhoc";
    g_st.mod_adhoc_ours = false;
    if (sceSysmoduleIsLoaded(SCE_SYSMODULE_PSPNET_ADHOC) != SCE_SYSMODULE_LOADED) {
        const int rc = sceSysmoduleLoadModule(SCE_SYSMODULE_PSPNET_ADHOC);
        if (rc < 0) return fail_init("module_adhoc", rc);
        g_st.mod_adhoc_ours = true;
    }
    g_st.level = LVL_MOD_ADHOC;

    // 2. Initialize SceNet (tolerates SCE_NET_ERROR_EBUSY if newlib or another component owns it).
    g_st.stage = "net_init";
    g_st.net_ours = false;
    const size_t pool_sz = cfg.net_pool_bytes > 0 ? cfg.net_pool_bytes : (1024u * 1024u);
    g_st.net_pool = malloc(pool_sz);
    if (!g_st.net_pool) return fail_init("net_pool", -1);
    {
        SceNetInitParam np{};
        np.memory = g_st.net_pool;
        np.size = (int)pool_sz;
        np.flags = 0;
        const int rc = sceNetInit(&np);
        if (rc >= 0) {
            g_st.net_ours = true;
        } else {
            free(g_st.net_pool);
            g_st.net_pool = nullptr;
            if ((unsigned)rc != (unsigned)SCE_NET_ERROR_EBUSY) return fail_init("net_init", rc);
        }
    }
    g_st.level = LVL_NET;

    // 3. Initialize SceNetCtl (tolerates already-up 0x80412102).
    g_st.stage = "netctl_init";
    g_st.netctl_ours = false;
    {
        const int rc = sceNetCtlInit();
        if (rc >= 0) {
            g_st.netctl_ours = true;
        } else if ((unsigned)rc != kNetctlAlreadyUp) {
            return fail_init("netctl_init", rc);
        }
    }
    g_st.level = LVL_NETCTL;

    // 4. Initialize SceNetAdhoc & SceNetAdhocctl (tolerate ALREADY_INITIALIZED if a prior close skipped Term).
    g_st.stage = "adhoc_init";
    {
        int rc = sceNetAdhocInit();
        if ((uint32_t)rc == (uint32_t)SCE_ERROR_NET_ADHOC_ALREADY_INITIALIZED) {
            plat::logf("adhoc: sceNetAdhocInit already initialized: reusing");
            rc = 0;
        }
        if (rc < 0) return fail_init("adhoc_init", rc);
        g_st.adhoc_ours = true;
    }
    g_st.level = LVL_ADHOC;

    g_st.stage = "ctl_init";
    {
        SceNetAdhocctlAdhocId id{};
        id.type = SCE_NET_ADHOCCTL_ADHOCTYPE_RESERVED;
        memcpy(id.data, g_st.adhoc_id, SCE_NET_ADHOCCTL_ADHOCID_LEN);
        int rc = sceNetAdhocctlInit(&id);
        if ((uint32_t)rc == (uint32_t)SCE_ERROR_NET_ADHOCCTL_ALREADY_INITIALIZED) {
            plat::logf("adhoc: sceNetAdhocctlInit already initialized: adopting id %.9s", g_st.adhoc_id);
            rc = 0;
        } else if (rc < 0) {
            char title[10]{};
            if (query_running_title_id(title) && memcmp(title, g_st.adhoc_id, 9) != 0) {
                const uint32_t first_rc = (uint32_t)rc;
                memcpy(id.data, title, SCE_NET_ADHOCCTL_ADHOCID_LEN);
                rc = sceNetAdhocctlInit(&id);
                if (rc >= 0 || (uint32_t)rc == (uint32_t)SCE_ERROR_NET_ADHOCCTL_ALREADY_INITIALIZED) {
                    memcpy(g_st.adhoc_id, title, 9);
                    plat::logf("adhoc: sceNetAdhocctlInit fell back to title id %.9s after 0x%08X",
                               g_st.adhoc_id, (unsigned)first_rc);
                    rc = 0;
                }
            }
        }
        if (rc < 0) return fail_init("ctl_init", rc);
        g_st.ctl_ours = true;
    }
    g_st.level = LVL_CTL;
    g_st.stage = "ready";
    g_st.status = Status::Ready;
    plat::logf("adhoc: Vita SceNetAdhoc stack ready (id %.9s, pool %u KiB%s)", g_st.adhoc_id,
               (unsigned)(pool_sz / 1024u), g_st.net_ours ? "" : ", shared SceNet");
    return true;
#else
    (void)cfg;
    g_st.level = LVL_CTL;
    g_st.stage = "desktop_stub";
    g_st.status = Status::Ready;
    plat::logf("adhoc: enabled in desktop headless stub mode");
    return true;
#endif
}

void shutdown() {
    LockGuard guard;
    shutdown_locked();
}

Status status() { return g_st.status; }
uint32_t last_sce_error() { return g_st.last_sce.load(std::memory_order_relaxed); }
const char* stage() { return g_st.stage; }

Stats stats() {
    Stats s;
    s.tx_pkts = g_st.tx_pkts.load(std::memory_order_relaxed);
    s.tx_would_block = g_st.tx_would_block.load(std::memory_order_relaxed);
    s.tx_fail = g_st.tx_fail.load(std::memory_order_relaxed);
    s.rx_pkts = g_st.rx_pkts.load(std::memory_order_relaxed);
    s.rx_err = g_st.rx_err.load(std::memory_order_relaxed);
    s.bcast_calls = g_st.bcast_calls.load(std::memory_order_relaxed);
    s.bcast_unicast = g_st.bcast_unicast.load(std::memory_order_relaxed);
    return s;
}

// ---------------------------------------------------------------------------------------------------- NetCheck dialog

bool dialog_start(DialogMode mode, const char* group_name, uint32_t timeout_us) {
#if defined(__vita__)
    LockGuard guard;
    if (g_st.level < LVL_CTL || g_st.dlg_open) return false;
    if (!ensure_common_dialog_configured()) {
        g_st.dlg_state = DialogState::Error;
        return false;
    }

    int sce_mode = SCE_NETCHECK_DIALOG_MODE_PSP_ADHOC_CONN;
    switch (mode) {
        case DialogMode::Conn: sce_mode = SCE_NETCHECK_DIALOG_MODE_PSP_ADHOC_CONN; break;
        case DialogMode::Create: sce_mode = SCE_NETCHECK_DIALOG_MODE_PSP_ADHOC_CREATE; break;
        case DialogMode::Join: sce_mode = SCE_NETCHECK_DIALOG_MODE_PSP_ADHOC_JOIN; break;
    }

    const bool has_group = (group_name && *group_name);
    memset(g_st.group, 0, sizeof(g_st.group));
    if (has_group) {
        const size_t n = strnlen(group_name, sizeof(g_st.group));
        memcpy(g_st.group, group_name, n);
    }

    char title[10]{};
    const bool have_title = query_running_title_id(title);

    g_st.stage = "dialog";
    int rc = -1;
    int used_variant = -1;
    uint32_t first_rc = 0;
    for (int variant = has_group ? 0 : 1; variant < 3; ++variant) {
        char id[9];
        if (variant == 2) {
            if (!have_title || memcmp(title, g_st.adhoc_id, 9) == 0) continue;
            memcpy(id, title, 9);
        } else {
            memcpy(id, g_st.adhoc_id, 9);
        }
        sceNetCheckDialogParamInit(&g_dlg_param);
        if (variant == 0) {
            memcpy(g_dlg_group.data, g_st.group, SCE_NET_ADHOCCTL_GROUPNAME_LEN);
            g_dlg_param.groupName = &g_dlg_group;
        } else {
            g_dlg_param.groupName = nullptr;
        }
        memcpy(g_dlg_param.npCommunicationId.data, id, 9);
        g_dlg_param.npCommunicationId.term = '\0';
        g_dlg_param.npCommunicationId.num = 0;
        g_dlg_param.mode = sce_mode;
        g_dlg_param.timeoutUs = timeout_us;
        rc = sceNetCheckDialogInit(&g_dlg_param);
        used_variant = variant;
        if (rc >= 0) break;
        if (!first_rc) first_rc = (uint32_t)rc;
    }
    if (rc < 0) {
        g_st.last_sce.store((uint32_t)rc, std::memory_order_relaxed);
        g_st.dlg_state = DialogState::Error;
        plat::logf("adhoc: sceNetCheckDialogInit failed (0x%08X, first 0x%08X)", (unsigned)rc, (unsigned)first_rc);
        return false;
    }
    if (used_variant > (has_group ? 0 : 1)) {
        plat::logf("adhoc: NetCheck dialog started on fallback variant %d after 0x%08X", used_variant, (unsigned)first_rc);
    }
    g_st.dlg_open = true;
    g_st.dlg_state = DialogState::Running;
    return true;
#else
    (void)mode;
    (void)group_name;
    (void)timeout_us;
    return false;
#endif
}

DialogState dialog_poll() {
#if defined(__vita__)
    if (!g_st.dlg_open || g_st.dlg_state != DialogState::Running) return g_st.dlg_state;
    const int st = (int)sceNetCheckDialogGetStatus();
    if (st == SCE_COMMON_DIALOG_STATUS_RUNNING) return DialogState::Running;
    if (st != SCE_COMMON_DIALOG_STATUS_FINISHED) {
        g_st.last_sce.store((uint32_t)st, std::memory_order_relaxed);
        g_st.dlg_state = DialogState::Error;
        return g_st.dlg_state;
    }
    SceNetCheckDialogResult res{};
    const int rc = sceNetCheckDialogGetResult(&res);
    if (rc < 0) {
        g_st.last_sce.store((uint32_t)rc, std::memory_order_relaxed);
        g_st.dlg_state = DialogState::Error;
    } else if (res.result == SCE_COMMON_DIALOG_RESULT_OK) {
        g_st.dlg_state = DialogState::Ok;
        g_st.cell_joined = true;
        g_st.status = Status::CellOpen;
        g_st.stage = "connected";
    } else if (res.result == SCE_COMMON_DIALOG_RESULT_USER_CANCELED ||
               res.result == SCE_COMMON_DIALOG_RESULT_ABORTED) {
        g_st.dlg_state = DialogState::Cancelled;
    } else {
        g_st.last_sce.store((uint32_t)res.result, std::memory_order_relaxed);
        g_st.dlg_state = DialogState::Error;
    }
    return g_st.dlg_state;
#else
    return DialogState::Idle;
#endif
}

void dialog_abort() {
#if defined(__vita__)
    if (g_st.dlg_open && g_st.dlg_state == DialogState::Running) sceNetCheckDialogAbort();
#endif
}

void dialog_end() {
#if defined(__vita__)
    if (!g_st.dlg_open) return;
    sceNetCheckDialogTerm();
    g_st.dlg_open = false;
#endif
}

int dialog_update(void* color_surface, void* depth_surface, void* display_sync, unsigned width, unsigned height,
                  unsigned stride_px, unsigned gxm_color_format) {
#if defined(__vita__)
    SceCommonDialogUpdateParam up{};
    up.renderTarget.colorFormat = (SceGxmColorFormat)gxm_color_format;
    up.renderTarget.surfaceType = SCE_GXM_COLOR_SURFACE_LINEAR;
    up.renderTarget.width = width;
    up.renderTarget.height = height;
    up.renderTarget.strideInPixels = stride_px;
    up.renderTarget.colorSurfaceData = color_surface;
    up.renderTarget.depthSurfaceData = depth_surface;
    up.displaySyncObject = static_cast<SceGxmSyncObject*>(display_sync);
    return sceCommonDialogUpdate(&up);
#else
    (void)color_surface;
    (void)depth_surface;
    (void)display_sync;
    (void)width;
    (void)height;
    (void)stride_px;
    (void)gxm_color_format;
    return 0;
#endif
}

bool cell_connected() {
#if defined(__vita__)
    if (g_st.level < LVL_CTL) return false;
    int st = 0;
    const int rc = sceNetCtlAdhocGetState(&st);
    return rc >= 0 && st == SCE_NETCTL_STATE_CONNECTED;
#else
    return false;
#endif
}

void cell_disconnect() {
#if defined(__vita__)
    LockGuard guard;
    if (g_st.level >= LVL_CTL) {
        sceNetCtlAdhocDisconnect();
        g_st.cell_joined = false;
        g_st.status = Status::Ready;
        g_st.stage = "ready";
    }
#endif
}

// ---------------------------------------------------------------------------------------------------- Peers & PDP

bool local_mac(uint8_t out_mac[6]) {
    if (!out_mac) return false;
#if defined(__vita__)
    if (g_st.level < LVL_CTL) return false;
    if (!g_st.has_mac) {
        SceNetEtherAddr me{};
        const int rc = sceNetAdhocctlGetEtherAddr(&me);
        if (rc < 0) {
            g_st.last_sce.store((uint32_t)rc, std::memory_order_relaxed);
            return false;
        }
        if (!(me.data[0] | me.data[1] | me.data[2] | me.data[3] | me.data[4] | me.data[5])) {
            plat::logf("adhoc: WARNING: local ad hoc MAC address is all zero");
        }
        memcpy(g_st.mac, me.data, 6);
        g_st.has_mac = true;
    }
    memcpy(out_mac, g_st.mac, 6);
    return true;
#else
    memset(out_mac, 0, 6);
    return false;
#endif
}

int peers(PeerInfo* out, int max_peers) {
#if defined(__vita__)
    return query_peers_locked(out, max_peers);
#else
    (void)out;
    (void)max_peers;
    return 0;
#endif
}

int pdp_create(uint16_t port, uint32_t buf_bytes) {
#if defined(__vita__)
    LockGuard guard;
    if (g_st.level < LVL_CTL) return -1;
    uint8_t my_mac[6]{};
    if (!local_mac(my_mac)) return -1;
    SceNetEtherAddr saddr{};
    memcpy(saddr.data, my_mac, 6);
    const uint32_t bsz = buf_bytes > 0 ? buf_bytes : 65536u;
    const int rc = sceNetAdhocPdpCreate(&saddr, (SceUShort16)port, bsz, 0);
    if (rc < 0) {
        g_st.last_sce.store((uint32_t)rc, std::memory_order_relaxed);
        return -1;
    }
    track_pdp(rc);
    return rc;
#else
    (void)port;
    (void)buf_bytes;
    return -1;
#endif
}

void pdp_delete(int pdp_id) {
#if defined(__vita__)
    if (pdp_id < 0) return;
    LockGuard guard;
    sceNetAdhocPdpDelete(pdp_id, 0);
    untrack_pdp(pdp_id);
#else
    (void)pdp_id;
#endif
}

int pdp_send(int pdp_id, const uint8_t dst_mac[6], uint16_t dst_port, const void* data, int len, bool nonblock) {
#if defined(__vita__)
    if (pdp_id < 0 || !dst_mac || !data || len <= 0 || len > (int)kMaxPdpPayload) return -1;
    SceNetEtherAddr dst{};
    memcpy(dst.data, dst_mac, 6);
    const int flags = nonblock ? SCE_NET_ADHOC_F_NONBLOCK : 0;
    const int rc = sceNetAdhocPdpSend(pdp_id, &dst, (SceUShort16)dst_port, data, len, 0, flags);
    if (rc >= 0) {
        g_st.tx_pkts.fetch_add(1, std::memory_order_relaxed);
        return 0;
    }
    if ((unsigned)rc == (unsigned)SCE_ERROR_NET_ADHOC_WOULD_BLOCK) {
        g_st.tx_would_block.fetch_add(1, std::memory_order_relaxed);
        return 1;
    }
    g_st.tx_fail.fetch_add(1, std::memory_order_relaxed);
    g_st.last_sce.store((uint32_t)rc, std::memory_order_relaxed);
    return -1;
#else
    (void)pdp_id;
    (void)dst_mac;
    (void)dst_port;
    (void)data;
    (void)len;
    (void)nonblock;
    return -1;
#endif
}

int pdp_broadcast(int pdp_id, uint16_t dst_port, const void* data, int len) {
#if defined(__vita__)
    static constexpr uint8_t kBcastMac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    if (pdp_id < 0 || !data || len <= 0) return -1;
    g_st.bcast_calls.fetch_add(1, std::memory_order_relaxed);
    int rc = pdp_send(pdp_id, kBcastMac, dst_port, data, len, true);

    PeerInfo list[kMaxPeers];
    const int n = query_peers_locked(list, kMaxPeers);
    uint8_t self[6]{};
    const bool have_self = local_mac(self);
    for (int i = 0; i < n; i++) {
        if (have_self && memcmp(list[i].mac, self, 6) == 0) continue;
        if (memcmp(list[i].mac, kBcastMac, 6) == 0) continue;
        if (pdp_send(pdp_id, list[i].mac, dst_port, data, len, true) >= 0) {
            g_st.bcast_unicast.fetch_add(1, std::memory_order_relaxed);
        }
    }
    return rc < 0 ? -1 : 0;
#else
    (void)pdp_id;
    (void)dst_port;
    (void)data;
    (void)len;
    return -1;
#endif
}

int pdp_recv(int pdp_id, uint8_t src_mac[6], uint16_t* src_port, void* buf, int* len, uint32_t timeout_us,
             bool nonblock) {
#if defined(__vita__)
    if (pdp_id < 0 || !buf || !len || *len <= 0) return -1;
    const int cap = *len;
    SceNetEtherAddr src{};
    SceUShort16 sport = 0;
    int rx_len = cap;
    const int flags = nonblock ? SCE_NET_ADHOC_F_NONBLOCK : 0;
    const int rc = sceNetAdhocPdpRecv(pdp_id, &src, &sport, buf, &rx_len, timeout_us, flags);
    if (rc >= 0) {
        g_st.rx_err_run.store(0, std::memory_order_relaxed);
        // VitAdhoc H1 guard: PSP/Vita writes byte count to *len (or returns >0 if *len untouched).
        if (rc > 0 && rc < cap && rx_len == cap) rx_len = rc;
        if (rx_len <= 0 || rx_len > cap) {
            *len = 0;
            return 0;
        }
        if (src_mac) memcpy(src_mac, src.data, 6);
        if (src_port) *src_port = (uint16_t)sport;
        *len = rx_len;
        g_st.rx_pkts.fetch_add(1, std::memory_order_relaxed);
        return rx_len;
    }
    if ((unsigned)rc == (unsigned)SCE_ERROR_NET_ADHOC_WOULD_BLOCK ||
        (unsigned)rc == (unsigned)SCE_ERROR_NET_ADHOC_TIMEOUT) {
        g_st.rx_err_run.store(0, std::memory_order_relaxed);
        *len = 0;
        return 0;
    }
    g_st.rx_err.fetch_add(1, std::memory_order_relaxed);
    g_st.last_sce.store((uint32_t)rc, std::memory_order_relaxed);
    const uint32_t err_run = g_st.rx_err_run.fetch_add(1, std::memory_order_relaxed) + 1;
    if (err_run == 1) {
        plat::logf("adhoc: PdpRecv unexpected error 0x%08X (tolerating transient errors)", (unsigned)rc);
    }
    *len = 0;
    return err_run >= 5 ? -1 : 0;
#else
    (void)pdp_id;
    (void)src_mac;
    (void)src_port;
    (void)buf;
    (void)timeout_us;
    (void)nonblock;
    if (len) *len = 0;
    return 0;
#endif
}

// ---------------------------------------------------------------------------------------------------- SceNetAdhocMatching

bool matching_init(uint32_t pool_bytes) {
#if defined(__vita__)
    LockGuard guard;
    if (g_st.level < LVL_CTL) return false;
    if (g_st.matching_ours) return true;

    if (sceSysmoduleIsLoaded(SCE_SYSMODULE_NET_ADHOC_MATCHING) != SCE_SYSMODULE_LOADED) {
        const int rc = sceSysmoduleLoadModule(SCE_SYSMODULE_NET_ADHOC_MATCHING);
        if (rc < 0) {
            g_st.last_sce.store((uint32_t)rc, std::memory_order_relaxed);
            return false;
        }
        g_st.mod_matching_ours = true;
    }

    const uint32_t sz = pool_bytes > 0 ? pool_bytes : (64u * 1024u);
    g_st.matching_pool = malloc(sz);
    if (!g_st.matching_pool) return false;

    const int rc = sceNetAdhocMatchingInit(sz, g_st.matching_pool);
    if (rc < 0 && (unsigned)rc != (unsigned)SCE_NET_ADHOC_MATCHING_ERROR_ALREADY_INITIALIZED) {
        g_st.last_sce.store((uint32_t)rc, std::memory_order_relaxed);
        free(g_st.matching_pool);
        g_st.matching_pool = nullptr;
        return false;
    }
    g_st.matching_ours = (rc >= 0);
    return true;
#else
    (void)pool_bytes;
    return false;
#endif
}

void matching_term() {
#if defined(__vita__)
    LockGuard guard;
    for (MatchingSlot& s : g_st.matching_slots) {
        if (s.id >= 0) {
            const int mid = s.id;
            if (g_slots_lock) plat::mutex_lock(g_slots_lock);
            s.id = -1;
            s.cb = nullptr;
            s.user = nullptr;
            if (g_slots_lock) plat::mutex_unlock(g_slots_lock);
            soft_teardown("sceNetAdhocMatchingStop", [&] { return sceNetAdhocMatchingStop(mid); });
            soft_teardown("sceNetAdhocMatchingDelete", [&] { return sceNetAdhocMatchingDelete(mid); });
        }
    }
    if (g_st.matching_ours) {
        soft_teardown("sceNetAdhocMatchingTerm", [] { return sceNetAdhocMatchingTerm(); });
        g_st.matching_ours = false;
    }
    free(g_st.matching_pool);
    g_st.matching_pool = nullptr;
    if (g_st.mod_matching_ours) {
        soft_teardown("sceSysmoduleUnloadModule(ADHOC_MATCHING)",
                      [] { return sceSysmoduleUnloadModule(SCE_SYSMODULE_NET_ADHOC_MATCHING); });
        g_st.mod_matching_ours = false;
    }
#endif
}

int matching_create(MatchingMode mode, int max_members, uint16_t port, int rx_buf_len, uint32_t hello_interval_us,
                    uint32_t keep_alive_interval_us, int retry_count, uint32_t rexmt_interval_us,
                    MatchingHandler cb, void* user) {
#if defined(__vita__)
    LockGuard guard;
    int free_idx = -1;
    for (int i = 0; i < kMaxMatchingSlots; i++) {
        if (g_st.matching_slots[i].id < 0) {
            free_idx = i;
            break;
        }
    }
    if (free_idx < 0) return -1;

    const SceNetAdhocMatchingMode m = static_cast<SceNetAdhocMatchingMode>(mode);
    const int id = sceNetAdhocMatchingCreate(m, max_members, (SceUShort16)port, rx_buf_len, hello_interval_us,
                                             keep_alive_interval_us, retry_count, rexmt_interval_us,
                                             cb ? &matching_trampoline : nullptr);
    if (id < 0) {
        g_st.last_sce.store((uint32_t)id, std::memory_order_relaxed);
        return -1;
    }
    if (g_slots_lock) plat::mutex_lock(g_slots_lock);
    g_st.matching_slots[free_idx] = MatchingSlot{id, cb, user};
    if (g_slots_lock) plat::mutex_unlock(g_slots_lock);
    return id;
#else
    (void)mode;
    (void)max_members;
    (void)port;
    (void)rx_buf_len;
    (void)hello_interval_us;
    (void)keep_alive_interval_us;
    (void)retry_count;
    (void)rexmt_interval_us;
    (void)cb;
    (void)user;
    return -1;
#endif
}

bool matching_start(int id, int thread_prio, int stack_bytes, int cpu_mask, int hello_opt_len,
                    const void* hello_opt) {
#if defined(__vita__)
    if (id < 0) return false;
    const int rc = sceNetAdhocMatchingStart(id, thread_prio, stack_bytes, cpu_mask, hello_opt_len,
                                            const_cast<void*>(hello_opt));
    if (rc < 0) {
        g_st.last_sce.store((uint32_t)rc, std::memory_order_relaxed);
        return false;
    }
    return true;
#else
    (void)id;
    (void)thread_prio;
    (void)stack_bytes;
    (void)cpu_mask;
    (void)hello_opt_len;
    (void)hello_opt;
    return false;
#endif
}

void matching_stop(int id) {
#if defined(__vita__)
    if (id >= 0) sceNetAdhocMatchingStop(id);
#else
    (void)id;
#endif
}

void matching_delete(int id) {
#if defined(__vita__)
    if (id < 0) return;
    LockGuard guard;
    if (g_slots_lock) plat::mutex_lock(g_slots_lock);
    for (MatchingSlot& s : g_st.matching_slots) {
        if (s.id == id) {
            s.id = -1;
            s.cb = nullptr;
            s.user = nullptr;
        }
    }
    if (g_slots_lock) plat::mutex_unlock(g_slots_lock);
    sceNetAdhocMatchingDelete(id);
#else
    (void)id;
#endif
}

int matching_get_members(int id, uint32_t* out_ipv4, int max_members) {
#if defined(__vita__)
    if (id < 0 || max_members <= 0) return -1;
    SceNetAdhocMatchingMember buf[kMaxPeers]{};
    unsigned int count = (unsigned int)(max_members < kMaxPeers ? max_members : kMaxPeers);
    const int rc = sceNetAdhocMatchingGetMembers(id, &count, buf);
    if (rc < 0) {
        g_st.last_sce.store((uint32_t)rc, std::memory_order_relaxed);
        return -1;
    }
    const int n = (int)(count < (unsigned int)max_members ? count : (unsigned int)max_members);
    if (out_ipv4) {
        for (int i = 0; i < n; i++) out_ipv4[i] = (uint32_t)buf[i].addr.s_addr;
    }
    return n;
#else
    (void)id;
    (void)out_ipv4;
    (void)max_members;
    return 0;
#endif
}

bool matching_select_target(int id, uint32_t target_ipv4, int opt_len, const void* opt) {
#if defined(__vita__)
    if (id < 0) return false;
    SceNetInAddr addr{};
    addr.s_addr = target_ipv4;
    const int rc = sceNetAdhocMatchingSelectTarget(id, &addr, opt_len, const_cast<void*>(opt));
    if (rc < 0) {
        g_st.last_sce.store((uint32_t)rc, std::memory_order_relaxed);
        return false;
    }
    return true;
#else
    (void)id;
    (void)target_ipv4;
    (void)opt_len;
    (void)opt;
    return false;
#endif
}

bool matching_send_data(int id, uint32_t target_ipv4, int data_len, const void* data) {
#if defined(__vita__)
    if (id < 0 || !data || data_len <= 0) return false;
    SceNetInAddr addr{};
    addr.s_addr = target_ipv4;
    const int rc = sceNetAdhocMatchingSendData(id, &addr, data_len, const_cast<void*>(data));
    if (rc < 0) {
        g_st.last_sce.store((uint32_t)rc, std::memory_order_relaxed);
        return false;
    }
    return true;
#else
    (void)id;
    (void)target_ipv4;
    (void)data_len;
    (void)data;
    return false;
#endif
}

PortableKitOps portablekit_ops() {
    PortableKitOps ops;
    ops.is_ready = &ops_is_ready;
    ops.local_mac = &local_mac;
    ops.peers = &peers;
    ops.pdp_create = &pdp_create;
    ops.pdp_delete = &pdp_delete;
    ops.pdp_send = &pdp_send;
    ops.pdp_broadcast = &pdp_broadcast;
    ops.pdp_recv = &pdp_recv;
    return ops;
}

}  // namespace app::adhoc
