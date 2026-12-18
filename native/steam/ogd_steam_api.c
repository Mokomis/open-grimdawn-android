/* Isolated Steamworks API (steam_api.dll) HLE stubs for the Steam Edition build. */
#include "rt.h"
#include "../runtime/ogd_fast_matmul.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define A(i) rt_arg(ctx, (i))
#define RET(v) (ctx->eax = (uint32_t)(v))
#define RET64(v) do { \
    uint64_t r64_ = (uint64_t)(v); \
    ctx->eax = (uint32_t)r64_; \
    ctx->edx = (uint32_t)(r64_ >> 32); \
} while (0)

static uint32_t steam_iface_generic, steam_iface_utils, steam_iface_client, steam_iface_mm_servers;
static uint32_t steam_iface_user, steam_iface_friends, steam_iface_apps, steam_iface_controller;
static uint32_t steam_iface_userstats, steam_iface_remotestorage, steam_iface_networking;

static uint32_t steam_guest_cstr(const char *s)
{
    if (!s) return 0;
    size_t n = strlen(s) + 1;
    uint32_t p = rt_heap_alloc((uint32_t)n, 0);
    if (p) memcpy(rt_ptr(p), s, n);
    return p;
}

static void steam_noop(X86Ctx *ctx) { (void)ctx; }
static void steam_ret0(X86Ctx *ctx) { (void)ctx; RET(0); }
static void steam_ret1(X86Ctx *ctx) { (void)ctx; RET(1); }
static void steam_ret64_0(X86Ctx *ctx) { (void)ctx; RET64(0); }
static void steam_get_appid(X86Ctx *ctx) { (void)ctx; RET(219990u); }

static void steam_utils_api_completed(X86Ctx *ctx)
{
    if (A(2)) st8(A(2), 0);
    RET(0);
}

static void steam_net_is_avail(X86Ctx *ctx)
{
    if (A(0)) st32(A(0), 0);
    RET(0);
}

static void steam_friends_get_by_index(X86Ctx *ctx)
{
    uint32_t sret = A(0);
    if (sret) st64(sret, 0);
    RET(sret);
}

static void steam_ret_empty_cstr(X86Ctx *ctx)
{
    static uint32_t s;
    (void)ctx;
    if (!s) s = steam_guest_cstr("");
    RET(s);
}

static void steam_us_get_stat(X86Ctx *ctx)
{
    if (A(1)) st32(A(1), 0);
    RET(0);
}

static void steam_us_get_ach(X86Ctx *ctx)
{
    if (A(1)) st8(A(1), 0);
    RET(0);
}

static void steam_us_get_ach_time(X86Ctx *ctx)
{
    if (A(1)) st8(A(1), 0);
    if (A(2)) st32(A(2), 0);
    RET(0);
}

static void steam_rs_get_quota(X86Ctx *ctx)
{
    (void)ctx;
    RET(0);
}

static void steam_rs_file_write(X86Ctx *ctx)
{
    rt_log("steam_api: RemoteStorage::FileWrite(\"%s\", %u) -> 0 (cloud disabled)", rt_str(A(0)), A(2));
    RET(0);
}

static void steam_ctrl_analog_data(X86Ctx *ctx)
{
    uint32_t sret = A(0);
    if (sret) memset(rt_ptr(sret), 0, 12);
    RET(sret);
}

static void steam_apps_english(X86Ctx *ctx)
{
    static uint32_t s;
    (void)ctx;
    if (!s) s = steam_guest_cstr("english");
    RET(s);
}

static void steam_user_get_steamid(X86Ctx *ctx)
{
    uint32_t sret = A(0);
    if (sret) st64(sret, 0x0110000100000001ULL);
    RET(sret);
}

static void steam_friends_get_name(X86Ctx *ctx)
{
    static uint32_t nm;
    (void)ctx;
    if (!nm) nm = steam_guest_cstr("Player");
    RET(nm);
}

static uint32_t make_steam_vtbl(const char *tag, uint32_t nslots,
                                const HleDef *overrides, size_t noverrides)
{
    uint32_t def_fn = rt_hle_thunk("steam_api.dll", "__steam_ret0_0");
    uint32_t vtbl = rt_heap_alloc(nslots * 4u, 1);
    for (uint32_t i = 0; i < nslots; i++)
        st32(vtbl + i * 4u, def_fn);
    if (overrides && noverrides) {
        rt_hle_register(overrides, noverrides);
        for (size_t k = 0; k < noverrides; k++) {
            uint32_t slot = (uint32_t)strtoul(overrides[k].name + strlen(tag), NULL, 10);
            if (slot < nslots)
                st32(vtbl + slot * 4u, rt_hle_thunk(overrides[k].dll, overrides[k].name));
        }
    }
    uint32_t obj = rt_heap_alloc(16, 1);
    st32(obj, vtbl);
    return obj;
}

typedef struct {
    uint32_t req;
    uint32_t resp;
    int pending;
} SteamMmReq;

static SteamMmReq g_mm_reqs[8];
static uint32_t g_mm_next_req;

static uint32_t mm_queue_req(uint32_t resp)
{
    uint32_t req = ++g_mm_next_req;
    if (!req) req = ++g_mm_next_req;
    for (int i = 0; i < 8; ++i) {
        if (!g_mm_reqs[i].pending) {
            g_mm_reqs[i].req = req;
            g_mm_reqs[i].resp = resp;
            g_mm_reqs[i].pending = 1;
            return req;
        }
    }
    g_mm_reqs[0].req = req;
    g_mm_reqs[0].resp = resp;
    g_mm_reqs[0].pending = 1;
    return req;
}

static void steam_mm_req_list(X86Ctx *ctx)
{
    uint32_t resp = A(3);
    RET(mm_queue_req(resp));
}

static void steam_mm_req_lan(X86Ctx *ctx)
{
    uint32_t resp = A(1);
    RET(mm_queue_req(resp));
}

static void steam_mm_cancel(X86Ctx *ctx)
{
    uint32_t req = A(0);
    for (int i = 0; i < 8; ++i) {
        if (g_mm_reqs[i].req == req) g_mm_reqs[i].pending = 0;
    }
    RET(0);
}

static void steam_mm_is_refreshing(X86Ctx *ctx)
{
    uint32_t req = A(0);
    int p = 0;
    for (int i = 0; i < 8; ++i) {
        if (g_mm_reqs[i].pending && g_mm_reqs[i].req == req) { p = 1; break; }
    }
    RET(p);
}

static void steam_run_callbacks(X86Ctx *ctx)
{
    for (int i = 0; i < 8; ++i) {
        if (!g_mm_reqs[i].pending) continue;
        uint32_t req = g_mm_reqs[i].req;
        uint32_t resp = g_mm_reqs[i].resp;
        g_mm_reqs[i].pending = 0;
        if (resp >= 0x10000u && resp < 0xE0000000u) {
            uint32_t vtbl = ld32(resp);
            if (vtbl >= 0x10000u && vtbl < 0xE0000000u) {
                uint32_t fn = ld32(vtbl + 8u); /* RefreshComplete(HServerListRequest, EMatchMakingServerResponse) */
                if (fn >= 0x10000u) {
                    X86Ctx saved = *ctx;
                    ctx->ecx = resp;
                    uint32_t args[2] = {req, 0u};
                    rt_call(ctx, fn, 2, args);
                    *ctx = saved;
                }
            }
        }
    }
}

static void init_steam_ifaces(void)
{
    if (steam_iface_generic) return;
    static const HleDef base_defs[] = {
        {"steam_api.dll", "__steam_ret0_0", steam_ret0, 0},
    };
    rt_hle_register(base_defs, 1);
    steam_iface_generic = make_steam_vtbl("__sg_", 64, NULL, 0);

    static const HleDef utils_defs[] = {
        {"steam_api.dll", "__su_6",  steam_utils_api_completed, 3}, /* IsAPICallCompleted */
        {"steam_api.dll", "__su_9",  steam_get_appid,           0}, /* GetAppID() */
        {"steam_api.dll", "__su_27", steam_ret0,                2}, /* ShowGamepadTextInput / SetOverlay */
    };
    steam_iface_utils = make_steam_vtbl("__su_", 64, utils_defs, sizeof(utils_defs) / sizeof(*utils_defs));

    static const HleDef client_defs[] = {
        {"steam_api.dll", "__sc_22", steam_ret0, 1}, /* SetWarningMessageHook(fn) */
    };
    steam_iface_client = make_steam_vtbl("__sc_", 64, client_defs, sizeof(client_defs) / sizeof(*client_defs));

    static const HleDef mm_defs[] = {
        {"steam_api.dll", "__smm_0",  steam_mm_req_list,      4}, /* RequestInternetServerList */
        {"steam_api.dll", "__smm_1",  steam_mm_req_lan,       2}, /* RequestLANServerList */
        {"steam_api.dll", "__smm_2",  steam_mm_req_list,      4}, /* RequestFriendsServerList */
        {"steam_api.dll", "__smm_3",  steam_mm_req_list,      4}, /* RequestFavoritesServerList */
        {"steam_api.dll", "__smm_4",  steam_mm_req_list,      4}, /* RequestHistoryServerList */
        {"steam_api.dll", "__smm_5",  steam_mm_req_list,      4}, /* RequestSpectatorServerList */
        {"steam_api.dll", "__smm_6",  steam_mm_cancel,        1}, /* ReleaseRequest */
        {"steam_api.dll", "__smm_7",  steam_ret0,             2}, /* GetServerDetails */
        {"steam_api.dll", "__smm_8",  steam_mm_cancel,        1}, /* CancelQuery */
        {"steam_api.dll", "__smm_9",  steam_ret0,             1}, /* RefreshQuery */
        {"steam_api.dll", "__smm_10", steam_mm_is_refreshing, 1}, /* IsRefreshing */
        {"steam_api.dll", "__smm_11", steam_ret0,             1}, /* GetServerCount */
        {"steam_api.dll", "__smm_12", steam_ret0,             2}, /* RefreshServer */
        {"steam_api.dll", "__smm_13", steam_ret0,             3}, /* PingServer */
        {"steam_api.dll", "__smm_14", steam_ret0,             3}, /* PlayerDetails */
        {"steam_api.dll", "__smm_15", steam_ret0,             3}, /* ServerRules */
        {"steam_api.dll", "__smm_16", steam_ret0,             1}, /* CancelServerQuery */
    };
    steam_iface_mm_servers = make_steam_vtbl("__smm_", 32, mm_defs, sizeof(mm_defs) / sizeof(*mm_defs));

    static const HleDef user_defs[] = {
        {"steam_api.dll", "__suser_1", steam_ret1, 0},             /* BLoggedOn */
        {"steam_api.dll", "__suser_2", steam_user_get_steamid, 1}, /* GetSteamID(sret) */
    };
    steam_iface_user = make_steam_vtbl("__suser_", 32, user_defs, sizeof(user_defs) / sizeof(*user_defs));

    static const HleDef friends_defs[] = {
        {"steam_api.dll", "__sf_0",  steam_friends_get_name,     0}, /* GetPersonaName */
        {"steam_api.dll", "__sf_1",  steam_ret64_0,              1}, /* SetPersonaName */
        {"steam_api.dll", "__sf_2",  steam_ret0,                 0}, /* GetPersonaState */
        {"steam_api.dll", "__sf_3",  steam_ret0,                 1}, /* GetFriendCount(iFriendFlags) */
        {"steam_api.dll", "__sf_4",  steam_friends_get_by_index, 3}, /* GetFriendByIndex(sret, iFriend, iFlags) */
        {"steam_api.dll", "__sf_5",  steam_ret0,                 2}, /* GetFriendRelationship(CSteamID) */
        {"steam_api.dll", "__sf_6",  steam_ret0,                 2}, /* GetFriendPersonaState(CSteamID) */
        {"steam_api.dll", "__sf_7",  steam_ret_empty_cstr,       2}, /* GetFriendPersonaName(CSteamID) */
        {"steam_api.dll", "__sf_8",  steam_ret0,                 3}, /* GetFriendGamePlayed(CSteamID, out*) */
        {"steam_api.dll", "__sf_9",  steam_ret_empty_cstr,       3}, /* GetFriendPersonaNameHistory(CSteamID, idx) */
        {"steam_api.dll", "__sf_10", steam_ret0,                 2}, /* GetFriendSteamLevel(CSteamID) */
        {"steam_api.dll", "__sf_11", steam_ret_empty_cstr,       2}, /* GetPlayerNickname(CSteamID) */
        {"steam_api.dll", "__sf_24", steam_ret0,                 1}, /* ActivateGameOverlay */
        {"steam_api.dll", "__sf_25", steam_ret0,                 3}, /* ActivateGameOverlayToUser */
        {"steam_api.dll", "__sf_26", steam_ret0,                 2}, /* ActivateGameOverlayToWebPage */
        {"steam_api.dll", "__sf_27", steam_ret0,                 2}, /* ActivateGameOverlayToStore */
        {"steam_api.dll", "__sf_28", steam_ret0,                 1}, /* ActivateGameOverlay / SetPlayedWith */
        {"steam_api.dll", "__sf_29", steam_ret0,                 2}, /* ActivateGameOverlayInviteDialog */
        {"steam_api.dll", "__sf_30", steam_ret0,                 2}, /* GetSmallFriendAvatar */
        {"steam_api.dll", "__sf_31", steam_ret0,                 2}, /* GetMediumFriendAvatar */
        {"steam_api.dll", "__sf_32", steam_ret0,                 2}, /* GetLargeFriendAvatar */
        {"steam_api.dll", "__sf_33", steam_ret0,                 2},
        {"steam_api.dll", "__sf_34", steam_ret0,                 2},
        {"steam_api.dll", "__sf_35", steam_ret0,                 2},
        {"steam_api.dll", "__sf_42", steam_ret0,                 2}, /* SetRichPresence */
        {"steam_api.dll", "__sf_43", steam_ret0,                 0}, /* ClearRichPresence */
    };
    steam_iface_friends = make_steam_vtbl("__sf_", 64, friends_defs, sizeof(friends_defs) / sizeof(*friends_defs));

    static const HleDef net_defs[] = {
        {"steam_api.dll", "__sn_0", steam_ret0,         6}, /* SendP2PPacket */
        {"steam_api.dll", "__sn_1", steam_net_is_avail, 2}, /* IsP2PPacketAvailable */
        {"steam_api.dll", "__sn_2", steam_ret0,         5}, /* ReadP2PPacket */
        {"steam_api.dll", "__sn_3", steam_ret0,         2}, /* AcceptP2PSessionWithUser */
        {"steam_api.dll", "__sn_4", steam_ret0,         2}, /* CloseP2PSessionWithUser */
        {"steam_api.dll", "__sn_5", steam_ret0,         3}, /* CloseP2PChannelWithUser */
        {"steam_api.dll", "__sn_6", steam_ret0,         3}, /* GetP2PSessionState */
        {"steam_api.dll", "__sn_7", steam_ret0,         1}, /* AllowP2PPacketRelay */
    };
    steam_iface_networking = make_steam_vtbl("__sn_", 32, net_defs, sizeof(net_defs) / sizeof(*net_defs));

    static const HleDef apps_defs[] = {
        {"steam_api.dll", "__sa_0",  steam_ret1,         0}, /* BIsSubscribed */
        {"steam_api.dll", "__sa_1",  steam_ret0,         0}, /* BIsLowViolence */
        {"steam_api.dll", "__sa_2",  steam_ret0,         0}, /* BIsCybercafe */
        {"steam_api.dll", "__sa_3",  steam_ret0,         0}, /* BIsVACBanned */
        {"steam_api.dll", "__sa_4",  steam_apps_english, 0}, /* GetCurrentGameLanguage */
        {"steam_api.dll", "__sa_5",  steam_apps_english, 0}, /* GetAvailableGameLanguages */
        {"steam_api.dll", "__sa_6",  steam_ret1,         1}, /* BIsSubscribedApp */
        {"steam_api.dll", "__sa_7",  steam_ret0,         1}, /* BIsDlcInstalled */
        {"steam_api.dll", "__sa_8",  steam_ret0,         1}, /* GetEarliestPurchaseUnixTime */
        {"steam_api.dll", "__sa_10", steam_ret0,         0}, /* GetDLCCount */
        {"steam_api.dll", "__sa_11", steam_ret0,         5}, /* BGetDLCDataByIndex */
        {"steam_api.dll", "__sa_19", steam_ret0,         3}, /* GetAppInstallDir */
    };
    steam_iface_apps = make_steam_vtbl("__sa_", 64, apps_defs, sizeof(apps_defs) / sizeof(*apps_defs));

    static const HleDef ctrl_defs[] = {
        {"steam_api.dll", "__sctrl_0",  steam_ret0,             0}, /* Init */
        {"steam_api.dll", "__sctrl_1",  steam_ret0,             0}, /* Shutdown */
        {"steam_api.dll", "__sctrl_2",  steam_ret0,             0}, /* RunFrame */
        {"steam_api.dll", "__sctrl_3",  steam_ret0,             1}, /* GetConnectedControllers */
        {"steam_api.dll", "__sctrl_4",  steam_ret64_0,          1}, /* GetActionSetHandle */
        {"steam_api.dll", "__sctrl_5",  steam_ret0,             4}, /* ActivateActionSet */
        {"steam_api.dll", "__sctrl_6",  steam_ret64_0,          2}, /* GetCurrentActionSet */
        {"steam_api.dll", "__sctrl_7",  steam_ret0,             4}, /* ActivateActionSetLayer */
        {"steam_api.dll", "__sctrl_8",  steam_ret0,             4}, /* DeactivateActionSetLayer */
        {"steam_api.dll", "__sctrl_9",  steam_ret0,             2}, /* DeactivateAllActionSetLayers */
        {"steam_api.dll", "__sctrl_10", steam_ret0,             3}, /* GetActiveActionSetLayers */
        {"steam_api.dll", "__sctrl_11", steam_ret64_0,          1}, /* GetDigitalActionHandle */
        {"steam_api.dll", "__sctrl_12", steam_ret0,             4}, /* GetDigitalActionData */
        {"steam_api.dll", "__sctrl_13", steam_ret0,             7}, /* GetDigitalActionOrigins */
        {"steam_api.dll", "__sctrl_14", steam_ret64_0,          1}, /* GetAnalogActionHandle */
        {"steam_api.dll", "__sctrl_15", steam_ctrl_analog_data, 5}, /* GetAnalogActionData */
        {"steam_api.dll", "__sctrl_16", steam_ret0,             7}, /* GetAnalogActionOrigins */
        {"steam_api.dll", "__sctrl_17", steam_ret0,             1},
        {"steam_api.dll", "__sctrl_18", steam_ret0,             1},
        {"steam_api.dll", "__sctrl_19", steam_ret0,             4},
        {"steam_api.dll", "__sctrl_25", steam_ret0,             2},
        {"steam_api.dll", "__sctrl_26", steam_ret0,             2},
        {"steam_api.dll", "__sctrl_27", steam_ret0,             1},
        {"steam_api.dll", "__sctrl_28", steam_ret0,             2},
    };
    steam_iface_controller = make_steam_vtbl("__sctrl_", 64, ctrl_defs, sizeof(ctrl_defs) / sizeof(*ctrl_defs));

    static const HleDef userstats_defs[] = {
        {"steam_api.dll", "__sus_0",  steam_us_get_stat,     2}, /* GetStat(int32*) */
        {"steam_api.dll", "__sus_1",  steam_us_get_stat,     2}, /* GetStat(float*) */
        {"steam_api.dll", "__sus_2",  steam_ret0,            2}, /* SetStat(int32) */
        {"steam_api.dll", "__sus_3",  steam_ret0,            2}, /* SetStat(float) */
        {"steam_api.dll", "__sus_4",  steam_ret0,            4}, /* UpdateAvgRateStat */
        {"steam_api.dll", "__sus_5",  steam_us_get_ach,      2}, /* GetAchievement */
        {"steam_api.dll", "__sus_6",  steam_ret1,            1}, /* SetAchievement */
        {"steam_api.dll", "__sus_7",  steam_ret1,            1}, /* ClearAchievement */
        {"steam_api.dll", "__sus_8",  steam_us_get_ach_time, 3}, /* GetAchievementAndUnlockTime */
        {"steam_api.dll", "__sus_9",  steam_ret1,            0}, /* StoreStats */
        {"steam_api.dll", "__sus_10", steam_ret0,            1}, /* GetAchievementIcon */
        {"steam_api.dll", "__sus_11", steam_ret_empty_cstr,  2}, /* GetAchievementDisplayAttribute */
        {"steam_api.dll", "__sus_12", steam_ret0,            3}, /* IndicateAchievementProgress */
        {"steam_api.dll", "__sus_13", steam_ret0,            0}, /* GetNumAchievements */
        {"steam_api.dll", "__sus_14", steam_ret_empty_cstr,  1}, /* GetAchievementName */
        {"steam_api.dll", "__sus_15", steam_ret64_0,         2}, /* RequestUserStats */
        {"steam_api.dll", "__sus_20", steam_ret0,            1}, /* ResetAllStats */
    };
    steam_iface_userstats = make_steam_vtbl("__sus_", 64, userstats_defs, sizeof(userstats_defs) / sizeof(*userstats_defs));

    static const HleDef rs_defs[] = {
        {"steam_api.dll", "__srs_0",  steam_rs_file_write,  3}, /* FileWrite */
        {"steam_api.dll", "__srs_1",  steam_ret0,           3}, /* FileRead */
        {"steam_api.dll", "__srs_2",  steam_ret64_0,        3}, /* FileWriteAsync */
        {"steam_api.dll", "__srs_3",  steam_ret64_0,        3}, /* FileReadAsync */
        {"steam_api.dll", "__srs_4",  steam_ret0,           4}, /* FileReadAsyncComplete */
        {"steam_api.dll", "__srs_5",  steam_ret0,           1}, /* FileForget */
        {"steam_api.dll", "__srs_6",  steam_ret0,           1}, /* FileDelete */
        {"steam_api.dll", "__srs_7",  steam_ret64_0,        1}, /* FileShare */
        {"steam_api.dll", "__srs_8",  steam_ret0,           2}, /* SetSyncPlatforms */
        {"steam_api.dll", "__srs_9",  steam_ret64_0,        1}, /* FileWriteStreamOpen */
        {"steam_api.dll", "__srs_10", steam_ret0,           4}, /* FileWriteStreamWriteChunk */
        {"steam_api.dll", "__srs_11", steam_ret0,           2}, /* FileWriteStreamClose */
        {"steam_api.dll", "__srs_12", steam_ret0,           2}, /* FileWriteStreamCancel */
        {"steam_api.dll", "__srs_13", steam_ret0,           1}, /* FileExists */
        {"steam_api.dll", "__srs_14", steam_ret0,           1}, /* FilePersisted */
        {"steam_api.dll", "__srs_15", steam_ret0,           1}, /* GetFileSize */
        {"steam_api.dll", "__srs_16", steam_ret64_0,        1}, /* GetFileTimestamp */
        {"steam_api.dll", "__srs_17", steam_ret0,           1}, /* GetSyncPlatforms */
        {"steam_api.dll", "__srs_18", steam_ret0,           0}, /* GetFileCount */
        {"steam_api.dll", "__srs_19", steam_ret_empty_cstr, 2}, /* GetFileNameAndSize */
        {"steam_api.dll", "__srs_20", steam_rs_get_quota,   2}, /* GetQuota */
        {"steam_api.dll", "__srs_21", steam_ret0,           0}, /* IsCloudEnabledForAccount */
        {"steam_api.dll", "__srs_22", steam_ret0,           0}, /* IsCloudEnabledForApp */
        {"steam_api.dll", "__srs_23", steam_ret0,           1}, /* SetCloudEnabledForApp */
    };
    steam_iface_remotestorage = make_steam_vtbl("__srs_", 64, rs_defs, sizeof(rs_defs) / sizeof(*rs_defs));
}

static uint32_t pick_steam_iface(const char *ver)
{
    init_steam_ifaces();
    if (!ver) return steam_iface_generic;
    rt_log("steam_api: resolve interface \"%s\"", ver);
    if (strstr(ver, "SteamUtils")) return steam_iface_utils;
    if (strstr(ver, "SteamClient")) return steam_iface_client;
    if (strstr(ver, "SteamMatchMakingServers")) return steam_iface_mm_servers;
    if (strstr(ver, "STEAMUSERSTATS_INTERFACE_VERSION") || strstr(ver, "SteamUserStats")) return steam_iface_userstats;
    if (strstr(ver, "STEAMREMOTESTORAGE_INTERFACE_VERSION") || strstr(ver, "SteamRemoteStorage")) return steam_iface_remotestorage;
    if (strstr(ver, "SteamUser0")) return steam_iface_user;
    if (strstr(ver, "SteamFriends")) return steam_iface_friends;
    if (strstr(ver, "SteamNetworking")) return steam_iface_networking;
    if (strstr(ver, "SteamController")) return steam_iface_controller;
    if (strstr(ver, "STEAMAPPS_INTERFACE_VERSION") || strstr(ver, "SteamApps")) return steam_iface_apps;
    return steam_iface_generic;
}

static void steam_init(X86Ctx *ctx)
{
    (void)ctx;
    rt_log("steam_api: SteamInternal_SteamAPI_Init -> 0 (OK)");
    RET(0);
}

static void steam_create_iface(X86Ctx *ctx) { RET(pick_steam_iface(rt_str(A(0)))); }
static void steam_find_user_iface(X86Ctx *ctx) { RET(pick_steam_iface(rt_str(A(1)))); }

static void steam_ctx_init(X86Ctx *ctx)
{
    uint32_t c = A(0);
    if (!c) { RET(0); return; }
    uint32_t init_fn = ld32(c + 0);
    if (ld32(c + 4) == 0 && init_fn) {
        st32(c + 4, 1);
        uint32_t out_ptr = c + 8;
        X86Ctx saved = *ctx;
        rt_call(ctx, init_fn, 1, &out_ptr);
        *ctx = saved;
    }
    RET(c + 8);
}

static const HleDef steam_api_defs[] = {
    /* steam_api (all __cdecl, nargs=0) */
    {"steam_api.dll", "SteamAPI_GetHSteamUser", steam_ret1, 0},
    {"steam_api.dll", "SteamAPI_Init", steam_ret1, 0},
    {"steam_api.dll", "SteamAPI_RegisterCallback", steam_noop, 0},
    {"steam_api.dll", "SteamAPI_RunCallbacks", steam_run_callbacks, 0},
    {"steam_api.dll", "SteamAPI_Shutdown", steam_noop, 0},
    {"steam_api.dll", "SteamAPI_UnregisterCallback", steam_noop, 0},
    {"steam_api.dll", "SteamGameServer_GetHSteamUser", steam_ret0, 0},
    {"steam_api.dll", "SteamGameServer_RunCallbacks", steam_noop, 0},
    {"steam_api.dll", "SteamGameServer_Shutdown", steam_noop, 0},
    {"steam_api.dll", "SteamInternal_ContextInit", steam_ctx_init, 0},
    {"steam_api.dll", "SteamInternal_CreateInterface", steam_create_iface, 0},
    {"steam_api.dll", "SteamInternal_FindOrCreateGameServerInterface", steam_find_user_iface, 0},
    {"steam_api.dll", "SteamInternal_FindOrCreateUserInterface", steam_find_user_iface, 0},
    {"steam_api.dll", "SteamInternal_GameServer_Init", steam_ret1, 0},
    {"steam_api.dll", "SteamInternal_GameServer_Init_V2", steam_ret0, 0},
    {"steam_api.dll", "SteamInternal_SteamAPI_Init", steam_init, 0},
};

void ogd_steam_api_register(void)
{
    rt_hle_register(steam_api_defs, sizeof(steam_api_defs) / sizeof(*steam_api_defs));
}

extern void ogd_notify_editbox_focused(uint32_t ptr);
extern void ogd_notify_editbox_clicked(uint32_t ptr);
extern void __real_f_004C8EF0(X86Ctx *ctx);
extern void __real_f_004C9A80(X86Ctx *ctx);

void __wrap_f_004C8EF0(X86Ctx *ctx)
{
    uint32_t self = ctx->ecx;
    uint32_t ev = lds32(ctx->esp + 4u);
    int is_lbutton = (ev >= 0x10000u && ev < 0xE0000000u && ld32(ev) == 1u);
    __real_f_004C8EF0(ctx);
    if (is_lbutton && self >= 0x10000u && self < 0xE0000000u && ld8(self + 0x1E8u)) {
        ogd_notify_editbox_clicked(self);
    }
}

void __wrap_f_004C9A80(X86Ctx *ctx)
{
    uint32_t self = ctx->ecx;
    if (self >= 0x10000u && self < 0xE0000000u && ld8(self + 0x1E8u)) {
        ogd_notify_editbox_focused(self);
    }
    __real_f_004C9A80(ctx);
}

extern void __real_f_101631A0(X86Ctx *ctx);

/* __fastcall bool AABBvsFrustum(ecx = float aabb[6], edx = Frustum *f) */
void __wrap_f_10222EF0(X86Ctx *ctx)
{
    const float *aabb = (const float *)rt_ptr(ctx->ecx);
    uint32_t frustum = ctx->edx;
    uint32_t n = ld32(frustum);
    if (!n) {
        ctx->eax &= ~0xFFu;
        ctx->esp += 4u;
        return;
    }

    float cx = aabb[0], cy = aabb[1], cz = aabb[2];
    float hx = aabb[3], hy = aabb[4], hz = aabb[5];
    const float *p = (const float *)rt_ptr(frustum + 4u);

    for (uint32_t i = 0; i < n; ++i, p += 4) {
        float nx = p[0], ny = p[1], nz = p[2], d = p[3];
        float px = (nx < 0.0f) ? (cx - hx) : (cx + hx);
        float py = (ny < 0.0f) ? (cy - hy) : (cy + hy);
        float pz = (nz < 0.0f) ? (cz - hz) : (cz + hz);
        if (px * nx + py * ny + pz * nz + d < 0.0f) {
            ctx->eax &= ~0xFFu;
            ctx->esp += 4u;
            return;
        }
    }

    ctx->eax = (ctx->eax & ~0xFFu) | 1u;
    ctx->esp += 4u;
}

/* __thiscall void Resource::EnsureAvailable / TouchFrameTimestamp(ecx = obj) */
void __wrap_f_101631A0(X86Ctx *ctx)
{
    uint32_t esi = ctx->ecx;
    if (__builtin_expect(esi < 0x10000u || esi == 0xFFFFFFFFu, 0)) {
        ctx->eax = 0u;
        ctx->esp += 4u;
        return;
    }
    if (ld32(esi + 0x2Cu) == 2u) {
        uint32_t frame = ld32(ld32(0x10369534u) + 0x42Cu);
        st32(esi + 0x34u, frame);
        st32(esi + 0x38u, frame);
        uint32_t st = ld32(esi + 0x58u);
        if (st == 0u || st == 4u) {
            ctx->eax = st;
            ctx->esp += 4u;
            return;
        }
        uint32_t age = frame - ld32(esi + 0x54u);
        if (age <= 0x3Cu) {
            ctx->eax = age;
            ctx->esp += 4u;
            return;
        }
    }
    __real_f_101631A0(ctx);
}

void __wrap_f_1004E940(X86Ctx *ctx) { ogd_matmul4x4_fast(ctx); }
