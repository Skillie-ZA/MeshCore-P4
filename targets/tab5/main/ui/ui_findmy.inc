// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * ui_findmy.inc - the "Find My" tab.
 *
 * A map of everyone in one private channel (the "group", default name
 * "find-my"). Anyone who transmits on that group is a member. Positions
 * come from four places, newest wins:
 *   - fast-GPS beacons on the group channel (MeshCore SAR / MeshUI format),
 *   - Cairn TEAM group texts (#TEL: and #T:),
 *   - telemetry replies (tap "Request positions", or the optional timer),
 *   - the GPS position in a member's advert.
 * Trails, ages and request results live in RAM only. Nothing goes to the SD
 * card. NVS keeps only the group name, the member key prefixes and the
 * request interval.
 *
 * Beacon wire format (dz0ny/meshcore-sar lib/utils/fast_gps_packet.dart,
 * commit 3c08e150, "16-byte format, aligned with MeshUI firmware"):
 *   DATA_TYPE_DEV (0xFFFF) group datagram on a non-public channel, 16 bytes:
 *   [0] 0x47 'G'  [1..6] sender public-key prefix  [7..10] lat microdeg int32 LE
 *   [11..14] lon microdeg int32 LE  [15] ground speed km/h uint8.
 *   No timestamp: the receiver stamps its own RX time.
 * TEAM location (tmacinc/MeshCore-TEAM) is a normal channel text, not a
 * datagram. "#TEL:" is unpadded Base64 of 11 bytes; "#T:" is unpadded Base64
 * of 11 + ceil(nodeCount/8) bytes. Bytes 0..3 and 4..7 are lat/lon as int32
 * big-endian degrees x 1e7. Stored here as microdegrees (divide by 10).
 * Send cadence is a port of LocationTrackingService (same commit): anchor +
 * dwell motion hysteresis, EMA ground speed, speed-tier intervals, 9 min
 * stationary keepalive, post-RX hold-off. On top of that a 31 s floor
 * between beacons (meshcore-sar 28a9235) keeps airtime low.
 *
 * Included once from ui_shell.cpp, after ui_pages.inc.
 */

#define FM_MAX            32
#define FM_TRAIL          48
#define FM_MAGIC          0x47
#define FM_DTYPE          0xFFFF
#define FM_LEN            16
#define FM_DEFAULT_CH     "find-my"
/* Master relay datagram (same DATA_TYPE_DEV 0xFFFF; SAR apps only parse 16-byte 0x47 frames, so they ignore it):
 * [0] 0x52 'R' [1..6] member key prefix [7..10] lat microdeg int32 LE [11..14] lon [15] speed km/h
 * [16..21] relayer (Master) key prefix [22] fix age in seconds at send time (255 = 255 s or older)
 * Sent only for a radio heard on find-my (its beacon, its channel text, or a relay that radio sent).
 * A key that arrived inside someone else's relay, or a contact added by hand, is not relayed until
 * that radio transmits on find-my. */
#define FM_RMAGIC         0x52
#define FM_RLEN           23
#define FM_RELAY_MIN_S    60   /* at most one relay per member per minute */
#define FM_TX_GAP_S       4    /* spacing between relays / welcome notices */
#define FM_WELCOME_DEF    "Welcome <name> to find-my. By joining you agree your location is shared with this group and may be relayed by the Master. Leave find-my to stop."
#define FM_WT_MAX         150
/* own beacon (SAR / MeshUI cadence) */
#define FM_MIN_GAP_S      31
#define FM_MOVE_THRESH_M  10.0
#define FM_WALK_S         30
#define FM_FAST_S         15
#define FM_VFAST_S        5
#define FM_IDLE_MPS       0.75
#define FM_WALK_MPS       1.8
#define FM_FAST_MPS       4.0
#define FM_STATIONARY_S   540
#define FM_MOVE_RADIUS_M  25.0
#define FM_MOVE_DWELL_MS  15000
#define FM_STOP_DWELL_MS  60000
#define FM_MOVE_EVAL_MS   1000
#define FM_SPEED_GATE_M   5.0
#define FM_SPEED_REBASE_MS 8000
#define FM_SPEED_GLITCH   300.0
#define FM_RX_HOLDOFF_S   5
#define FM_FIX_MAX_AGE_S  20
#define FM_GPS_POLL_S     5
/* Master requests */
#define FM_REQ_GAP_S      4    /* pause between two members in one round */
#define FM_ROUND_GAP_S    60   /* at least 1 min between the end of one round and the next */
#define FM_IVL_MAX_MIN    720
/* map */
#define FM_TILE           256
#define FM_GC             6   /* 1280 px: 5 tiles + 1 scrolled in, on either axis (landscape / portrait) */
#define FM_GR             6
#define FM_ZMIN           5
#define FM_ZMAX           17
#include "sdkconfig.h"
#define FM_HOME_LAT       (CONFIG_MCP4_DEFAULT_LAT_E6 / 1e6)
#define FM_HOME_LON       (CONFIG_MCP4_DEFAULT_LON_E6 / 1e6)

/* Board sizing (Tab5 1280x720 landscape) */
#define FM_FAB            72   /* icon button, touch target */
#define FM_MP_ROW_H       116  /* members row: name 32 + two detail lines 24 */
#define FM_MP_PAD         10
#define FM_MP_DET_FONT    (&g_font_24)
#define FM_FAB_CAP_H      80   /* with caption */
#define FM_COL_GAP        10
#define FM_CAP_FONT       (&g_font_16)
#define FM_ICON_FONT_SYM  fm_icons_36
#define FM_MAP_BG         C_MAP_BOX
#define FM_ATTR_COL       C_MAP_ATTR

enum { FS_NONE = 0, FS_BEACON, FS_TELEM, FS_ADVERT, FS_RELAY, FS_TEAM };
/* why someone is a member (stored in NVS "mem2" with the group key it was learnt on).
 * FH_NAME is a channel sender with no unique contact yet. That key is not a pubkey. */
enum { FH_NONE = 0, FH_MANUAL = 1, FH_BEACON = 2, FH_POST = 3, FH_RELAY = 4, FH_NAME = 5 };
enum { FA_NONE = 0, FA_ASKING, FA_GPS, FA_NOGPS, FA_NOANSWER };
enum { FP_UNK = 0, FP_OK, FP_NOLOC, FP_NOFIX, FP_NOANS };

typedef struct {
    bool     used;
    bool     contact;   /* matched to a contact on the radio (needed to request) */
    bool     saved;     /* kept in NVS */
    uint8_t  how;       /* FH_* */
    uint32_t gk;        /* group key (secret hash of find-my) it was learnt on */
    uint8_t  k[6];
    char     name[MC_NAME_LEN];
    int32_t  la, lo;    /* best position */
    uint8_t  src;
    int32_t  t;         /* board up-time (s) of that fix; adverts can be before boot */
    int      speed;     /* km/h, -1 unknown */
    int      hops;      /* -1 unknown, -2 direct */
    int8_t   snr4;
    bool     have_snr;
    uint8_t  ask;       /* FA_* */
    uint8_t  perm;      /* FP_*: what the last telemetry answer said about permissions (RAM only) */
    uint32_t ap_t;      /* auto-share: last time we asked the radio to allow them (up_s) */
    uint8_t  ap_n;      /* auto-share: attempts this boot */
    bool     dc_try;    /* not a contact yet: tried adding them from a heard advert (RAM) */
    bool     shr;       /* my radio has Telemetry + Location allowed for them */
    bool     rl_pend;   /* Master: a telemetry fix waits to be relayed */
    uint32_t rl_t;      /* Master: last relay (up_s) */
    uint8_t  rl_by[6];  /* client: who relayed the shown position */
    uint32_t tel_t;     /* telpos time already used */
    uint32_t adv_ts;    /* advert time already used */
    int32_t  adv_la, adv_lo;
    int      n_tr, tr_head;
    int32_t  tr_la[FM_TRAIL], tr_lo[FM_TRAIL];
    lv_obj_t* mark;
    lv_obj_t* dot;
    lv_obj_t* lbl;
    lv_obj_t* line;
    lv_point_precise_t pts[FM_TRAIL + 1];
    /* Details (RAM only): out path from my radio's contact, telemetry battery/temperature, Refresh state */
    int8_t   rt_n;      /* hops of the out path: -1 flood (no path), -3 not a contact */
    uint8_t  rt_hs;     /* bytes per hop */
    uint8_t  rt_p[16];
    uint16_t bat_cv;    /* battery, 1/100 V, 0 = unknown */
    int32_t  bat_t;
    int16_t  tmp10;     /* temperature, 1/10 C */
    bool     have_tmp;
    int32_t  tmp_t;
    uint8_t  rf;        /* RF_* */
    int32_t  rf_t;      /* last Refresh reply (up_s) */
    uint32_t rf_rtt;    /* its round trip, ms */
    bool     rf_flood;
    uint32_t ping_ms;   /* round trip of the last answered request / delivered DM, 0 = unknown */
    int32_t  ping_t;
    uint32_t ping_mid;  /* DM already used */
    int32_t  lk_t;      /* when hops/SNR were last heard (up_s, may be < 0 for old messages) */
    bool     lk_have;
    uint32_t lk_mid;    /* message already used for hops/SNR */
    uint32_t lk_n;      /* packets matched (log) */
} fm_member_t;

static fm_member_t* s_fm;           /* FM_MAX, PSRAM */
static int      s_fm_ch_idx = -1;
static uint16_t s_fm_ivl;           /* auto request interval, minutes, 0 = off (NVS) */
static bool     s_fm_loaded;
static uint8_t  s_fm_self_key[6];
static bool     s_fm_have_key;
static bool     s_fm_online;

/* group channel discovery: the choice is kept as a hash of name+secret (and
 * of the secret alone, which survives a rename), never as a slot number. */
static uint32_t s_fm_sel_hash;      /* NVS "sel", 0 = unknown (old builds kept only the name) */
static uint32_t s_fm_sel_skey;      /* NVS "sk" */
static bool     s_fm_sel_saved;     /* a group was chosen (by hand or auto) and stored */
static uint8_t  s_fm_ch_kind;
static uint32_t s_fm_bcn_hash[MC_MAX_CHANNELS]; /* channels a SAR beacon arrived on */
static int      s_fm_cand[MC_MAX_CHANNELS];      /* find-my candidates, best first */
static uint8_t  s_fm_cand_tag[MC_MAX_CHANNELS];  /* 1 named private, 2 named hashtag, 3 beacons only */
static int      s_fm_n_cand, s_fm_n_named;
static bool     s_fm_resolve_need = true;
static uint32_t s_fm_chan_sig, s_fm_last_gen = 0xFFFFFFFFu;
static int      s_fm_last_pend = -1;
static bool     s_fm_last_ready;
static bool     s_fm_ready;
static int      s_fm_pend;
static char     s_fm_logged[120];

/* me */
static int32_t  s_fm_me_la, s_fm_me_lo;
static bool     s_fm_me_ok;
static int      s_fm_me_n, s_fm_me_head;
static int32_t  s_fm_me_tr_la[FM_TRAIL], s_fm_me_tr_lo[FM_TRAIL];
static lv_point_precise_t s_fm_me_pts[FM_TRAIL + 1];

/* own beacon */
static uint32_t s_fm_gps_poll;
static uint32_t s_fm_fix_up;        /* self.tel_up_s already used */
static uint32_t s_fm_fix_seen_up;   /* board up-time when that fix arrived */
static int32_t  s_fm_cur_la, s_fm_cur_lo;
static bool     s_fm_ref_valid, s_fm_moving;
static int32_t  s_fm_anc_la, s_fm_anc_lo;
static int64_t  s_fm_state_since;   /* ms, 0 = none */
static int64_t  s_fm_eval_at;
static double   s_fm_speed;         /* km/h, EMA */
static bool     s_fm_sp_valid;
static int32_t  s_fm_sp_la, s_fm_sp_lo;
static int64_t  s_fm_sp_t;
static bool     s_fm_sent_valid;
static int32_t  s_fm_sent_la, s_fm_sent_lo;
static uint32_t s_fm_sent_t;
static uint32_t s_fm_holdoff;
static uint32_t s_fm_n_sent;
static char     s_fm_last_reason[16];

/* Master requests */
static bool     s_fm_round;
static int      s_fm_tgt[FM_MAX];
static int      s_fm_tgt_n, s_fm_tgt_i;
static uint32_t s_fm_req_id;
static int      s_fm_req_m = -1;
static uint32_t s_fm_next_req;
static bool     s_fm_auto;
static uint32_t s_fm_round_start, s_fm_round_end, s_fm_next_round;
static int      s_fm_res[5];        /* last round tally by FA_* */
static bool     s_fm_res_have;

/* permission check when adding from a contact: one telemetry request */
static uint8_t  s_fm_chk;           /* 0 idle, 1 waiting for the radio to be free, 2 request in flight */
static uint8_t  s_fm_chk_key[32];
static char     s_fm_chk_name[MC_NAME_LEN];
static int      s_fm_chk_hops;      /* contact path length, -1 flood / unknown */
static uint32_t s_fm_chk_id, s_fm_chk_t0, s_fm_chk_dl;
static uint8_t  s_fm_chk_res;       /* FP_* of the last check, for Add anyway */

/* Join / auto-share. Joining the find-my channel (pressing Join) is the consent: while joined, every member gets
 * Telemetry + Location in my radio's contact flags. NVS (namespace findmy): "as" auto-share on, "jk" the group key
 * that was joined, "sh" beacons were on (resume after restart while joined), "apk" full keys of contacts whose flags
 * Find My set (Leave clears exactly these), "blk" key prefixes removed by hand (not auto-added again). */
static bool     s_fm_as;
static uint32_t s_fm_jk;
static bool     s_fm_resume;
static uint8_t  s_fm_apk[FM_MAX][32];
static int      s_fm_apk_n;
#define FM_BLK 16
static uint8_t  s_fm_blk[FM_BLK][6];
static int      s_fm_blk_n;
typedef struct { uint8_t key[32]; uint8_t val; char name[MC_NAME_LEN]; } fm_wq_t;
#define FM_WQ (FM_MAX * 2)
static fm_wq_t  s_fm_wq[FM_WQ];     /* contact flag writes, one at a time */
static int      s_fm_wq_n;
static uint32_t s_fm_wq_next;
#define FM_PN 8
static char     s_fm_pn[FM_PN][MC_NAME_LEN]; /* posted on find-my but not a contact yet (RAM) */
static uint32_t s_fm_pn_gk[FM_PN];
static int      s_fm_pn_n;
static int      s_fm_nshare;
static bool     s_fm_join_qr;       /* open the invite QR after the join prompt (channel just created) */
static bool     s_fm_join_ask;      /* show the join prompt when no sheet is open */
static bool     s_fm_modes_pend;    /* joined before the radio's sharing modes were read: set them once read */
static uint8_t  s_fm_prev_b = 0xFF, s_fm_prev_l = 0xFF; /* radio Telemetry / Location modes before Join changed them */
static void fm_join_prompt(bool qr);
static void fm_s_join(int);
/* Master relay + welcome notice (NVS "rl" relay on, "wt" welcome text, "wel" FNV of name+group already welcomed),
 * pin label field (NVS "lm") */
static bool     s_fm_relay;
static char     s_fm_wt[FM_WT_MAX + 1] = FM_WELCOME_DEF;
#define FM_WEL 64
static uint32_t s_fm_wel[FM_WEL];
static int      s_fm_wel_n;
static char     s_fm_wl[4][MC_NAME_LEN];
static uint32_t s_fm_wl_due[4];
static int      s_fm_wl_n;
static uint32_t s_fm_tx_next;
static uint32_t s_fm_n_relay;
/* grouped: Geo (dist..src), Tele (batt, temp), Network (hops..route) */
enum { FL_NAME = 0, FL_DIST, FL_DIR, FL_SPEED, FL_AGE, FL_SRC, FL_BATT, FL_TEMP, FL_HOPS, FL_SNR, FL_PING, FL_ROUTE, FL_N };
static const char* const k_fl_names[FL_N] = { "Name", "Distance", "Direction", "Speed", "Age", "Source", "Battery", "Temperature", "Hops", "SNR", "Ping", "Route" };
static const uint8_t k_fl_old[6] = { FL_NAME, FL_HOPS, FL_SNR, FL_DIST, FL_SPEED, FL_AGE }; /* NVS "lm" of older builds */
static const uint8_t k_fl_old2[11] = { FL_NAME, FL_HOPS, FL_SNR, FL_DIST, FL_DIR, FL_SPEED, FL_AGE, FL_SRC, FL_ROUTE, FL_BATT, FL_TEMP }; /* "lm2" */
static uint8_t  s_fm_lm;            /* field on the map pins, and the Details sort (NVS "lm3") */
static bool     s_fm_desc;          /* Details sort descending (NVS "lmd") */
enum { RF_NONE = 0, RF_WAIT, RF_ASK, RF_OK, RF_NOANS, RF_SKIP };
static bool     s_fm_rf;            /* Details Refresh running */
static uint32_t s_fm_rf_id;         /* its request in flight */
static void fm_rf_tick(const app_snapshot_t* s);
static void fm_relay_mark_v(void* m);
static void fm_field_text(const void* m, int f, char* o, size_t n);
static void fm_dt_refresh(void);
/* invite by DM (NVS "inv": key prefixes an invite was sent to) */
#define FM_INV_MAX 32
static uint8_t  s_fm_inv[FM_INV_MAX][6];
static int      s_fm_inv_n;
static void fm_m_invite(int);
static void fm_inv_from_chk(int);
static void fm_share_check(void);
static bool s_fm_share_dry;
static void fm_join_modes(const app_snapshot_t* s);

/* view */
static lv_obj_t* s_fm_box;
static lv_obj_t* s_fm_status;
static lv_obj_t* s_fm_map;
static lv_obj_t* s_fm_tiles;
static lv_obj_t* s_fm_img[FM_GC * FM_GR];
static lv_image_dsc_t s_fm_dsc[FM_GC * FM_GR];
static lv_obj_t* s_fm_nomap;
static lv_obj_t* s_fm_zlbl;
static lv_obj_t* s_fm_me_mark;
static lv_obj_t* s_fm_me_line;
static bool     s_fm_vis;
static bool     s_fm_centered;
static int      s_fm_z = 14;
static double   s_fm_cx, s_fm_cy;
static int      s_fm_w = M_SCREEN_W, s_fm_h = 600;
static bool     s_fm_pos_dirty = true;
static int      s_fm_sheet_m = -1;


/* ---------- small helpers ---------- */
static int64_t fm_ms(void) { return esp_timer_get_time() / 1000; }
static double fm_lon2x(double lon, int z) { return (lon + 180.0) / 360.0 * FM_TILE * (double)(1 << z); }
static double fm_lat2y(double lat, int z)
{
    double r = lat * M_PI / 180.0;
    return (1.0 - log(tan(r) + 1.0 / cos(r)) / M_PI) / 2.0 * FM_TILE * (double)(1 << z);
}
static double fm_dist_m(int32_t la1, int32_t lo1, int32_t la2, int32_t lo2)
{
    return dist_km(la1 / 1e6, lo1 / 1e6, la2 / 1e6, lo2 / 1e6) * 1000.0;
}
static int32_t fm_rd_i32(const uint8_t* p) { return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24)); }
static int32_t fm_rd_be(const uint8_t* p) { return (int32_t)(((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]); }
static void fm_wr_i32(uint8_t* p, int32_t v)
{
    uint32_t u = (uint32_t)v;
    p[0] = (uint8_t)u; p[1] = (uint8_t)(u >> 8); p[2] = (uint8_t)(u >> 16); p[3] = (uint8_t)(u >> 24);
}
static void fm_age(int32_t secs, char* out, size_t n)
{
    if (secs < 0) secs = 0;
    if (secs < 60) snprintf(out, n, "%lds", (long)secs);
    else if (secs < 3600) snprintf(out, n, "%ldm", (long)(secs / 60));
    else if (secs < 86400) snprintf(out, n, "%ldh %ldm", (long)(secs / 3600), (long)(secs % 3600 / 60));
    else snprintf(out, n, "%ldd", (long)(secs / 86400));
}
static int32_t fm_now(void) { return (int32_t)up_s(); }

/* ---------- NVS (group name, members, interval) ---------- */
#define FM_MREC 11
static void fm_save_members(void)
{
    uint8_t blob[FM_MAX * FM_MREC];
    int n = 0;
    for (int i = 0; i < FM_MAX; ++i)
        if (s_fm[i].used && s_fm[i].saved) {
            uint8_t* r = blob + n * FM_MREC;
            memcpy(r, s_fm[i].k, 6);
            r[6] = s_fm[i].how;
            fm_wr_i32(r + 7, (int32_t)s_fm[i].gk);
            n++;
        }
    nvs_handle_t h;
    if (nvs_open("findmy", NVS_READWRITE, &h) != ESP_OK) return;
    if (n) nvs_set_blob(h, "mem2", blob, (size_t)n * FM_MREC);
    else nvs_erase_key(h, "mem2");
    nvs_erase_key(h, "mem"); /* legacy list without provenance */
    nvs_commit(h);
    nvs_close(h);
}
static uint32_t fm_group_key(void) { return s_fm_sel_skey ? s_fm_sel_skey : s_fm_sel_hash; }
static const char* fm_how_name(uint8_t how)
{
    return how == FH_MANUAL ? "added by hand" : how == FH_BEACON ? "SAR beacon on find-my" : how == FH_POST ? "posted on find-my" : how == FH_RELAY ? "relayed on find-my" : how == FH_NAME ? "heard on find-my" : "unknown";
}
static void fm_save_cfg(void)
{
    nvs_handle_t h;
    if (nvs_open("findmy", NVS_READWRITE, &h) != ESP_OK) return;
    if (s_fm_sel_saved) {
        nvs_set_str(h, "ch", s_fm_ch);
        nvs_set_u32(h, "sel", s_fm_sel_hash);
        nvs_set_u32(h, "sk", s_fm_sel_skey);
    }
    nvs_set_u16(h, "ivl", s_fm_ivl);
    nvs_commit(h);
    nvs_close(h);
}

static void fm_save_join(void)
{
    nvs_handle_t h;
    if (nvs_open("findmy", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "as", s_fm_as ? 1 : 0);
    nvs_set_u32(h, "jk", s_fm_jk);
    nvs_set_u8(h, "sh", (s_fm_as && s_fm_share) ? 1 : 0);
    if (s_fm_apk_n) nvs_set_blob(h, "apk", s_fm_apk, (size_t)s_fm_apk_n * 32); else nvs_erase_key(h, "apk");
    if (s_fm_blk_n) nvs_set_blob(h, "blk", s_fm_blk, (size_t)s_fm_blk_n * 6); else nvs_erase_key(h, "blk");
    nvs_set_u8(h, "pb", s_fm_prev_b);
    nvs_set_u8(h, "pl", s_fm_prev_l);
    nvs_commit(h);
    nvs_close(h);
}
static bool fm_invited(const uint8_t* k6)
{
    for (int i = 0; i < s_fm_inv_n; ++i) if (memcmp(s_fm_inv[i], k6, 6) == 0) return true;
    return false;
}
static void fm_inv_mark(const uint8_t* k6)
{
    if (!fm_invited(k6)) {
        if (s_fm_inv_n >= FM_INV_MAX) { memmove(s_fm_inv[0], s_fm_inv[1], (FM_INV_MAX - 1) * 6); s_fm_inv_n--; }
        memcpy(s_fm_inv[s_fm_inv_n++], k6, 6);
    }
    nvs_handle_t h;
    if (nvs_open("findmy", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "inv", s_fm_inv, (size_t)s_fm_inv_n * 6);
    nvs_commit(h);
    nvs_close(h);
}
static bool fm_joined(void) { return s_fm_as && s_fm_jk && s_fm_ch_idx > 0 && s_fm_jk == fm_group_key(); }
static int fm_apk_find(const uint8_t* k6)
{
    for (int i = 0; i < s_fm_apk_n; ++i) if (memcmp(s_fm_apk[i], k6, 6) == 0) return i;
    return -1;
}
static void fm_apk_add(const uint8_t* key32)
{
    if (fm_apk_find(key32) >= 0 || s_fm_apk_n >= FM_MAX) return;
    memcpy(s_fm_apk[s_fm_apk_n++], key32, 32);
}
static void fm_apk_del(int i)
{
    if (i < 0 || i >= s_fm_apk_n) return;
    memmove(s_fm_apk[i], s_fm_apk[i + 1], (size_t)(s_fm_apk_n - i - 1) * 32);
    s_fm_apk_n--;
}
static bool fm_blocked(const uint8_t* k6)
{
    for (int i = 0; i < s_fm_blk_n; ++i) if (memcmp(s_fm_blk[i], k6, 6) == 0) return true;
    return false;
}
static void fm_blk_add(const uint8_t* k6)
{
    if (fm_blocked(k6)) return;
    if (s_fm_blk_n >= FM_BLK) { memmove(s_fm_blk[0], s_fm_blk[1], (FM_BLK - 1) * 6); s_fm_blk_n--; }
    memcpy(s_fm_blk[s_fm_blk_n++], k6, 6);
}
static void fm_blk_del(const uint8_t* k6)
{
    for (int i = 0; i < s_fm_blk_n; ++i)
        if (memcmp(s_fm_blk[i], k6, 6) == 0) { memmove(s_fm_blk[i], s_fm_blk[i + 1], (size_t)(s_fm_blk_n - i - 1) * 6); s_fm_blk_n--; return; }
}
static void fm_wq_push(const uint8_t* key32, uint8_t val, const char* name)
{
    for (int i = 0; i < s_fm_wq_n; ++i)
        if (memcmp(s_fm_wq[i].key, key32, 32) == 0) { s_fm_wq[i].val = val; return; }
    if (s_fm_wq_n >= FM_WQ) { ESP_LOGW("findmy", "autoshare: flag queue full, %s skipped", name ? name : "?"); return; }
    fm_wq_t* w = &s_fm_wq[s_fm_wq_n++];
    memcpy(w->key, key32, 32);
    w->val = val;
    snprintf(w->name, sizeof(w->name), "%s", name ? name : "");
}

static fm_member_t* fm_find(const uint8_t* k)
{
    for (int i = 0; i < FM_MAX; ++i) if (s_fm[i].used && memcmp(s_fm[i].k, k, 6) == 0) return &s_fm[i];
    return nullptr;
}

static fm_member_t* fm_add(const uint8_t* k, const char* name)
{
    fm_member_t* m = fm_find(k);
    if (m) return m;
    for (int i = 0; i < FM_MAX; ++i) {
        if (s_fm[i].used) continue;
        m = &s_fm[i];
        memset(m, 0, sizeof(*m));
        m->used = true;
        memcpy(m->k, k, 6);
        if (name && name[0]) snprintf(m->name, sizeof(m->name), "%s", name);
        else snprintf(m->name, sizeof(m->name), "%02x%02x%02x", k[0], k[1], k[2]);
        m->speed = -1;
        m->hops = -1;
        m->rt_n = -3;
        s_fm_pos_dirty = true;
        return m;
    }
    return nullptr; /* full */
}

static void fm_drop_objs(fm_member_t* m)
{
    if (m->mark) { lv_obj_delete(m->mark); m->mark = nullptr; m->dot = nullptr; m->lbl = nullptr; }
    if (m->line) { lv_obj_delete(m->line); m->line = nullptr; }
}

static bool fm_name_eq(const char* a, const char* b)
{
    if (!a || !b) return false;
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++, cb = (unsigned char)*b++;
        if (tolower(ca) != tolower(cb)) return false;
    }
    return *a == 0 && *b == 0;
}
/* Stable key for a sender we only know by name. Not a public-key prefix.
 * 0xFE plus 5 bytes of FNV-1a over the lowercased name, so removing that
 * name keeps blocking the same person. */
static void fm_name_key(const char* name, uint8_t k[6])
{
    uint64_t h = 14695981039346656037ull;
    for (const char* p = name ? name : ""; *p; ++p) {
        h ^= (unsigned char)tolower((unsigned char)*p);
        h *= 1099511628211ull;
    }
    k[0] = 0xFE;
    k[1] = (uint8_t)(h >> 32);
    k[2] = (uint8_t)(h >> 24);
    k[3] = (uint8_t)(h >> 16);
    k[4] = (uint8_t)(h >> 8);
    k[5] = (uint8_t)h;
}
static void fm_unblock_name(const char* name)
{
    if (!name || !name[0]) return;
    uint8_t syn[6];
    fm_name_key(name, syn);
    fm_blk_del(syn);
}

static void fm_remove(fm_member_t* m)
{
    bool saved = m->saved;
    int ai = fm_apk_find(m->k);
    if (ai >= 0) {
        fm_wq_push(s_fm_apk[ai], 0, m->name);
        ESP_LOGI("findmy", "autoshare: %s removed: clearing the Telemetry + Location that Find My allowed", m->name);
        fm_apk_del(ai);
    }
    fm_blk_add(m->k);
    if (m->name[0]) {
        uint8_t syn[6];
        fm_name_key(m->name, syn);
        fm_blk_add(syn); /* same name must not come back under a name-only key */
    }
    fm_save_join();
    fm_drop_objs(m);
    memset(m, 0, sizeof(*m));
    if (saved) fm_save_members();
    s_fm_pos_dirty = true;
}

static void fm_clear_all(void)
{
    for (int i = 0; i < FM_MAX; ++i) if (s_fm[i].used) { fm_drop_objs(&s_fm[i]); memset(&s_fm[i], 0, sizeof(s_fm[i])); }
    fm_save_members();
    s_fm_blk_n = 0;  /* new group: removals start fresh */
    s_fm_pn_n = 0;
    fm_save_join();
    s_fm_round = false;
    s_fm_req_id = 0;
    s_fm_res_have = false;
    s_fm_pos_dirty = true;
}

/* Drop people auto-added on another group (the chosen group just changed). Hand-added ones stay. */
static void fm_purge_foreign(void)
{
    uint32_t gk = fm_group_key();
    bool any = false;
    for (int i = 0; i < FM_MAX; ++i) {
        fm_member_t* m = &s_fm[i];
        if (!m->used || m->how == FH_MANUAL || (m->gk && m->gk == gk)) continue;
        ESP_LOGW("findmy", "purged member %s (%s on another group)", m->name, fm_how_name(m->how));
        fm_drop_objs(m);
        memset(m, 0, sizeof(*m));
        any = true;
    }
    if (any) { fm_save_members(); s_fm_pos_dirty = true; }
}

static void fm_load(void)
{
    if (s_fm_loaded) return;
    s_fm_loaded = true;
    s_fm = (fm_member_t*)heap_caps_calloc(FM_MAX, sizeof(fm_member_t), MALLOC_CAP_SPIRAM);
    nvs_handle_t h;
    if (nvs_open("findmy", NVS_READONLY, &h) != ESP_OK) { ESP_LOGI("findmy", "members at boot: none stored"); return; }
    size_t n = sizeof(s_fm_ch);
    char ch[MC_NAME_LEN];
    if (nvs_get_str(h, "ch", ch, &n) == ESP_OK && ch[0]) { snprintf(s_fm_ch, sizeof(s_fm_ch), "%s", ch); s_fm_sel_saved = true; }
    nvs_get_u32(h, "sel", &s_fm_sel_hash);
    nvs_get_u32(h, "sk", &s_fm_sel_skey);
    uint16_t ivl = 0;
    if (nvs_get_u16(h, "ivl", &ivl) == ESP_OK) s_fm_ivl = ivl > FM_IVL_MAX_MIN ? FM_IVL_MAX_MIN : ivl;
    {
        uint8_t u8 = 0;
        if (nvs_get_u8(h, "as", &u8) == ESP_OK) s_fm_as = u8 != 0;
        nvs_get_u32(h, "jk", &s_fm_jk);
        u8 = 0;
        if (nvs_get_u8(h, "sh", &u8) == ESP_OK) s_fm_resume = s_fm_as && u8;
        size_t al = sizeof(s_fm_apk);
        if (nvs_get_blob(h, "apk", s_fm_apk, &al) == ESP_OK) s_fm_apk_n = (int)(al / 32);
        nvs_get_u8(h, "pb", &s_fm_prev_b);
        nvs_get_u8(h, "pl", &s_fm_prev_l);
        size_t kl = sizeof(s_fm_blk);
        if (nvs_get_blob(h, "blk", s_fm_blk, &kl) == ESP_OK) s_fm_blk_n = (int)(kl / 6);
        u8 = 0;
        if (nvs_get_u8(h, "rl", &u8) == ESP_OK) s_fm_relay = u8 != 0;
        u8 = 0;
        if (nvs_get_u8(h, "lm3", &u8) == ESP_OK) { if (u8 < FL_N) s_fm_lm = u8; }
        else if (nvs_get_u8(h, "lm2", &u8) == ESP_OK) { if (u8 < 11) s_fm_lm = k_fl_old2[u8]; }
        else if (nvs_get_u8(h, "lm", &u8) == ESP_OK && u8 < 6) s_fm_lm = k_fl_old[u8];
        u8 = 0;
        if (nvs_get_u8(h, "lmd", &u8) == ESP_OK) s_fm_desc = u8 != 0;
        size_t wl = sizeof(s_fm_wt);
        if (nvs_get_str(h, "wt", s_fm_wt, &wl) != ESP_OK || !s_fm_wt[0]) snprintf(s_fm_wt, sizeof(s_fm_wt), "%s", FM_WELCOME_DEF);
        size_t we = sizeof(s_fm_wel);
        if (nvs_get_blob(h, "wel", s_fm_wel, &we) == ESP_OK) s_fm_wel_n = (int)(we / 4);
        size_t il = sizeof(s_fm_inv);
        if (nvs_get_blob(h, "inv", s_fm_inv, &il) == ESP_OK) s_fm_inv_n = (int)(il / 6);
        ESP_LOGI("findmy", "relay (Master) %s, %d welcomed, pin labels %s", s_fm_relay ? "on" : "off", s_fm_wel_n, k_fl_names[s_fm_lm]);
        ESP_LOGI("findmy", "join: auto-share %s, joined group key %08lx, beacons resume %s, %d contacts allowed by Find My, %d removed by hand",
                 s_fm_as ? "on" : "off", (unsigned long)s_fm_jk, s_fm_resume ? "yes" : "no", s_fm_apk_n, s_fm_blk_n);
    }
    /* Members: keep the ones added by hand; keep auto-added ones only when they were learnt on the group that is
     * chosen now; drop the old provenance-free list (it could hold people learnt from another channel). */
    uint32_t gk = s_fm_sel_saved ? fm_group_key() : 0;
    uint8_t blob[FM_MAX * FM_MREC];
    size_t bl = sizeof(blob);
    int kept = 0, purged = 0, legacy = 0;
    if (s_fm && nvs_get_blob(h, "mem2", blob, &bl) == ESP_OK)
        for (size_t i = 0; i + FM_MREC <= bl; i += FM_MREC) {
            const uint8_t* r = blob + i;
            uint8_t how = r[6];
            uint32_t g = (uint32_t)fm_rd_i32(r + 7);
            bool ok = how == FH_MANUAL || ((how == FH_BEACON || how == FH_POST || how == FH_RELAY || how == FH_NAME) && g && g == gk);
            if (!ok) {
                purged++;
                ESP_LOGW("findmy", "purged member %02x%02x%02x%02x%02x%02x (%s, group key %08lx, find-my now %08lx)", r[0], r[1], r[2],
                         r[3], r[4], r[5], fm_how_name(how), (unsigned long)g, (unsigned long)gk);
                continue;
            }
            fm_member_t* m = fm_add(r, nullptr);
            if (m) { m->saved = true; m->how = how; m->gk = g; kept++; }
        }
    bl = sizeof(blob);
    if (s_fm && nvs_get_blob(h, "mem", blob, &bl) == ESP_OK)
        for (size_t i = 0; i + 6 <= bl; i += 6) {
            legacy++;
            ESP_LOGW("findmy", "dropped legacy member %02x%02x%02x%02x%02x%02x: older build kept no proof it came from find-my",
                     blob[i], blob[i + 1], blob[i + 2], blob[i + 3], blob[i + 4], blob[i + 5]);
        }
    nvs_close(h);
    if (legacy || purged) fm_save_members();
    ESP_LOGI("findmy", "members at boot: %d kept, %d purged, %d legacy dropped (find-my key %08lx%s)", kept, purged, legacy,
             (unsigned long)gk, s_fm_sel_saved ? "" : ", no group chosen yet");
}

/* ---------- group channel ---------- */
static uint32_t fm_fnv(uint32_t h, const uint8_t* p, size_t n)
{
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 16777619u; }
    return h;
}
/* name + secret: what "the same group" means. Never 0. */
static uint32_t fm_chan_hash(const channel_t* c)
{
    uint32_t h = fm_fnv(2166136261u, (const uint8_t*)c->name, strlen(c->name) + 1);
    if (c->have_secret) h = fm_fnv(h, c->secret, 16);
    return h ? h : 1;
}
static uint32_t fm_secret_hash(const channel_t* c)
{
    if (!c->have_secret) return 0;
    uint32_t h = fm_fnv(2166136261u, c->secret, 16);
    return h ? h : 1;
}
/* "find-my", "#find-my", "Find My", "find_my", "FINDMY ", ... */
static bool fm_name_is_findmy(const char* n)
{
    char b[16];
    int k = 0;
    for (const char* p = n; *p; ++p) {
        char c = *p;
        if (c == '#' || c == ' ' || c == '_' || c == '-' || c == '\t' || c == '.') continue;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (k >= (int)sizeof(b) - 1) return false;
        b[k++] = c;
    }
    b[k] = 0;
    return strcmp(b, "findmy") == 0;
}
/* Never Public (slot 0 / the public key) and never the all-zero open key. */
static bool fm_chan_usable(const channel_t* c, int i)
{
    return i > 0 && c->present && c->kind != MC_CHAN_PUBLIC && c->kind != MC_CHAN_OPEN;
}
static int fm_cand_pos(int slot)
{
    for (int i = 0; i < s_fm_n_cand; ++i) if (s_fm_cand[i] == slot) return i;
    return -1;
}
static int fm_named_slot(void) { return s_fm_n_named > 0 ? s_fm_cand[0] : -1; }

static void fm_select(const app_snapshot_t* s, int slot)
{
    const channel_t* c = &s->channels[slot];
    snprintf(s_fm_ch, sizeof(s_fm_ch), "%s", c->name);
    s_fm_sel_hash = fm_chan_hash(c);
    s_fm_sel_skey = fm_secret_hash(c);
    s_fm_sel_saved = true;
    s_fm_ch_idx = slot;
    s_fm_ch_kind = c->kind;
    fm_save_cfg();
    if (s_fm) fm_purge_foreign();
}
/* The slot still holds the chosen group (same key), so traffic on it really is find-my. */
static bool fm_slot_is_group(const app_snapshot_t* s, int i)
{
    if (i <= 0 || i >= MC_MAX_CHANNELS || !s_fm_sel_saved || !fm_chan_usable(&s->channels[i], i)) return false;
    const channel_t* c = &s->channels[i];
    if (s_fm_sel_skey) return c->have_secret && fm_secret_hash(c) == s_fm_sel_skey;
    return s_fm_sel_hash && fm_chan_hash(c) == s_fm_sel_hash;
}

/* Work out which slot is the group. Called whenever the channel table,
 * the read progress or the heard beacons change, when the tab opens and
 * on Rescan. Only a complete read (nothing pending) can auto-select. */
static void fm_resolve(const app_snapshot_t* s)
{
    s_fm_n_cand = s_fm_n_named = 0;
    for (int pass = 0; pass < 3; ++pass)
        for (int i = 1; i < MC_MAX_CHANNELS; ++i) {
            const channel_t* c = &s->channels[i];
            if (!fm_chan_usable(c, i)) continue;
            bool nm = fm_name_is_findmy(c->name);
            bool bc = s_fm_bcn_hash[i] && s_fm_bcn_hash[i] == fm_chan_hash(c);
            bool take = pass == 0 ? (nm && c->kind == MC_CHAN_PRIVATE) : pass == 1 ? (nm && c->kind != MC_CHAN_PRIVATE) : (!nm && bc);
            if (!take) continue;
            s_fm_cand_tag[s_fm_n_cand] = (uint8_t)(pass + 1);
            s_fm_cand[s_fm_n_cand++] = i;
            if (nm) s_fm_n_named++;
        }
    int sel = -1;
    if (s_fm_sel_saved) {
        if (s_fm_sel_hash)
            for (int i = 1; i < MC_MAX_CHANNELS && sel < 0; ++i)
                if (fm_chan_usable(&s->channels[i], i) && fm_chan_hash(&s->channels[i]) == s_fm_sel_hash) sel = i;
        if (sel < 0 && s_fm_sel_skey)
            for (int i = 1; i < MC_MAX_CHANNELS && sel < 0; ++i)
                if (fm_chan_usable(&s->channels[i], i) && fm_secret_hash(&s->channels[i]) == s_fm_sel_skey) sel = i; /* renamed */
        if (sel < 0)
            for (int i = 1; i < MC_MAX_CHANNELS && sel < 0; ++i) {
                const channel_t* c = &s->channels[i];
                /* name only for an old saved choice, or while the secret is unknown */
                if (fm_chan_usable(c, i) && strcmp(c->name, s_fm_ch) == 0 && (!s_fm_sel_hash || !c->have_secret)) sel = i;
            }
        if (sel >= 0 && s->channels[sel].have_secret &&
            (fm_chan_hash(&s->channels[sel]) != s_fm_sel_hash || strcmp(s->channels[sel].name, s_fm_ch) != 0))
            fm_select(s, sel); /* upgrade an old name-only choice / follow a rename */
    }
    bool settled = s_fm_ready && s_fm_pend == 0;
    bool autosel = false;
    if (sel < 0 && settled && s_fm_n_cand == 1) { sel = s_fm_cand[0]; fm_select(s, sel); autosel = true; }
    if (sel != s_fm_ch_idx) { s_fm_ch_idx = sel; s_fm_pos_dirty = true; }
    s_fm_ch_kind = sel > 0 ? s->channels[sel].kind : 0;

    char msg[sizeof(s_fm_logged)];
    if (sel > 0)
        snprintf(msg, sizeof(msg), "found channel \"%s\" slot %d%s (%d candidate%s)", s->channels[sel].name, sel,
                 autosel ? ", auto-selected" : "", s_fm_n_cand, s_fm_n_cand == 1 ? "" : "s");
    else if (!settled)
        snprintf(msg, sizeof(msg), "waiting for channel read (%d slot%s pending)", s_fm_pend, s_fm_pend == 1 ? "" : "s");
    else if (s_fm_n_cand > 1)
        snprintf(msg, sizeof(msg), "%d candidate channels, none chosen: pick one", s_fm_n_cand);
    else
        snprintf(msg, sizeof(msg), "none (%u slots read)", (unsigned)ble_transport_channel_slots());
    if (strcmp(msg, s_fm_logged) != 0) {
        snprintf(s_fm_logged, sizeof(s_fm_logged), "%s", msg);
        ESP_LOGI("findmy", "%s", msg);
        for (int i = 0; i < s_fm_n_cand; ++i)
            ESP_LOGI("findmy", "  candidate slot %d \"%s\" (%s)", s_fm_cand[i], s->channels[s_fm_cand[i]].name,
                     s_fm_cand_tag[i] == 1 ? "named, private" : s_fm_cand_tag[i] == 2 ? "named, hashtag" : "beacons heard");
    }
}

static void fm_maybe_resolve(const app_snapshot_t* s)
{
    s_fm_ready = ble_transport_channels_ready();
    s_fm_pend = s_fm_online ? ble_transport_channels_pending() : 0;
    if (s->gen != s_fm_last_gen) {
        s_fm_last_gen = s->gen;
        uint32_t sig = 2166136261u;
        for (int i = 0; i < MC_MAX_CHANNELS; ++i) {
            const channel_t* c = &s->channels[i];
            uint8_t hd[3] = { (uint8_t)c->present, c->kind, (uint8_t)c->have_secret };
            sig = fm_fnv(sig, hd, 3);
            if (c->present) { sig = fm_fnv(sig, (const uint8_t*)c->name, strlen(c->name)); sig = fm_fnv(sig, c->secret, 16); }
        }
        if (sig != s_fm_chan_sig) { s_fm_chan_sig = sig; s_fm_resolve_need = true; }
    }
    if (s_fm_ready != s_fm_last_ready || s_fm_pend != s_fm_last_pend) {
        s_fm_last_ready = s_fm_ready; s_fm_last_pend = s_fm_pend; s_fm_resolve_need = true;
    }
    if (s_fm_resolve_need) { s_fm_resolve_need = false; fm_resolve(s); }
}

/* One line for the status and the picker. */
static void fm_state_text(char* out, size_t n)
{
    bool loading = !s_fm_ready || s_fm_pend > 0;
    int k = 0;
    if (!s_fm_online) k = snprintf(out, n, "Not connected to a radio");
    else if (s_fm_ch_idx > 0)
        k = snprintf(out, n, "Using %s (slot %d)%s", s_fm_ch, s_fm_ch_idx,
                     s_fm_ch_kind == MC_CHAN_HASHTAG ? " - hashtag channel, anyone who knows the name can read it" : "");
    else if (loading) k = snprintf(out, n, "Looking for find-my...");
    else if (s_fm_n_cand > 1) k = snprintf(out, n, "%d find-my channels on the radio: pick one with the group button", s_fm_n_cand);
    else if (s_fm_sel_saved && s_fm_sel_hash && strcmp(s_fm_ch, FM_DEFAULT_CH) != 0)
        k = snprintf(out, n, "Group \"%s\" is gone and there is no find-my channel on radio", s_fm_ch);
    else k = snprintf(out, n, "No find-my channel on radio");
    if (s_fm_online && loading && k > 0 && k < (int)n)
        snprintf(out + k, n - k, " (reading channels, %d slot%s left)", s_fm_pend, s_fm_pend == 1 ? "" : "s");
}

static bool fm_has_group(void) { return s_fm_ch_idx > 0; }
static bool fm_is_member(const uint8_t* k) { return s_fm && fm_find(k) != nullptr; }

/* ---------- positions ---------- */
#include "ui_fmgpx.inc"

static void fm_trail_add(fm_member_t* m, int32_t la, int32_t lo)
{
    if (m->n_tr > 0) {
        int last = (m->tr_head + FM_TRAIL - 1) % FM_TRAIL;
        if (fm_dist_m(m->tr_la[last], m->tr_lo[last], la, lo) < 3.0) return;
    }
    m->tr_la[m->tr_head] = la;
    m->tr_lo[m->tr_head] = lo;
    m->tr_head = (m->tr_head + 1) % FM_TRAIL;
    if (m->n_tr < FM_TRAIL) m->n_tr++;
}

/* Hops / SNR of the last packet heard from a member (SNR is the last hop's). Newest wins; an unknown value keeps
 * the previous one. */
static void fm_link(fm_member_t* m, int hops, int8_t snr4, bool have_snr, int32_t t)
{
    if (m->lk_have && t < m->lk_t) return;
    if (hops != -1) m->hops = hops;
    if (have_snr) { m->snr4 = snr4; m->have_snr = true; }
    m->lk_t = t;
    m->lk_have = true;
}
static void fm_fix(fm_member_t* m, int32_t la, int32_t lo, uint8_t src, int32_t t, int speed, int hops, int8_t snr4, bool have_snr)
{
    if (!la && !lo) return;
    if (m->src != FS_NONE && t < m->t) return; /* older than what we show */
    m->la = la; m->lo = lo; m->src = src; m->t = t;
    m->speed = speed;
    if (hops != -1 || have_snr) fm_link(m, hops, snr4, have_snr, t);
    fm_trail_add(m, la, lo);
    if (s_fm && m >= s_fm && m < s_fm + FM_MAX) fm_trk_member(m, (int)(m - s_fm), la, lo, t); /* session track for GPX */
    s_fm_pos_dirty = true;
    contact_pos_bump();
}

static bool fm_lpp_gps(const uint8_t* p, int n, int32_t* la, int32_t* lo)
{
    int i = 0;
    while (i + 2 <= n) {
        uint8_t ty = p[i + 1];
        int sz = lpp_size(ty);
        if (sz < 0 || i + 2 + sz > n) break;
        if (ty == 136) {
            *la = (int32_t)(be_s(p + i + 2, 3) * 100);
            *lo = (int32_t)(be_s(p + i + 5, 3) * 100);
            return *la || *lo;
        }
        i += 2 + sz;
    }
    return false;
}

/* 1 = position, 0 = GPS channel present but 0,0 (no fix), -1 = no GPS channel (location not allowed) */
static int fm_lpp_gps_kind(const uint8_t* p, int n, int32_t* la, int32_t* lo)
{
    int i = 0;
    while (i + 2 <= n) {
        uint8_t ty = p[i + 1];
        int sz = lpp_size(ty);
        if (sz < 0 || i + 2 + sz > n) break;
        if (ty == 136) {
            *la = (int32_t)(be_s(p + i + 2, 3) * 100);
            *lo = (int32_t)(be_s(p + i + 5, 3) * 100);
            return (*la || *lo) ? 1 : 0;
        }
        i += 2 + sz;
    }
    return -1;
}

/* Battery (channel 1 voltage, else the first voltage) and temperature (first temperature channel) from a
 * telemetry reply. RAM only. */
static void fm_tel_vals(fm_member_t* m, const uint8_t* p, int n)
{
    int i = 0, bat = -1;
    bool tmp = false;
    while (i + 2 <= n) {
        uint8_t ch = p[i], ty = p[i + 1];
        int sz = lpp_size(ty);
        if (sz < 0 || i + 2 + sz > n) break;
        const uint8_t* v = p + i + 2;
        if (ty == 116 && (bat < 0 || ch == 1)) bat = (int)be_u(v, 2);
        if (ty == 103 && !tmp) { m->tmp10 = (int16_t)be_s(v, 2); m->have_tmp = true; m->tmp_t = fm_now(); tmp = true; }
        i += 2 + sz;
    }
    if (bat > 0 && bat < 1000) { m->bat_cv = (uint16_t)bat; m->bat_t = fm_now(); }
}

/* ---------- own beacon: port of meshcore-sar LocationTrackingService ---------- */
static void fm_share_reset(void)
{
    s_fm_ref_valid = s_fm_moving = false;
    s_fm_state_since = s_fm_eval_at = 0;
    s_fm_speed = 0;
    s_fm_sp_valid = false;
    s_fm_sent_valid = false;
    s_fm_sent_t = 0;
    s_fm_holdoff = 0;
    s_fm_fix_up = 0;
    s_fm_last_reason[0] = 0;
}

static void fm_motion(int32_t la, int32_t lo)
{
    int64_t now = fm_ms();
    /* ground speed from successive fixes, EMA 0.4 old / 0.6 new */
    if (!s_fm_sp_valid) {
        s_fm_sp_la = la; s_fm_sp_lo = lo; s_fm_sp_t = now; s_fm_sp_valid = true;
    } else {
        double d = fm_dist_m(s_fm_sp_la, s_fm_sp_lo, la, lo);
        int64_t dt = now - s_fm_sp_t;
        if (d >= FM_SPEED_GATE_M && dt >= 1000) {
            double inst = (d / 1000.0) / (dt / 3600000.0);
            if (inst <= FM_SPEED_GLITCH) s_fm_speed = s_fm_speed * 0.4 + inst * 0.6;
            s_fm_sp_la = la; s_fm_sp_lo = lo; s_fm_sp_t = now;
        } else if (dt >= FM_SPEED_REBASE_MS) {
            s_fm_speed = 0;
            s_fm_sp_la = la; s_fm_sp_lo = lo; s_fm_sp_t = now;
        }
    }
    if (s_fm_eval_at && now - s_fm_eval_at < FM_MOVE_EVAL_MS) return;
    s_fm_eval_at = now;
    if (!s_fm_ref_valid) {
        s_fm_anc_la = la; s_fm_anc_lo = lo; s_fm_ref_valid = true; s_fm_state_since = 0; s_fm_moving = false;
        return;
    }
    double rd = fm_dist_m(s_fm_anc_la, s_fm_anc_lo, la, lo);
    if (!s_fm_moving) {
        if (rd > FM_MOVE_RADIUS_M) {
            if (!s_fm_state_since) s_fm_state_since = now;
            else if (now - s_fm_state_since >= FM_MOVE_DWELL_MS) {
                s_fm_moving = true; s_fm_anc_la = la; s_fm_anc_lo = lo; s_fm_state_since = 0;
            }
        } else {
            s_fm_state_since = 0;
            s_fm_anc_la += (la - s_fm_anc_la) / 8; /* follow slow GPS bias */
            s_fm_anc_lo += (lo - s_fm_anc_lo) / 8;
        }
    } else {
        if (rd > FM_MOVE_RADIUS_M) {
            s_fm_anc_la = la; s_fm_anc_lo = lo; s_fm_state_since = 0;
        } else if (!s_fm_state_since) s_fm_state_since = now;
        else if (now - s_fm_state_since >= FM_STOP_DWELL_MS) {
            s_fm_moving = false; s_fm_anc_la = la; s_fm_anc_lo = lo; s_fm_state_since = 0;
        }
    }
}

static int fm_tier_s(double kmh)
{
    double mps = kmh / 3.6;
    int s = mps < FM_IDLE_MPS ? FM_STATIONARY_S : mps < FM_WALK_MPS ? FM_WALK_S : mps < FM_FAST_MPS ? FM_FAST_S : FM_VFAST_S;
    return s < FM_MIN_GAP_S ? FM_MIN_GAP_S : s;
}

static void fm_maybe_send(void)
{
    if (!s_fm_share || s_fm_ch_idx <= 0 || !s_fm_ref_valid || !s_fm_have_key || !s_fm_online) return;
    uint32_t now = up_s();
    if (now - s_fm_fix_seen_up > FM_FIX_MAX_AGE_S) return; /* no fresh fix from the radio */
    int32_t la = s_fm_moving ? s_fm_cur_la : s_fm_anc_la;
    int32_t lo = s_fm_moving ? s_fm_cur_lo : s_fm_anc_lo;
    bool send = !s_fm_sent_valid;
    const char* why = "first";
    if (!send) {
        uint32_t el = now - s_fm_sent_t;
        if (s_fm_moving) {
            if (fm_dist_m(s_fm_sent_la, s_fm_sent_lo, la, lo) > FM_MOVE_THRESH_M) { send = el >= (uint32_t)fm_tier_s(s_fm_speed); why = "moving"; }
        } else if (el >= FM_STATIONARY_S) { send = true; why = "parked"; }
        if (el < FM_MIN_GAP_S) send = false;
    }
    if (!send) return;
    if (now < s_fm_holdoff) return; /* yield after hearing someone else's beacon */
    uint8_t p[FM_LEN];
    p[0] = FM_MAGIC;
    memcpy(p + 1, s_fm_self_key, 6);
    fm_wr_i32(p + 7, la);
    fm_wr_i32(p + 11, lo);
    double sp = s_fm_speed < 0 ? 0 : s_fm_speed > 255 ? 255 : s_fm_speed + 0.5;
    p[15] = (uint8_t)sp;
    if (!ble_transport_send_channel_data((uint8_t)s_fm_ch_idx, FM_DTYPE, p, FM_LEN)) return;
    s_fm_sent_valid = true;
    s_fm_sent_la = la; s_fm_sent_lo = lo; s_fm_sent_t = now;
    s_fm_n_sent++;
    snprintf(s_fm_last_reason, sizeof(s_fm_last_reason), "%s", why);
    ESP_LOGI("findmy", "beacon %lu (%s) ch %d %.5f %.5f %u km/h", (unsigned long)s_fm_n_sent, why, s_fm_ch_idx, la / 1e6, lo / 1e6, p[15]);
}

/* ---------- Master: telemetry requests, one member at a time ---------- */
static int fm_contact_of(const app_snapshot_t* s, const uint8_t* k)
{
    for (int i = 0; i < s->n_contacts; ++i) if (memcmp(s->contacts[i].pubkey, k, 6) == 0) return i;
    return -1;
}

static bool fm_start_round(const app_snapshot_t* s, int only, bool quiet = false)
{
    if (!s_fm_online) { if (!quiet) flash("Not connected to a radio"); return false; }
    s_fm_tgt_n = 0;
    for (int i = 0; i < FM_MAX; ++i) {
        if (!s_fm[i].used || (only >= 0 && i != only)) continue;
        if (fm_contact_of(s, s_fm[i].k) < 0) continue;
        s_fm_tgt[s_fm_tgt_n++] = i;
    }
    if (!s_fm_tgt_n) {
        if (quiet) return false;
        if (only < 0) flash("No members on your contact list to ask");
        else flash("Not on your contact list: cannot ask");
        return false;
    }
    s_fm_round = true;
    s_fm_tgt_i = 0;
    s_fm_req_id = 0;
    s_fm_next_req = up_s();
    s_fm_round_start = up_s();
    memset(s_fm_res, 0, sizeof(s_fm_res));
    s_fm_res_have = false;
    return true;
}

static void fm_stop_round(void)
{
    if (s_fm_req_m >= 0 && s_fm[s_fm_req_m].ask == FA_ASKING) s_fm[s_fm_req_m].ask = FA_NONE;
    s_fm_round = false;
    s_fm_req_id = 0;
    s_fm_req_m = -1;
}

static void fm_round_tick(const app_snapshot_t* s)
{
    uint32_t now = up_s();
    if (!s_fm_round) {
        if (s_fm_auto && s_fm_ivl && now >= s_fm_next_round && !fm_start_round(s, -1, true))
            s_fm_next_round = now + FM_ROUND_GAP_S; /* nobody to ask (or offline): look again in a minute */
        if (!s_fm_round) return;
    }
    mc_req_t r;
    ble_transport_req_get(&r);
    if (s_fm_req_id) {
        bool gone = r.id != s_fm_req_id;
        bool fin = !gone && (r.state == RS_DONE || r.state == RS_FAILED || r.state == RS_TIMEOUT || r.state == RS_IDLE);
        if (!gone && !fin) return;
        fm_member_t* m = s_fm_req_m >= 0 ? &s_fm[s_fm_req_m] : nullptr;
        uint8_t res = FA_NOANSWER, perm = FP_NOANS;
        if (!gone && r.state == RS_DONE && r.len > 8) {
            int32_t la, lo;
            if (m && m->used) { fm_tel_vals(m, r.data + 8, (int)r.len - 8); if (r.rtt_ms && (!m->ping_ms || fm_now() >= m->ping_t)) { m->ping_ms = r.rtt_ms; m->ping_t = fm_now(); } }
            int gk = fm_lpp_gps_kind(r.data + 8, (int)r.len - 8, &la, &lo);
            if (gk == 1) {
                res = FA_GPS; perm = FP_OK;
                if (m && m->used) { fm_fix(m, la, lo, FS_TELEM, fm_now(), -1, r.flood ? -1 : m->hops, 0, false); fm_relay_mark_v(m); }
            } else { res = FA_NOGPS; perm = gk == 0 ? FP_NOFIX : FP_NOLOC; }
        }
        if (m && m->used) { m->ask = res; m->perm = perm; }
        s_fm_res[res]++;
        s_fm_req_id = 0;
        s_fm_req_m = -1;
        s_fm_next_req = now + FM_REQ_GAP_S;
        return;
    }
    if (now < s_fm_next_req || s_fm_chk || s_fm_rf) return;
    if (r.state == RS_QUEUED || r.state == RS_WAITING) return; /* someone else's request in flight */
    while (s_fm_tgt_i < s_fm_tgt_n) {
        int mi = s_fm_tgt[s_fm_tgt_i++];
        if (!s_fm[mi].used) continue;
        int ci = fm_contact_of(s, s_fm[mi].k);
        if (ci < 0) continue;
        s_fm_req_id = ble_transport_request(RQ_TELEMETRY, s->contacts[ci].pubkey, nullptr, 0);
        if (!s_fm_req_id) { fm_stop_round(); return; }
        s_fm_req_m = mi;
        s_fm[mi].ask = FA_ASKING;
        return;
    }
    /* round finished */
    s_fm_round = false;
    s_fm_round_end = now;
    s_fm_res_have = true;
    if (s_fm_auto && s_fm_ivl) {
        uint32_t a = s_fm_round_start + (uint32_t)s_fm_ivl * 60u, b = now + FM_ROUND_GAP_S;
        s_fm_next_round = a > b ? a : b;
    }
}

/* ---------- tick: called every UI tick with the raw snapshot ---------- */
static void fm_layout(void);
static void fm_labels(void);
static void fm_refresh_controls(void);
static void fm_refresh_columns(void);
static void fm_boot_layout_check(void);
static void fm_log_layout(const char* when);

static void fm_mp_refresh(void);
static void fm_chk_tick(const app_snapshot_t* s);

/* ---------- Master relay + welcome notice ---------- */
/* Beacon, channel text, or this radio sent a packet on find-my. */
static bool fm_heard_on_group(uint8_t how)
{
    return how == FH_BEACON || how == FH_POST || how == FH_NAME;
}
static void fm_relay_mark_v(void* mv)
{
    fm_member_t* m = (fm_member_t*)mv;
    if (!s_fm_relay || !m || !m->used) return;
    if (!fm_heard_on_group(m->how)) {
        ESP_LOGI("findmy", "relay skip %s: not heard on find-my (%s)", m->name, fm_how_name(m->how));
        return;
    }
    m->rl_pend = true;
}
static uint32_t fm_wel_hash(const char* who)
{
    uint32_t gk = fm_group_key();
    uint32_t h = fm_fnv(2166136261u, (const uint8_t*)who, strlen(who));
    h = fm_fnv(h, (const uint8_t*)&gk, 4);
    return h ? h : 1;
}
static void fm_save_relay(void)
{
    nvs_handle_t h;
    if (nvs_open("findmy", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "rl", s_fm_relay ? 1 : 0);
    nvs_set_u8(h, "lm3", s_fm_lm);
    nvs_set_u8(h, "lmd", s_fm_desc ? 1 : 0);
    nvs_set_str(h, "wt", s_fm_wt);
    if (s_fm_wel_n) nvs_set_blob(h, "wel", s_fm_wel, (size_t)s_fm_wel_n * 4); else nvs_erase_key(h, "wel");
    nvs_commit(h);
    nvs_close(h);
}
/* A live "joined Find My" post on the group. Only the Master (relay on) welcomes, once per name and group. */
static void fm_welcome_heard(const app_snapshot_t* s, const char* who)
{
    if (!who[0] || strcmp(who, s->self.name) == 0) return;
    ESP_LOGI("findmy", "join announce heard from %s", who);
    if (!s_fm_relay) return;
    uint32_t h = fm_wel_hash(who);
    for (int i = 0; i < s_fm_wel_n; ++i) if (s_fm_wel[i] == h) { ESP_LOGI("findmy", "welcome: %s already welcomed", who); return; }
    for (int i = 0; i < s_fm_wl_n; ++i) if (strcmp(s_fm_wl[i], who) == 0) return;
    if (s_fm_wl_n >= 4) return;
    snprintf(s_fm_wl[s_fm_wl_n], MC_NAME_LEN, "%s", who);
    s_fm_wl_due[s_fm_wl_n++] = up_s() + 6;
    ESP_LOGI("findmy", "welcome: notice for %s queued", who);
}
static void fm_welcome_text(const app_snapshot_t* s, const char* who, char* out, size_t n)
{
    int lim = MC_MAX_TEXT - (int)strlen(s->self.name) - 2;
    if (lim > (int)n - 1) lim = (int)n - 1;
    if (lim < 1) { out[0] = 0; return; }
    char b[FM_WT_MAX + MC_NAME_LEN + 8];
    const char* p = strstr(s_fm_wt, "<name>");
    if (p) snprintf(b, sizeof(b), "%.*s%s%s", (int)(p - s_fm_wt), s_fm_wt, who, p + 6);
    else snprintf(b, sizeof(b), "%s", s_fm_wt);
    int k = (int)strlen(b);
    if (k > lim) { k = lim; while (k > 0 && ((uint8_t)b[k] & 0xC0) == 0x80) k--; } /* whole UTF-8 characters */
    memcpy(out, b, (size_t)k);
    out[k] = 0;
}
static int fm_b64_val(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}
/* Whole string, unpadded or padded Base64. -1 if empty, illegal, or trailing junk. */
static int fm_b64_dec(const char* s, uint8_t* out, int cap)
{
    int val = 0, bits = 0, n = 0, nd = 0;
    while (s && *s) {
        if (*s == '=') {
            if (!nd) return -1;
            while (*s == '=') s++;
            if (*s) return -1;
            break;
        }
        int d = fm_b64_val((unsigned char)*s++);
        if (d < 0) return -1;
        nd++;
        val = (val << 6) | d;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= cap) return -1;
            out[n++] = (uint8_t)((val >> bits) & 0xFF);
        }
    }
    if (!n || (nd & 3) == 1) return -1;
    return n;
}
/* Cairn TEAM location in a channel text. Microdegrees, or false. */
static bool fm_team_pos(const char* text, int32_t* la, int32_t* lo)
{
    if (!text || !text[0]) return false;
    const char* p = nullptr;
    bool tel = false;
    if (strncmp(text, "#TEL:", 5) == 0) { p = text + 5; tel = true; }
    else if (strncmp(text, "#T:", 3) == 0) p = text + 3;
    else return false;
    uint8_t raw[48];
    int n = fm_b64_dec(p, raw, (int)sizeof(raw));
    if (n < 0) return false;
    if (tel) {
        if (n != 11) return false;
    } else {
        if (n < 11) return false;
        int nodes = raw[10];
        int need = 11 + (nodes + 7) / 8;
        if (n < need) return false;
    }
    int32_t lat7 = fm_rd_be(raw), lon7 = fm_rd_be(raw + 4);
    if (lat7 < -900000000 || lat7 > 900000000 || lon7 < -1800000000 || lon7 > 1800000000) return false;
    int32_t a = lat7 / 10, o = lon7 / 10;
    if (!a && !o) return false;
    *la = a;
    *lo = o;
    return true;
}
static bool fm_self_name(const app_snapshot_t* s, const char* who)
{
    return who && who[0] && s->self.name[0] && fm_name_eq(s->self.name, who);
}
/* "ch N" is the placeholder used when a channel frame had no "name: text" split. */
static bool fm_plain_chan_name(const char* who, uint8_t chan)
{
    char b[12];
    snprintf(b, sizeof(b), "ch %u", chan);
    return strcmp(who, b) == 0;
}
static bool fm_key_zero(const uint8_t* k)
{
    return !k[0] && !k[1] && !k[2] && !k[3] && !k[4] && !k[5];
}
/* Exact chat-contact name, or the one case-insensitive match when no exact name exists. */
static int fm_contact_by_name(const app_snapshot_t* s, const char* who)
{
    int exact = -1, nexact = 0, fold = -1, nfold = 0;
    for (int c = 0; c < s->n_contacts; ++c) {
        if (s->contacts[c].type != MC_ADV_CHAT || !s->contacts[c].name[0]) continue;
        if (strcmp(s->contacts[c].name, who) == 0) { exact = c; nexact++; }
        if (fm_name_eq(s->contacts[c].name, who)) { fold = c; nfold++; }
    }
    if (nexact == 1) return exact;
    if (nexact == 0 && nfold == 1) return fold;
    return -1;
}
static void fm_forget(fm_member_t* m)
{
    bool saved = m->saved;
    fm_drop_objs(m);
    memset(m, 0, sizeof(*m));
    if (saved) fm_save_members();
    s_fm_pos_dirty = true;
}
/* Move a name-only member onto a contact key, keeping the newer fix. */
static void fm_bind_name(const app_snapshot_t* s, const char* who, int hit)
{
    const uint8_t* pk = s->contacts[hit].pubkey;
    for (int i = 0; i < FM_MAX; ++i) {
        fm_member_t* old = &s_fm[i];
        if (!old->used || old->how != FH_NAME || !fm_name_eq(old->name, who)) continue;
        fm_member_t* m = fm_find(pk);
        bool fresh = m == nullptr;
        if (!m) m = fm_add(pk, s->contacts[hit].name);
        if (!m || m == old) return;
        if (fresh) {
            m->how = FH_POST;
            m->gk = old->gk ? old->gk : fm_group_key();
            m->saved = true;
            m->contact = true;
        }
        if (old->src != FS_NONE)
            fm_fix(m, old->la, old->lo, old->src, old->t, old->speed, old->hops, old->snr4, old->have_snr);
        ESP_LOGI("findmy", "member %s is contact %s: kept on their key", old->name, m->name);
        fm_forget(old);
        return;
    }
}
static void fm_promote_names(const app_snapshot_t* s)
{
    uint32_t gk = fm_group_key();
    for (int i = 0; i < FM_MAX; ++i) {
        fm_member_t* old = &s_fm[i];
        if (!old->used || old->how != FH_NAME) continue;
        if (old->gk && old->gk != gk) continue;
        int hit = fm_contact_by_name(s, old->name);
        if (hit < 0) continue;
        const uint8_t* pk = s->contacts[hit].pubkey;
        if (fm_blocked(pk) || (s_fm_have_key && memcmp(pk, s_fm_self_key, 6) == 0)) continue;
        fm_bind_name(s, old->name, hit);
    }
}
/* Someone transmitted on the group and we have their key (beacon, relay sender). */
static void fm_note_key(const app_snapshot_t* s, const uint8_t* k, uint8_t how, const char* why)
{
    if (!k || fm_key_zero(k)) return;
    if (s_fm_have_key && memcmp(k, s_fm_self_key, 6) == 0) return;
    if (fm_blocked(k)) return;
    fm_member_t* prev = fm_find(k);
    if (prev) {
        /* Already listed from a relay or a hand-add. They just transmitted on find-my. */
        if (!fm_heard_on_group(prev->how)) {
            prev->how = how;
            prev->gk = fm_group_key();
            prev->saved = true;
            fm_save_members();
            ESP_LOGI("findmy", "member %s heard on find-my (%s); Master may relay them", prev->name, why);
        }
        return;
    }
    int ci = fm_contact_of(s, k);
    fm_member_t* m = fm_add(k, ci >= 0 ? s->contacts[ci].name : nullptr);
    if (!m) { ESP_LOGW("findmy", "member list full, %s not added", why); return; }
    m->how = how;
    m->gk = fm_group_key();
    m->saved = true;
    m->contact = ci >= 0;
    fm_save_members();
    ESP_LOGI("findmy", "member added: %s (%s on \"%s\" slot %d)", m->name, why, s_fm_ch, s_fm_ch_idx);
}
/* A channel-text sender. Real contact key when the name matches one contact, otherwise by name. */
static fm_member_t* fm_note_post(const app_snapshot_t* s, const char* who)
{
    if (!who || !who[0] || fm_self_name(s, who)) return nullptr;
    uint8_t syn[6];
    fm_name_key(who, syn);
    int hit = fm_contact_by_name(s, who);
    const uint8_t* key = syn;
    const char* nm = who;
    uint8_t how = FH_NAME;
    bool contact = false;
    if (hit >= 0) {
        const uint8_t* pk = s->contacts[hit].pubkey;
        if (fm_blocked(syn) || fm_blocked(pk) || fm_key_zero(pk)) return nullptr;
        if (s_fm_have_key && memcmp(pk, s_fm_self_key, 6) == 0) return nullptr;
        fm_bind_name(s, who, hit);
        key = pk;
        nm = s->contacts[hit].name;
        how = FH_POST;
        contact = true;
    } else if (fm_blocked(syn)) return nullptr;
    fm_member_t* m = fm_find(key);
    if (m) {
        if (!fm_heard_on_group(m->how)) {
            m->how = how;
            m->gk = fm_group_key();
            m->saved = true;
            m->contact = m->contact || contact;
            fm_save_members();
            ESP_LOGI("findmy", "member %s heard on find-my (posted); Master may relay them", m->name);
        }
        return m;
    }
    m = fm_add(key, nm);
    if (!m) { ESP_LOGW("findmy", "member list full, \"%s\" not added", who); return nullptr; }
    m->how = how;
    m->gk = fm_group_key();
    m->saved = true;
    m->contact = contact;
    fm_save_members();
    ESP_LOGI("findmy", "member added: %s (%s on \"%s\" slot %d)", m->name,
             how == FH_NAME ? "heard on find-my, not a contact yet" : "posted on find-my", s_fm_ch, s_fm_ch_idx);
    return m;
}

/* "join" / "joined Find My" posted on the group: the sender counts as invited and becomes a member, even if they were
 * removed by hand before. While I am joined, their Telemetry + Location flags are (re)tried at once. */
static void fm_join_heard(const app_snapshot_t* s, const char* who)
{
    if (!who || !who[0] || fm_self_name(s, who)) return;
    fm_unblock_name(who);
    int hit = fm_contact_by_name(s, who);
    if (hit >= 0) fm_blk_del(s->contacts[hit].pubkey);
    fm_save_join(); /* the block list lives there */
    fm_member_t* m = fm_note_post(s, who);
    if (m) {
        if (m->how != FH_NAME) fm_inv_mark(m->k);
        m->ap_n = 0;
        m->ap_t = 0;
        s_fm_pos_dirty = true;
        ESP_LOGI("findmy", "join heard from %s: invited and a member%s", m->name, m->how == FH_NAME ? " (not a contact yet)" : "");
    }
    fm_welcome_heard(s, who);
}

/* Client side: a relayed position on the chosen group only. Never overwrites a newer fix; never relayed again. */
static void fm_rx_relay(const app_snapshot_t* s, const chan_data_t* cd)
{
    int ch = s_fm_ch_idx;
    if (ch <= 0 || cd->chan != ch || !fm_slot_is_group(s, ch)) return;
    fm_note_key(s, cd->data + 16, FH_POST, "transmitted a relay on find-my");
    const uint8_t* k = cd->data + 1;
    int32_t la = fm_rd_i32(cd->data + 7), lo = fm_rd_i32(cd->data + 11);
    if (la < -90000000 || la > 90000000 || lo < -180000000 || lo > 180000000 || (!la && !lo)) return;
    if (s_fm_have_key && (memcmp(k, s_fm_self_key, 6) == 0 || memcmp(cd->data + 16, s_fm_self_key, 6) == 0)) return;
    fm_member_t* m = fm_find(k);
    if (!m) {
        if (fm_blocked(k)) return;
        int ci = fm_contact_of(s, k);
        m = fm_add(k, ci >= 0 ? s->contacts[ci].name : nullptr);
        if (!m) return;
        m->how = FH_RELAY;
        m->gk = fm_group_key();
        m->saved = true; /* in a Master update: a member, kept even before they are a contact */
        m->contact = ci >= 0;
        fm_save_members();
        ESP_LOGI("findmy", "member added: %s (in a Master update on \"%s\" slot %d%s)", m->name, s_fm_ch, ch, ci >= 0 ? "" : ", not a contact yet");
    }
    int32_t t = fm_now() - (int32_t)cd->data[22];
    if (m->src != FS_NONE && t <= m->t) { ESP_LOGI("findmy", "relay for %s ignored: we have a newer fix", m->name); return; }
    memcpy(m->rl_by, cd->data + 16, 6);
    fm_fix(m, la, lo, FS_RELAY, t, cd->data[15] ? (int)cd->data[15] : -1, -1, 0, false);
    ESP_LOGI("findmy", "relayed position for %s from %02x%02x%02x, age %u s", m->name, cd->data[16], cd->data[17], cd->data[18], cd->data[22]);
}
/* Master side: welcome notices first, then one relay; at least FM_TX_GAP_S between sends */
static void fm_relay_tick(const app_snapshot_t* s, uint32_t now)
{
    if (!s_fm_relay) { s_fm_wl_n = 0; return; }
    if (!s_fm_online || s_fm_ch_idx <= 0 || !fm_slot_is_group(s, s_fm_ch_idx) || now < s_fm_tx_next) return;
    if (s_fm_wl_n && now >= s_fm_wl_due[0]) {
        char txt[MC_MAX_TEXT + 1];
        fm_welcome_text(s, s_fm_wl[0], txt, sizeof(txt));
        if (txt[0]) ble_transport_send_channel((uint8_t)s_fm_ch_idx, txt);
        uint32_t h = fm_wel_hash(s_fm_wl[0]);
        if (s_fm_wel_n >= FM_WEL) { memmove(&s_fm_wel[0], &s_fm_wel[1], (FM_WEL - 1) * 4); s_fm_wel_n--; }
        s_fm_wel[s_fm_wel_n++] = h;
        fm_save_relay();
        ESP_LOGI("findmy", "welcome: notice sent to %s on \"%s\" (%u bytes)", s_fm_wl[0], s_fm_ch, (unsigned)strlen(txt));
        memmove(s_fm_wl[0], s_fm_wl[1], (size_t)(s_fm_wl_n - 1) * MC_NAME_LEN);
        memmove(&s_fm_wl_due[0], &s_fm_wl_due[1], (size_t)(s_fm_wl_n - 1) * 4);
        s_fm_wl_n--;
        s_fm_tx_next = now + FM_TX_GAP_S;
        return;
    }
    if (!s_fm_have_key) return;
    for (int i = 0; i < FM_MAX; ++i) {
        fm_member_t* m = &s_fm[i];
        if (!m->used || !m->rl_pend) continue;
        /* Telemetry of a radio heard on find-my. Never a relayed subject or a hand-added contact. */
        if (m->src != FS_TELEM || !fm_heard_on_group(m->how)) { m->rl_pend = false; continue; }
        if (m->rl_t && now - m->rl_t < FM_RELAY_MIN_S) continue;
        int32_t age = fm_now() - m->t;
        uint8_t p[FM_RLEN];
        p[0] = FM_RMAGIC;
        memcpy(p + 1, m->k, 6);
        fm_wr_i32(p + 7, m->la);
        fm_wr_i32(p + 11, m->lo);
        p[15] = (uint8_t)(m->speed > 0 ? (m->speed > 255 ? 255 : m->speed) : 0);
        memcpy(p + 16, s_fm_self_key, 6);
        p[22] = (uint8_t)(age < 0 ? 0 : age > 255 ? 255 : age);
        if (!ble_transport_send_channel_data((uint8_t)s_fm_ch_idx, FM_DTYPE, p, FM_RLEN)) return;
        m->rl_pend = false;
        m->rl_t = now;
        s_fm_n_relay++;
        s_fm_tx_next = now + FM_TX_GAP_S;
        ESP_LOGI("findmy", "relay %lu: %s %.5f %.5f age %u s on \"%s\"", (unsigned long)s_fm_n_relay, m->name, m->la / 1e6, m->lo / 1e6, p[22], s_fm_ch);
        return;
    }
}

/* Join / auto-share housekeeping, every UI tick */
static void fm_join_tick(const app_snapshot_t* s)
{
    uint32_t now = up_s();
    if (s_fm_join_ask && !s_sheet) { s_fm_join_ask = false; fm_join_prompt(s_fm_join_qr); s_fm_join_qr = false; }

    static uint32_t last;
    if (now != last) {
        last = now;
        uint32_t gk = fm_group_key();
        bool dirty = false;
        fm_promote_names(s); /* name-only senders adopt a contact key once the name matches */
        /* Names queued earlier this boot. New posts are added at once (fm_note_post). */
        for (int i = 0; i < s_fm_pn_n;) {
            int hit = -1, nhit = 0;
            for (int c = 0; c < s->n_contacts; ++c)
                if (s->contacts[c].type == MC_ADV_CHAT && strcmp(s->contacts[c].name, s_fm_pn[i]) == 0) { hit = c; nhit++; }
            bool drop = s_fm_pn_gk[i] != gk;
            if (!drop && nhit == 1) {
                const uint8_t* pk = s->contacts[hit].pubkey;
                if (!fm_blocked(pk) && !fm_find(pk) && !(s_fm_have_key && memcmp(pk, s_fm_self_key, 6) == 0)) {
                    fm_member_t* m = fm_add(pk, s->contacts[hit].name);
                    if (m) {
                        m->how = FH_POST; m->gk = gk; m->saved = true; m->contact = true; dirty = true;
                        ESP_LOGI("findmy", "member added: %s (posted on find-my earlier, now a contact)", m->name);
                    }
                }
                drop = true;
            }
            if (drop) { memmove(s_fm_pn[i], s_fm_pn[i + 1], (size_t)(s_fm_pn_n - i - 1) * MC_NAME_LEN);
                        memmove(&s_fm_pn_gk[i], &s_fm_pn_gk[i + 1], (size_t)(s_fm_pn_n - i - 1) * sizeof(uint32_t)); s_fm_pn_n--; }
            else i++;
        }
        /* beaconed before they were a contact: keep them once the contact exists; sharing ticks */
        int ns = 0;
        for (int i = 0; i < FM_MAX; ++i) {
            fm_member_t* m = &s_fm[i];
            if (!m->used) continue;
            int ci = fm_contact_of(s, m->k);
            bool shr = ci >= 0 && (s->contacts[ci].flags & (MC_CF_TBASE | MC_CF_TLOC)) == (MC_CF_TBASE | MC_CF_TLOC);
            if (shr) ns++;
            m->shr = shr;
            if (ci >= 0 && !m->saved && (m->how == FH_BEACON || m->how == FH_POST || m->how == FH_RELAY) && m->gk == gk) {
                m->saved = true; m->contact = true; dirty = true;
                ESP_LOGI("findmy", "member kept: %s (beaconed on find-my, now a contact)", m->name);
            }
        }
        s_fm_nshare = ns;
        if (dirty) { fm_save_members(); s_fm_pos_dirty = true; }
        /* A member that is not a contact yet (relayed, beacon only): add them from an advert this radio heard.
         * One try per member per boot, one per second; a contact-table write on my radio, nothing sent on the mesh. */
        if (s_fm_online && s->stage == CONN_ONLINE)
            for (int i = 0; i < FM_MAX; ++i) {
                fm_member_t* m = &s_fm[i];
                if (!m->used || m->contact || m->dc_try || m->how == FH_NAME) continue;
                if (fm_contact_of(s, m->k) >= 0) continue;
                contact_t c;
                bool amb = false;
                if (!app_state_find_discovered(m->k, 6, nullptr, &c, &amb) || amb) continue;
                m->dc_try = true;
                bool ok = ble_transport_add_contact(&c);
                ESP_LOGI("findmy", "member %s: added as a contact from a heard advert (%s)", c.name, ok ? "sent to radio" : "not sent");
                break;
            }
        if (s_fm_modes_pend && fm_joined() && s->self.other_have) { s_fm_modes_pend = false; fm_join_modes(s); }
    }

    /* beacons resume after a restart while joined */
    if (s_fm_resume && s_fm_online && fm_joined() && !s_fm_share) {
        s_fm_resume = false;
        fm_share_reset();
        s_fm_share = true;
        s_fm_gps_poll = 0;
        ble_transport_refresh_gps();
        ESP_LOGI("findmy", "joined: resumed sharing my location after restart (auto-share on)");
        mark();
    }

    fm_relay_tick(s, now);

    /* contact flags: one write at a time, only with the contact list loaded */
    if (!s_fm_online || s->stage != CONN_ONLINE || now < s_fm_wq_next) return;
    int pend = 0;
    ble_transport_flag_stats(nullptr, nullptr, &pend, nullptr);
    if (pend > 0) return;
    if (!s_fm_wq_n && fm_joined()) {
        for (int i = 0; i < FM_MAX; ++i) {
            fm_member_t* m = &s_fm[i];
            if (!m->used) continue;
            int ci = fm_contact_of(s, m->k);
            if (ci < 0) continue;
            const contact_t* c = &s->contacts[ci];
            if (c->type != MC_ADV_CHAT) continue;
            if ((c->flags & (MC_CF_TBASE | MC_CF_TLOC)) == (MC_CF_TBASE | MC_CF_TLOC)) continue;
            if (m->ap_n >= 3 || (m->ap_n && now - m->ap_t < 120)) continue;
            m->ap_t = now;
            m->ap_n++;
            fm_apk_add(c->pubkey);
            fm_save_join();
            fm_wq_push(c->pubkey, MC_CF_TBASE | MC_CF_TLOC, c->name);
            ESP_LOGI("findmy", "autoshare: allow Telemetry + Location for member %s (flags 0x%02x, try %u)", c->name, c->flags, m->ap_n);
            break;
        }
    }
    if (s_fm_wq_n) {
        fm_wq_t w = s_fm_wq[0];
        memmove(&s_fm_wq[0], &s_fm_wq[1], (size_t)(s_fm_wq_n - 1) * sizeof(fm_wq_t));
        s_fm_wq_n--;
        bool ok = ble_transport_set_contact_flags(w.key, MC_CF_TBASE | MC_CF_TLOC, w.val);
        ESP_LOGI("findmy", "autoshare: %s Telemetry + Location for %s: %s (%d more queued)", w.val ? "set" : "clear", w.name,
                 ok ? "sent to radio" : "not sent (offline)", s_fm_wq_n);
        s_fm_wq_next = now + 3;
    }
}

static void fm_tick(const app_snapshot_t* s)
{
    fm_load();
    if (!s_fm) return;
    fm_mp_refresh(); /* members list, if open */
    fm_chk_tick(s);  /* Add to Find My: permission check */
    fm_boot_layout_check();
    s_fm_online = s->stage == CONN_ONLINE || s->stage == CONN_SYNCING;
    if (s->self.have_key) { memcpy(s_fm_self_key, s->self.pubkey, 6); s_fm_have_key = true; }
    fm_maybe_resolve(s);

    /* beacons heard */
    chan_data_t cd;
    while (ble_transport_next_channel_data(&cd)) {
        if (cd.dtype == FM_DTYPE && cd.len == FM_RLEN && cd.data[0] == FM_RMAGIC) { fm_rx_relay(s, &cd); continue; }
        if (cd.dtype != FM_DTYPE || cd.len != FM_LEN || cd.data[0] != FM_MAGIC) continue;
        s_fm_holdoff = up_s() + FM_RX_HOLDOFF_S;
        if (cd.chan < MC_MAX_CHANNELS && fm_chan_usable(&s->channels[cd.chan], cd.chan)) {
            uint32_t hh = fm_chan_hash(&s->channels[cd.chan]);
            if (s_fm_bcn_hash[cd.chan] != hh) {
                s_fm_bcn_hash[cd.chan] = hh;
                ESP_LOGI("findmy", "SAR beacon heard on channel \"%s\" slot %u", s->channels[cd.chan].name, cd.chan);
                fm_resolve(s);
            }
        }
        /* frame 0x1B byte 4 is the radio's channel_idx (MeshCore companion_radio onChannelDataRecv); a beacon only
         * counts when it arrived on the chosen find-my slot and that slot still holds the same key */
        int ch = s_fm_ch_idx;
        if (ch <= 0 || cd.chan != ch || !fm_slot_is_group(s, ch)) continue;
        int32_t la = fm_rd_i32(cd.data + 7), lo = fm_rd_i32(cd.data + 11);
        if (la < -90000000 || la > 90000000 || lo < -180000000 || lo > 180000000 || (!la && !lo)) continue;
        if (s_fm_have_key && memcmp(cd.data + 1, s_fm_self_key, 6) == 0) continue;
        int ci = fm_contact_of(s, cd.data + 1);
        bool fresh = fm_find(cd.data + 1) == nullptr;
        if (fresh && fm_blocked(cd.data + 1)) continue; /* removed by hand: not auto-added again */
        fm_member_t* m = fm_add(cd.data + 1, ci >= 0 ? s->contacts[ci].name : nullptr);
        if (!m) continue;
        bool promoted = false;
        if (fresh) {
            m->how = FH_BEACON;
            m->gk = fm_group_key();
            ESP_LOGI("findmy", "member added: %s (SAR beacon on \"%s\" slot %d)", m->name, s_fm_ch, ch);
        } else if (!fm_heard_on_group(m->how)) {
            m->how = FH_BEACON;
            m->gk = fm_group_key();
            promoted = true;
            ESP_LOGI("findmy", "member %s heard on find-my (beacon); Master may relay them", m->name);
        }
        if (ci >= 0 && !m->saved) { m->contact = true; m->saved = true; fm_save_members(); }
        else if (promoted && m->saved) fm_save_members();
        int hops = cd.path_len == 0xFF ? -2 : (cd.path_len & 63);
        fm_fix(m, la, lo, FS_BEACON, fm_now(), cd.data[15], hops, cd.snr4, true);
        app_state_heard(cd.data + 1, nullptr);
    }

    /* members from text on the group channel: only posts that arrive now (never chat history: it stores slot
     * numbers, and a slot can have held another channel before), only once the channel table is read.
     * Every sender is added. A Cairn TEAM body (#TEL: / #T:) also records the position. */
    if (s_fm_ready && s_fm_pend == 0) {
        uint8_t pch;
        char who[MC_NAME_LEN];
        char body[MC_POST_TEXT];
        bool pjoin = false;
        while (app_state_next_chan_post_ex(&pch, who, sizeof(who), &pjoin, body, (int)sizeof(body))) {
            int ch = s_fm_ch_idx;
            if (ch <= 0 || pch != ch || !who[0] || !fm_slot_is_group(s, ch)) continue;
            if (fm_plain_chan_name(who, pch)) continue;
            if (pjoin) { fm_join_heard(s, who); continue; }
            fm_member_t* m = fm_note_post(s, who);
            if (!m) continue;
            int32_t la, lo;
            if (!fm_team_pos(body, &la, &lo)) continue;
            fm_fix(m, la, lo, FS_TEAM, fm_now(), -1, -1, 0, false);
            ESP_LOGI("findmy", "team location for %s: %.5f %.5f", m->name, m->la / 1e6, m->lo / 1e6);
        }
    }

    fm_join_tick(s);

    /* names, adverts, telemetry */
    for (int i = 0; i < FM_MAX; ++i) {
        fm_member_t* m = &s_fm[i];
        if (!m->used) continue;
        int ci = fm_contact_of(s, m->k);
        if (ci >= 0) {
            const contact_t* c = &s->contacts[ci];
            if (strcmp(m->name, c->name) != 0) { snprintf(m->name, sizeof(m->name), "%s", c->name); s_fm_pos_dirty = true; }
            m->contact = true;
            m->rt_n = c->path_len < 0 ? -1 : c->path_len;
            m->rt_hs = c->hash_sz ? c->hash_sz : 1;
            memcpy(m->rt_p, c->path, sizeof(m->rt_p));
            if ((c->lat_e6 || c->lon_e6) && (c->lat_e6 != m->adv_la || c->lon_e6 != m->adv_lo || c->last_advert != m->adv_ts)) {
                m->adv_la = c->lat_e6; m->adv_lo = c->lon_e6; m->adv_ts = c->last_advert;
                time_t wall = time(nullptr);
                int32_t t = fm_now();
                if (wall > 1700000000 && c->last_advert > 1600000000u && (uint32_t)wall >= c->last_advert)
                    t -= (int32_t)((uint32_t)wall - c->last_advert);
                fm_fix(m, c->lat_e6, c->lon_e6, FS_ADVERT, t, -1, -1, 0, false);
            }
        } else { m->contact = false; m->rt_n = -3; }
        const telpos_t* tp = telpos_find(m->k);
        if (tp && tp->t != m->tel_t) {
            m->tel_t = tp->t;
            fm_fix(m, tp->la, tp->lo, FS_TELEM, (int32_t)tp->t, -1, m->hops, 0, false);
            fm_relay_mark_v(m);
        }
    }

    /* me */
    double mla, mlo;
    bool had = s_fm_me_ok;
    int32_t ola = s_fm_me_la, olo = s_fm_me_lo;
    s_fm_me_ok = my_position(s, &mla, &mlo);
    if (s_fm_me_ok) {
        s_fm_me_la = (int32_t)lround(mla * 1e6); s_fm_me_lo = (int32_t)lround(mlo * 1e6);
        if (!had || ola != s_fm_me_la || olo != s_fm_me_lo) {
            s_fm_pos_dirty = true;
            bool add = s_fm_me_n == 0;
            if (!add) { int last = (s_fm_me_head + FM_TRAIL - 1) % FM_TRAIL; add = fm_dist_m(s_fm_me_tr_la[last], s_fm_me_tr_lo[last], s_fm_me_la, s_fm_me_lo) >= 3.0; }
            if (s->self.tel_gps) fm_trk_me(s_fm_me_la, s_fm_me_lo, s->self.tel_alt_cm, s->self.name); /* session track (own dedupe) */
            if (add && s->self.tel_gps) {
                s_fm_me_tr_la[s_fm_me_head] = s_fm_me_la; s_fm_me_tr_lo[s_fm_me_head] = s_fm_me_lo;
                s_fm_me_head = (s_fm_me_head + 1) % FM_TRAIL;
                if (s_fm_me_n < FM_TRAIL) s_fm_me_n++;
            }
        }
    }

    /* own beacon */
    if (s_fm_share) {
        uint32_t now = up_s();
        if (ble_transport_gps_state() == 2 && now - s_fm_gps_poll >= FM_GPS_POLL_S) { s_fm_gps_poll = now; ble_transport_refresh_gps(); }
        if (s->self.tel_have && s->self.tel_gps && s->self.tel_up_s != s_fm_fix_up && (s->self.tel_lat_e6 || s->self.tel_lon_e6)) {
            s_fm_fix_up = s->self.tel_up_s;
            s_fm_fix_seen_up = s->self.tel_up_s; /* when the radio's reading arrived */
            s_fm_cur_la = s->self.tel_lat_e6; s_fm_cur_lo = s->self.tel_lon_e6;
            fm_motion(s_fm_cur_la, s_fm_cur_lo);
        }
        fm_maybe_send();
    }

    fm_rf_tick(s); /* Details Refresh (only ever started by a tap) */

    /* Master requests and the timer only run on this tab */
    if (s_view != V_FIND) {
        if (s_fm_round) fm_stop_round();
        s_fm_auto = false;
    } else fm_round_tick(s);

    if (s_fm_vis) {
        static uint32_t last_sec;
        uint32_t sec = up_s();
        if (s_fm_pos_dirty) fm_layout();
        if (sec != last_sec) { last_sec = sec; fm_labels(); fm_refresh_controls(); }
    }
}

/* ---------- map drawing ---------- */
static void fm_clamp(void)
{
    double world = FM_TILE * (double)(1 << s_fm_z);
    if (s_fm_cx < 0) s_fm_cx = 0;
    if (s_fm_cy < 0) s_fm_cy = 0;
    if (s_fm_cx > world) s_fm_cx = world;
    if (s_fm_cy > world) s_fm_cy = world;
}
static void fm_center(double lat, double lon)
{
    s_fm_cx = fm_lon2x(lon, s_fm_z);
    s_fm_cy = fm_lat2y(lat, s_fm_z);
    fm_clamp();
}

static void fm_mark_cb(lv_event_t* e);

static lv_obj_t* fm_make_mark(uint32_t col, intptr_t ud)
{
    lv_obj_t* m = lv_obj_create(s_fm_tiles);
    lv_obj_remove_style_all(m);
    lv_obj_set_size(m, 200, 96);
    lv_obj_remove_flag(m, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(m, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* dot = lv_obj_create(m);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, 26, 26);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(col), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(dot, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_width(dot, 3, 0);
    lv_obj_align(dot, LV_ALIGN_TOP_MID, 0, 13);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* l = lv_label_create(m);
    lv_label_set_text(l, "");
    lv_obj_set_width(l, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(l, 196, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(l, FONT_META, 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    /* Same fixed navy-on-light-pill as Map pins (theme ink is white in dark mode). */
    lv_obj_set_style_text_color(l, lv_color_hex(0x1A2A44), 0);
    lv_obj_set_style_bg_color(l, lv_color_hex(0xF4F1EA), 0);
    lv_obj_set_style_bg_opa(l, LV_OPA_90, 0);
    lv_obj_set_style_radius(l, 6, 0);
    lv_obj_set_style_pad_hor(l, 4, 0);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 41);
    lv_obj_add_event_cb(m, fm_mark_cb, LV_EVENT_CLICKED, (void*)ud);
    return m;
}

static lv_obj_t* fm_make_line(uint32_t col)
{
    lv_obj_t* ln = lv_line_create(s_fm_tiles);
    lv_obj_set_pos(ln, 0, 0);
    lv_obj_set_style_line_width(ln, 4, 0);
    lv_obj_set_style_line_color(ln, lv_color_hex(col), 0);
    lv_obj_set_style_line_opa(ln, LV_OPA_70, 0);
    lv_obj_set_style_line_rounded(ln, true, 0);
    lv_obj_remove_flag(ln, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_to_index(ln, FM_GC * FM_GR); /* above the tiles, under the pins */
    return ln;
}

static void fm_place_trail(lv_obj_t* ln, lv_point_precise_t* pts, const int32_t* tla, const int32_t* tlo, int n, int head,
                           int32_t la, int32_t lo, double left, double top)
{
    int k = 0;
    for (int i = 0; i < n; ++i) {
        int j = (head - n + i + FM_TRAIL) % FM_TRAIL;
        pts[k].x = (lv_value_precise_t)lround(fm_lon2x(tlo[j] / 1e6, s_fm_z) - left);
        pts[k].y = (lv_value_precise_t)lround(fm_lat2y(tla[j] / 1e6, s_fm_z) - top);
        k++;
    }
    if (la || lo) {
        lv_value_precise_t x = (lv_value_precise_t)lround(fm_lon2x(lo / 1e6, s_fm_z) - left);
        lv_value_precise_t y = (lv_value_precise_t)lround(fm_lat2y(la / 1e6, s_fm_z) - top);
        if (!k || pts[k - 1].x != x || pts[k - 1].y != y) { pts[k].x = x; pts[k].y = y; k++; }
    }
    if (k < 2) { lv_obj_add_flag(ln, LV_OBJ_FLAG_HIDDEN); return; }
    lv_obj_set_size(ln, s_fm_w, s_fm_h);
    lv_line_set_points(ln, pts, (uint32_t)k);
    lv_obj_remove_flag(ln, LV_OBJ_FLAG_HIDDEN);
}

static void fm_member_text(const fm_member_t* m, char* out, size_t n)
{
    if (s_fm_lm != FL_NAME && m->src != FS_NONE) {
        char f[40];
        fm_field_text(m, s_fm_lm, f, sizeof(f));
        snprintf(out, n, "%s\n%s%s", m->name, f, m->src == FS_RELAY ? " (relay)" : "");
        return;
    }
    if (m->src == FS_NONE) {
        snprintf(out, n, "%s\n%s", m->name, m->ask == FA_ASKING ? "asking..." : "no position yet");
        return;
    }
    char age[16];
    fm_age(fm_now() - m->t, age, sizeof(age));
    int k = snprintf(out, n, "%s\n%s %s", m->name, m->src == FS_BEACON ? "beacon" : m->src == FS_TELEM ? "telemetry" : m->src == FS_RELAY ? "via Master" : m->src == FS_TEAM ? "team" : "advert", age);
    if (m->speed > 0 && k < (int)n) k += snprintf(out + k, n - k, " %d km/h", m->speed);
    int hp = m->hops == -1 && m->rt_n >= 0 ? m->rt_n : m->hops;
    if (hp == -2 && k < (int)n) k += snprintf(out + k, n - k, " direct");
    else if (hp >= 0 && k < (int)n) k += snprintf(out + k, n - k, " %d hop%s", hp, hp == 1 ? "" : "s");
    if (m->have_snr && k < (int)n) snprintf(out + k, n - k, " %.1fdB", m->snr4 / 4.0);
}

static void fm_layout(void)
{
    if (!s_fm_tiles || !s_fm) return;
    double left = s_fm_cx - s_fm_w / 2.0, top = s_fm_cy - s_fm_h / 2.0;
    if (map_tiles_ready()) {
        map_tiles_frame(s_fm_z);
        int tx0 = (int)floor(left / FM_TILE), ty0 = (int)floor(top / FM_TILE);
        for (int r = 0; r < FM_GR; ++r)
            for (int c = 0; c < FM_GC; ++c) {
                int i = r * FM_GC + c;
                int32_t tx = tx0 + c, ty = ty0 + r;
                int px = (int)lround(tx * (double)FM_TILE - left), py = (int)lround(ty * (double)FM_TILE - top);
                lv_obj_t* img = s_fm_img[i];
                bool in_view = px < s_fm_w && py < s_fm_h && px + FM_TILE > 0 && py + FM_TILE > 0;
                const uint8_t* buf = in_view ? map_tile(s_fm_z, tx, ty) : nullptr;
                if (!buf) { lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN); s_fm_dsc[i].data = nullptr; continue; }
                lv_obj_set_pos(img, px, py);
                if (s_fm_dsc[i].data != buf) {
                    lv_obj_invalidate(img);
                    s_fm_dsc[i].data = buf;
                    lv_image_set_src(img, &s_fm_dsc[i]);
                }
                lv_obj_remove_flag(img, LV_OBJ_FLAG_HIDDEN);
            }
    } else {
        for (int i = 0; i < FM_GC * FM_GR; ++i) { lv_obj_add_flag(s_fm_img[i], LV_OBJ_FLAG_HIDDEN); s_fm_dsc[i].data = nullptr; }
    }
    if (map_tiles_ready()) lv_obj_add_flag(s_fm_nomap, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(s_fm_nomap, LV_OBJ_FLAG_HIDDEN);

    for (int i = 0; i < FM_MAX; ++i) {
        fm_member_t* m = &s_fm[i];
        if (!m->used) continue;
        uint32_t col = fm_col(i);
        if (!m->line) m->line = fm_make_line(col);
        if (!m->mark) {
            m->mark = fm_make_mark(col, i);
            m->dot = lv_obj_get_child(m->mark, 0);
            m->lbl = lv_obj_get_child(m->mark, 1);
        }
        fm_place_trail(m->line, m->pts, m->tr_la, m->tr_lo, m->n_tr, m->tr_head, m->la, m->lo, left, top);
        if (m->src == FS_NONE) { lv_obj_add_flag(m->mark, LV_OBJ_FLAG_HIDDEN); continue; }
        int px = (int)(fm_lon2x(m->lo / 1e6, s_fm_z) - left), py = (int)(fm_lat2y(m->la / 1e6, s_fm_z) - top);
        if (px < -100 || py < -60 || px > s_fm_w + 100 || py > s_fm_h + 20) { lv_obj_add_flag(m->mark, LV_OBJ_FLAG_HIDDEN); continue; }
        lv_obj_remove_flag(m->mark, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(m->mark, px - 100, py - 26);
        lv_obj_set_style_border_color(m->dot, lv_color_hex(m->src == FS_RELAY ? 0x555555 : 0xFFFFFF), 0); /* relayed: dark ring */
    }
    /* me */
    if (!s_fm_me_line) s_fm_me_line = fm_make_line(C_RED);
    if (!s_fm_me_mark) s_fm_me_mark = fm_make_mark(C_RED, -1);
    fm_place_trail(s_fm_me_line, s_fm_me_pts, s_fm_me_tr_la, s_fm_me_tr_lo, s_fm_me_n, s_fm_me_head, s_fm_me_la, s_fm_me_lo, left, top);
    if (s_fm_me_ok) {
        int px = (int)(fm_lon2x(s_fm_me_lo / 1e6, s_fm_z) - left), py = (int)(fm_lat2y(s_fm_me_la / 1e6, s_fm_z) - top);
        if (px < -100 || py < -60 || px > s_fm_w + 100 || py > s_fm_h + 20) lv_obj_add_flag(s_fm_me_mark, LV_OBJ_FLAG_HIDDEN);
        else {
            lv_obj_remove_flag(s_fm_me_mark, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_pos(s_fm_me_mark, px - 100, py - 26);
            set_lbl(lv_obj_get_child(s_fm_me_mark, 1), s_fm_share ? "Me\nsharing" : "Me");
        }
    } else lv_obj_add_flag(s_fm_me_mark, LV_OBJ_FLAG_HIDDEN);
    s_fm_pos_dirty = false;
    fm_labels();
}

/* Pin texts and freshness colours; only what changed gets redrawn. */
static void fm_labels(void)
{
    if (!s_fm) return;
    char txt[96];
    int32_t now = fm_now();
    for (int i = 0; i < FM_MAX; ++i) {
        fm_member_t* m = &s_fm[i];
        if (!m->used || !m->lbl || m->src == FS_NONE) continue;
        fm_member_text(m, txt, sizeof(txt));
        set_lbl(m->lbl, txt);
        int32_t age = now - m->t;
        uint8_t fresh = age < 120 ? 0 : age < 600 ? 1 : 2;
        if ((uint8_t)(uintptr_t)lv_obj_get_user_data(m->lbl) != fresh + 1) {
            lv_obj_set_user_data(m->lbl, (void*)(uintptr_t)(fresh + 1));
            /* Colours chosen to stay readable on the light name pill. */
            lv_obj_set_style_text_color(m->lbl, lv_color_hex(fresh == 0 ? 0x1A2A44 : fresh == 1 ? 0x9A6700 : 0x4B5563), 0);
            lv_obj_set_style_bg_opa(m->dot, fresh < 2 ? LV_OPA_COVER : LV_OPA_50, 0);
        }
    }
}

static void fm_tiles_cb(void) { if (s_fm_vis) fm_layout(); }

static void fm_set_zoom(int z)
{
    if (z < FM_ZMIN) z = FM_ZMIN;
    if (z > FM_ZMAX) z = FM_ZMAX;
    if (z == s_fm_z) return;
    double f = ldexp(1.0, z - s_fm_z);
    s_fm_cx *= f; s_fm_cy *= f;
    s_fm_z = z;
    fm_clamp();
    char b[8];
    snprintf(b, sizeof(b), "z%d", s_fm_z);
    set_lbl(s_fm_zlbl, b);
    fm_layout();
}
static void fm_zin_cb(lv_event_t*) { fm_set_zoom(s_fm_z + 1); }
static void fm_zout_cb(lv_event_t*) { fm_set_zoom(s_fm_z - 1); }
static void fm_me_cb(lv_event_t*)
{
    if (s_fm_me_ok) fm_center(s_fm_me_la / 1e6, s_fm_me_lo / 1e6);
    else fm_center(FM_HOME_LAT, FM_HOME_LON);
    fm_layout();
}
/* Fit everyone (and me) on the screen. */
static void fm_fit(void)
{
    if (!s_fm) return;
    double mnx = 1e18, mny = 1e18, mxx = -1e18, mxy = -1e18;
    int n = 0;
    auto add = [&](int32_t la, int32_t lo) {
        double x = fm_lon2x(lo / 1e6, 0), y = fm_lat2y(la / 1e6, 0);
        mnx = x < mnx ? x : mnx;
        mxx = x > mxx ? x : mxx;
        mny = y < mny ? y : mny;
        mxy = y > mxy ? y : mxy;
        n++;
    };
    for (int i = 0; i < FM_MAX; ++i) if (s_fm[i].used && s_fm[i].src != FS_NONE) add(s_fm[i].la, s_fm[i].lo);
    if (s_fm_me_ok) add(s_fm_me_la, s_fm_me_lo);
    if (!n) { fm_center(FM_HOME_LAT, FM_HOME_LON); return; }
    int z = FM_ZMAX;
    if (n > 1) {
        while (z > FM_ZMIN) {
            double f = (double)(1 << z);
            if ((mxx - mnx) * f < s_fm_w - 160 && (mxy - mny) * f < s_fm_h - 160) break;
            z--;
        }
    } else z = 15;
    if (z < FM_ZMAX) z++;
    s_fm_z = z;
    s_fm_cx = (mnx + mxx) / 2 * (double)(1 << z);
    s_fm_cy = (mny + mxy) / 2 * (double)(1 << z);
    fm_clamp();
    char b[8];
    snprintf(b, sizeof(b), "z%d", s_fm_z);
    set_lbl(s_fm_zlbl, b);
}
static void fm_fit_cb(lv_event_t*) { fm_fit(); fm_layout(); }
static void fm_refresh_cb(lv_event_t*) { map_tiles_retry_missing(); map_sd_kick(); fm_layout(); }

static void fm_drag_cb(lv_event_t*)
{
    lv_indev_t* in = lv_indev_active();
    if (!in) return;
    lv_point_t v;
    lv_indev_get_vect(in, &v);
    if (!v.x && !v.y) return;
    s_fm_cx -= v.x;
    s_fm_cy -= v.y;
    fm_clamp();
    fm_layout();
}

static void fm_set_visible(bool on)
{
    s_fm_vis = on;
    if (on) s_fm_resolve_need = true;
    if (!on || !s_fm_map) return;
    map_sd_kick();
    lv_obj_update_layout(lv_obj_get_parent(s_fm_box));
    int w = lv_obj_get_width(s_fm_map), h = lv_obj_get_height(s_fm_map);
    ESP_LOGI("findmy", "map view %dx%d (box %dx%d, screen %dx%d), tile grid %dx%d = %dx%d px", w, h,
             (int)lv_obj_get_width(s_fm_box), (int)lv_obj_get_height(s_fm_box),
             (int)lv_obj_get_width(lv_obj_get_parent(s_fm_box)), (int)lv_obj_get_height(lv_obj_get_parent(s_fm_box)),
             FM_GC, FM_GR, FM_GC * FM_TILE, FM_GR * FM_TILE);
    fm_log_layout("tab open");
    if (w > 0) s_fm_w = w;
    if (h > 0) s_fm_h = h;
    if (!s_fm_centered) {
        s_fm_centered = true;
        fm_fit();
    }
    fm_layout();
    fm_refresh_controls();
}

/* GPS used for sharing: 0 none, 1 present but off, 2 usable. With the GPS source on Local or Auto the
 * Tab5's own M5 GPS module counts (a fix is awaited like the radio's); Companion keeps the paired
 * radio's GPS only. Same 0/1/2 meaning as ble_transport_gps_state(). */
static int8_t fm_gps_state(void)
{
    int8_t g = ble_transport_gps_state();
#ifdef UI_HAS_MBUS
    if (m5_gps_source() == M5_GPS_SRC_COMPANION) return g;
    m5_gps_info_t st;
    if (m5_gps_get(&st) && st.present) return 2;
#endif
    return g;
}

/* ---------- controls ---------- */
static void fm_refresh_controls(void)
{
    if (!s_fm_box || !s_fm) return;
    char t[320];
    fm_refresh_columns();

    int mem = 0, placed = 0;
    for (int i = 0; i < FM_MAX; ++i) if (s_fm[i].used) { mem++; if (s_fm[i].src != FS_NONE) placed++; }
    char st[150];
    fm_state_text(st, sizeof(st));
    int k = snprintf(t, sizeof(t), "%s  -  %d member%s, %d on map", st, mem, mem == 1 ? "" : "s", placed);
    if (k >= (int)sizeof(t)) k = sizeof(t) - 1;
    uint32_t now = up_s();
    if (s_fm_ch_idx > 0 && k < (int)sizeof(t) - 1) {
        if (fm_joined()) k += snprintf(t + k, sizeof(t) - k, "\nJoined - sharing with %d member%s", s_fm_nshare, s_fm_nshare == 1 ? "" : "s");
        else k += snprintf(t + k, sizeof(t) - k, "\nNot joined - gear > Join find-my & share");
        if (k >= (int)sizeof(t)) k = sizeof(t) - 1;
    }
    if (s_fm_ch_idx <= 0) { if (s_fm_ready && !s_fm_pend && k < (int)sizeof(t)) k += snprintf(t + k, sizeof(t) - k, "\nTap the gear to pick, create or rescan"); }
    else if (s_fm_share) {
        int8_t g = fm_gps_state();
        if (g != 2) k += snprintf(t + k, sizeof(t) - k, "\nSharing paused: the radio's GPS is off");
        else if (!s_fm_ref_valid || now - s_fm_fix_seen_up > FM_FIX_MAX_AGE_S) k += snprintf(t + k, sizeof(t) - k, "\nSharing: waiting for a GPS fix");
        else if (s_fm_sent_valid) {
            char a[16];
            fm_age((int32_t)(now - s_fm_sent_t), a, sizeof(a));
            k += snprintf(t + k, sizeof(t) - k, "\nSharing: %lu beacon%s, last %s ago (%s, %s)", (unsigned long)s_fm_n_sent,
                          s_fm_n_sent == 1 ? "" : "s", a, s_fm_moving ? "moving" : "parked", s_fm_last_reason);
        } else k += snprintf(t + k, sizeof(t) - k, "\nSharing: about to send");
        uint32_t ok, bad;
        ble_transport_channel_data_stats(&ok, &bad);
        if (bad && k < (int)sizeof(t)) k += snprintf(t + k, sizeof(t) - k, " - radio refused %lu", (unsigned long)bad);
    }
    if (s_fm_round && k < (int)sizeof(t)) {
        const char* who = s_fm_req_m >= 0 ? s_fm[s_fm_req_m].name : "...";
        k += snprintf(t + k, sizeof(t) - k, "\nAsking %s (%d of %d)", who, s_fm_tgt_i, s_fm_tgt_n);
    } else if (s_fm_res_have && k < (int)sizeof(t)) {
        k += snprintf(t + k, sizeof(t) - k, "\nLast ask: %d with GPS, %d no GPS, %d no answer", s_fm_res[FA_GPS], s_fm_res[FA_NOGPS], s_fm_res[FA_NOANSWER]);
    }
    if (s_fm_auto && !s_fm_round && k < (int)sizeof(t)) {
        char a[16];
        fm_age(s_fm_next_round > now ? (int32_t)(s_fm_next_round - now) : 0, a, sizeof(a));
        snprintf(t + k, sizeof(t) - k, " - next in %s", a);
    }
    set_lbl(s_fm_status, t);
    { /* fixed width = text width up to the room between the columns, so a wrapped second line is never cut
       * (LV_SIZE_CONTENT + max_width + padding measures one line too few) */
        const int side = FM_FAB + 24 + 8, maxw = M_SCREEN_W - 2 * side;
        lv_point_t sz;
        lv_text_get_size(&sz, t, FONT_META, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        int w = sz.x + 24 + 2;
        lv_obj_set_width(s_fm_status, w < maxw ? w : maxw);
    }
}

/* group picker */
static uint8_t s_fm_pick_idx[10];
static void fm_pick_group(int i)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    uint8_t ci = s_fm_pick_idx[i];
    if (ci >= MC_MAX_CHANNELS || !fm_chan_usable(&snap.channels[ci], ci)) return;
    if (ci == s_fm_ch_idx && fm_chan_hash(&snap.channels[ci]) == s_fm_sel_hash) { if (!fm_joined()) s_fm_join_ask = true; return; }
    bool same_group = s_fm_sel_hash && fm_chan_hash(&snap.channels[ci]) == s_fm_sel_hash;
    if (!same_group) {
        if (s_fm_share) { s_fm_share = false; fm_share_reset(); }
        fm_stop_round();
        s_fm_auto = false;
        fm_clear_all();
    }
    fm_select(&snap, ci);
    ESP_LOGI("findmy", "chosen channel \"%s\" slot %u", snap.channels[ci].name, ci);
    snprintf(s_fm_logged, sizeof(s_fm_logged), "found channel \"%s\" slot %u (chosen)", snap.channels[ci].name, ci);
    s_fm_pos_dirty = true;
    flash(same_group ? "Group selected" : "Group changed: members start fresh");
    mark();
    if (!fm_joined()) s_fm_join_ask = true; /* first time on this group: Join & share? */
}
static void fm_show_qr(int)
{
    if (s_fm_ch_idx <= 0) return;
    s_page_chan = (uint8_t)s_fm_ch_idx;
    open_page(P_CHAN, nullptr, false);
}
static void fm_rescan(int)
{
    if (!s_fm_online) { flash("Not connected to a radio"); return; }
    ble_transport_rescan_channels();
    memset(s_fm_logged, 0, sizeof(s_fm_logged)); /* log the result again */
    s_fm_resolve_need = true;
    flash("Re-reading the radio's channels");
    mark();
}
static void fm_create_yes(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (!ble_transport_channels_ready()) { toast("Not ready", "The radio's channels are still loading. Try again in a moment."); return; }
    fm_resolve(&snap);
    int ex = fm_named_slot();
    if (ex > 0) {
        s_fm_pick_idx[0] = (uint8_t)ex;
        fm_pick_group(0);
        flash("find-my already exists: using it");
        return;
    }
    int limit = ble_transport_channel_slots();
    if (limit < 1) limit = 8;
    if (limit > MC_MAX_CHANNELS) limit = MC_MAX_CHANNELS;
    int slot = -1;
    for (int i = 1; i < limit; ++i) if (!snap.channels[i].present) { slot = i; break; } /* never slot 0 (Public) */
    if (slot < 0) { toast("No free channel slot", "Delete a channel on the Channels tab first."); return; }
    uint8_t secret[16];
    esp_fill_random(secret, sizeof(secret));
    uint8_t idx = 0;
    int rc = ble_transport_set_channel(slot, FM_DEFAULT_CH, secret, MC_CHAN_PRIVATE, &idx);
    if (rc != 0 || idx == 0) { memset(secret, 0, sizeof(secret)); toast("Could not create the channel", chan_err(rc)); return; }
    channel_t nc = {};
    snprintf(nc.name, sizeof(nc.name), "%s", FM_DEFAULT_CH);
    nc.present = true; nc.have_secret = true; nc.kind = MC_CHAN_PRIVATE;
    memcpy(nc.secret, secret, 16);
    memset(secret, 0, sizeof(secret));
    if (s_fm_share) { s_fm_share = false; fm_share_reset(); }
    fm_clear_all();
    snprintf(s_fm_ch, sizeof(s_fm_ch), "%s", FM_DEFAULT_CH);
    s_fm_sel_hash = fm_chan_hash(&nc);
    s_fm_sel_skey = fm_secret_hash(&nc);
    memset(&nc, 0, sizeof(nc));
    s_fm_sel_saved = true;
    s_fm_ch_idx = idx;
    s_fm_ch_kind = MC_CHAN_PRIVATE;
    fm_save_cfg();
    ESP_LOGI("findmy", "created channel \"%s\" slot %u", FM_DEFAULT_CH, idx);
    /* Join & share first, then the QR for others to join */
    s_fm_join_qr = true;
    s_fm_join_ask = true;
}
static void fm_create(int)
{
    sheet_item_t it[2] = { item(LV_SYMBOL_PLUS "   Create channel", fm_create_yes, 0, C_BLUE), item("Cancel", nullptr) };
    sheet_open("Create private channel \"find-my\"?",
               "No find-my channel was found on your radio. This adds a new private channel with a random key. "
               "Nothing is sent over the mesh. Others join by scanning its QR code, which opens next.", it, 2);
}
/* A private channel named find-my was added by hand (invite: name + key): make it the group and offer Join. */
static void fm_adopt_group(const char* name, const uint8_t* key, uint8_t idx)
{
    fm_load();
    if (!s_fm || !name || !key || idx == 0) return;
    channel_t nc = {};
    snprintf(nc.name, sizeof(nc.name), "%s", name);
    nc.present = true; nc.have_secret = true; nc.kind = MC_CHAN_PRIVATE;
    memcpy(nc.secret, key, 16);
    uint32_t sk = fm_secret_hash(&nc);
    if (!(s_fm_sel_skey && sk == s_fm_sel_skey)) {
        if (s_fm_share) { s_fm_share = false; fm_share_reset(); }
        fm_stop_round();
        s_fm_auto = false;
        fm_clear_all();
    }
    snprintf(s_fm_ch, sizeof(s_fm_ch), "%s", name);
    s_fm_sel_hash = fm_chan_hash(&nc);
    s_fm_sel_skey = sk;
    memset(&nc, 0, sizeof(nc));
    s_fm_sel_saved = true;
    s_fm_ch_idx = idx;
    s_fm_ch_kind = MC_CHAN_PRIVATE;
    fm_save_cfg();
    s_fm_pos_dirty = true;
    ESP_LOGI("findmy", "invite entered: channel \"%s\" slot %u is now the Find My group", name, idx);
}
static void fm_on_channel_added(const char* name, const uint8_t* key, uint8_t kind, uint8_t idx)
{
    if (!name || !key || kind != MC_CHAN_PRIVATE || idx == 0 || !fm_name_is_findmy(name)) return;
    fm_adopt_group(name, key, idx);
    if (!fm_joined()) { s_fm_join_qr = false; s_fm_join_ask = true; }
}
static void fm_use_existing(int)
{
    int ex = fm_named_slot();
    if (ex <= 0) return;
    s_fm_pick_idx[0] = (uint8_t)ex;
    fm_pick_group(0);
}
static void fm_group_cb(lv_event_t*)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    s_fm_online = snap.stage == CONN_ONLINE || snap.stage == CONN_SYNCING;
    s_fm_ready = ble_transport_channels_ready();
    s_fm_pend = s_fm_online ? ble_transport_channels_pending() : 0;
    fm_resolve(&snap);
    sheet_item_t it[12];
    int n = 0;
    char l[48];
    /* find-my candidates first, labelled; then the other private channels */
    for (int pass = 0; pass < 2; ++pass)
        for (int j = 1; j < MC_MAX_CHANNELS && n < 7; ++j) {
            int pos = fm_cand_pos(j);
            int i = j;
            if (pass == 0) { if (j > s_fm_n_cand) break; i = s_fm_cand[j - 1]; pos = j - 1; }
            else if (pos >= 0) continue;
            const channel_t* c = &snap.channels[i];
            if (!fm_chan_usable(c, i)) continue;
            if (pass == 1 && c->kind != MC_CHAN_PRIVATE) continue; /* other hashtag channels are never offered */
            const char* tag = pos < 0 ? "" : s_fm_cand_tag[pos] == 1 ? " find-my" : s_fm_cand_tag[pos] == 2 ? " hashtag" : " beacons";
            snprintf(l, sizeof(l), "%s %.15s  slot %d%s", i == s_fm_ch_idx ? LV_SYMBOL_OK : "   ", c->name, i, tag);
            s_fm_pick_idx[n] = (uint8_t)i;
            it[n] = item(l, fm_pick_group, n, pos >= 0 ? C_BLUE : C_INK);
            n++;
        }
    if (s_fm_ch_idx > 0 && !fm_joined() && n < 11) it[n++] = item(LV_SYMBOL_OK "   Join find-my & share", fm_s_join, 0, C_BLUE);
    if (n < 11) it[n++] = item(LV_SYMBOL_REFRESH "   Rescan radio channels", fm_rescan, 0, C_BLUE);
    if (s_fm_ch_idx > 0 && n < 11) it[n++] = item(LV_SYMBOL_IMAGE "   Show QR to invite", fm_show_qr, 0, C_BLUE);
    int ex = fm_named_slot();
    if (ex > 0 && ex != s_fm_ch_idx && n < 11) {
        snprintf(l, sizeof(l), LV_SYMBOL_OK "   find-my exists: use slot %d", ex);
        it[n++] = item(l, fm_use_existing, 0, C_BLUE);
    } else if (ex <= 0 && s_fm_ready && !s_fm_pend && s_fm_online && n < 11)
        it[n++] = item(LV_SYMBOL_PLUS "   Create private channel find-my", fm_create, 0, C_BLUE);
    it[n++] = item("Cancel", nullptr);
    static char body[320];
    char st[150];
    fm_state_text(st, sizeof(st));
    snprintf(body, sizeof(body), "%s.\nChannels named find-my (any case, with or without # - _ or spaces) and channels "
             "where SAR position beacons arrive are listed first. Public is never used.", st);
    sheet_open("Find My group", body, it, n);
}

/* share my location */
static void fm_share_yes(int)
{
    if (s_fm_ch_idx <= 0) return;
    fm_share_reset();
    s_fm_share = true;
    s_fm_gps_poll = 0;
    ble_transport_refresh_gps();
    fm_save_join(); /* while joined, beacons resume after a restart */
    flash("Sharing my location");
    mark();
}
static void fm_gps_on(int) { ble_transport_set_gps(true); flash("Turning the radio's GPS on"); }
static void fm_share_cb(lv_event_t*)
{
    if (s_fm_share) { s_fm_share = false; fm_share_reset(); fm_save_join(); flash("Stopped sharing my location"); mark(); fm_gpx_ask(true); return; }
    if (s_fm_ch_idx <= 0) { toast("Choose a group first", "Pick or create a private channel with the group button."); return; }
    int8_t g = fm_gps_state();
    if (g == 0) { toast("No GPS on this radio", "Sharing needs a GPS in the paired radio, or the Tab5 GPS module (GPS source Local or Auto)."); return; }
    if (g != 2) {
        sheet_item_t it[2] = { item(LV_SYMBOL_GPS "   Turn on radio GPS", fm_gps_on, 0, C_BLUE), item("Cancel", nullptr) };
        sheet_open("The radio's GPS is off", "Sharing uses the paired radio's GPS (or the Tab5 GPS module with GPS source Local or Auto). Turn it on, then tap Share again.", it, 2);
        return;
    }
    fm_share_check(); /* member permissions first, then the consent (fm_share_consent) */
}
static void fm_share_consent(int)
{
    if (fm_joined()) { fm_share_yes(0); return; } /* Join was the consent */
    static char body[600];
    snprintf(body, sizeof(body),
             "Your radio sends a 16-byte position beacon on the private channel \"%s\" when you move (at most every %d s) "
             "and every 9 min when parked. Everyone in that channel sees where you are. Never sent on Public. "
             "%s%s", s_fm_ch, FM_MIN_GAP_S, fm_joined() ? "You have joined, so it starts again after a restart until you turn it off or leave." : "Stops when you turn it off or restart.",
             s_fm_ch_kind == MC_CHAN_HASHTAG ? " WARNING: this is a hashtag channel - anyone who knows its name can read it." : "");
    sheet_item_t it[2] = { item(LV_SYMBOL_GPS "   Start sharing", fm_share_yes, 0, C_RED), item("Cancel", nullptr) };
    sheet_open("Share my location?", body, it, 2);
}

/* Master: request positions */
static void fm_req_cb(lv_event_t*)
{
    if (s_fm_round) { fm_stop_round(); s_fm_auto = false; flash("Stopped asking"); mark(); fm_gpx_ask(true); return; }
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    fm_start_round(&snap, -1);
    if (s_fm_round) flash("Asking each member in turn");
    mark();
}

static void fm_set_ivl(uint16_t m)
{
    s_fm_ivl = m > FM_IVL_MAX_MIN ? FM_IVL_MAX_MIN : m;
    fm_save_cfg();
    if (!s_fm_ivl) { s_fm_auto = false; flash("Auto requests off"); mark(); return; }
    /* choosing an interval is the tap that starts it */
    s_fm_auto = true;
    uint32_t now = up_s();
    s_fm_next_round = (s_fm_round_end && now < s_fm_round_end + FM_ROUND_GAP_S) ? s_fm_round_end + FM_ROUND_GAP_S : now;
    char t[64];
    snprintf(t, sizeof(t), "Asks every %u min while this tab is open", s_fm_ivl);
    flash(t);
    mark();
}
static void fm_ivl_pick(int m) { fm_set_ivl((uint16_t)m); }
static void fm_auto_start(int) { fm_set_ivl(s_fm_ivl); }
static void fm_auto_stop(int) { s_fm_auto = false; if (s_fm_round) fm_stop_round(); flash("Auto requests paused"); mark(); }
static void fm_ivl_save(void)
{
    const char* v = gf_val(0);
    char* end = nullptr;
    long m = strtol(v, &end, 10);
    while (end && *end == ' ') end++;
    if (!v[0] || !end || *end || m < 1 || m > FM_IVL_MAX_MIN) { gf_msg("Whole minutes from 1 to 720"); return; }
    gf_close();
    fm_set_ivl((uint16_t)m);
}
static void fm_ivl_custom(int)
{
    static char cur[8];
    snprintf(cur, sizeof(cur), "%u", s_fm_ivl ? s_fm_ivl : 20);
    const char* l[1] = { "Minutes between rounds" };
    const char* v[1] = { cur };
    gf_show("Custom interval", "1 to 720 minutes. Each round asks every member once, a few seconds apart. "
            "There is always at least 1 minute between rounds.", 1, l, v, fm_ivl_save);
}
static void fm_auto_cb(lv_event_t*)
{
    sheet_item_t it[12];
    int n = 0;
    char l[40];
    if (s_fm_ivl && !s_fm_auto) { snprintf(l, sizeof(l), LV_SYMBOL_PLAY "   Start: every %u min", s_fm_ivl); it[n++] = item(l, fm_auto_start, 0, C_BLUE); }
    if (s_fm_auto) it[n++] = item(LV_SYMBOL_PAUSE "   Pause", fm_auto_stop, 0, C_RED);
    static const uint16_t opts[] = { 0, 1, 2, 5, 10, 15, 30 };
    for (unsigned i = 0; i < sizeof(opts) / sizeof(opts[0]); ++i) {
        if (opts[i]) snprintf(l, sizeof(l), "%s Every %u min", s_fm_ivl == opts[i] ? LV_SYMBOL_OK : "    ", opts[i]);
        else snprintf(l, sizeof(l), "%s Off", s_fm_ivl == 0 ? LV_SYMBOL_OK : "    ");
        it[n++] = item(l, fm_ivl_pick, opts[i]);
    }
    bool custom = s_fm_ivl && s_fm_ivl != 1 && s_fm_ivl != 2 && s_fm_ivl != 5 && s_fm_ivl != 10 && s_fm_ivl != 15 && s_fm_ivl != 30;
    snprintf(l, sizeof(l), "%s Custom...%s", custom ? LV_SYMBOL_OK : "    ", custom ? "" : "");
    it[n++] = item(l, fm_ivl_custom);
    it[n++] = item("Cancel", nullptr);
    sheet_open("Request positions automatically",
               "Asks each member for telemetry in turn. Every ask is a mesh transmission. Runs only while this tab is open "
               "and stops when you leave it.", it, n);
}

/* member sheet */
static void fm_m_ask(int)
{
    if (s_fm_sheet_m < 0) return;
    if (s_fm_round) { flash("Already asking: wait for this round"); return; }
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    fm_start_round(&snap, s_fm_sheet_m);
    mark();
}
static void fm_m_center(int)
{
    if (s_fm_sheet_m < 0 || !s_fm[s_fm_sheet_m].used || s_fm[s_fm_sheet_m].src == FS_NONE) return;
    if (s_fm_z < 15) s_fm_z = 15;
    fm_center(s_fm[s_fm_sheet_m].la / 1e6, s_fm[s_fm_sheet_m].lo / 1e6);
    char b[8]; snprintf(b, sizeof(b), "z%d", s_fm_z); set_lbl(s_fm_zlbl, b);
    fm_layout();
}
static int fm_sheet_contact(const app_snapshot_t* s, const fm_member_t* m)
{
    int ci = fm_contact_of(s, m->k);
    if (ci < 0 && m->name[0]) ci = fm_contact_by_name(s, m->name);
    return ci;
}
static void fm_m_compass(int)
{
    if (s_fm_sheet_m < 0 || !s_fm[s_fm_sheet_m].used) return;
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int ci = fm_sheet_contact(&snap, &s_fm[s_fm_sheet_m]);
    if (ci < 0) {
        toast("Not in Contacts", "Add this person to Contacts to open the compass.");
        return;
    }
    ui_compass_open(snap.contacts[ci].pubkey);
}
static void fm_m_follow(int)
{
    if (s_fm_sheet_m < 0 || !s_fm[s_fm_sheet_m].used) return;
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int ci = fm_sheet_contact(&snap, &s_fm[s_fm_sheet_m]);
    if (ci < 0) {
        toast("Not in Contacts", "Add this person to Contacts to follow them on the map.");
        return;
    }
    ui_follow_leader_open(snap.contacts[ci].pubkey);
}
static void fm_m_msg(int)
{
    if (s_fm_sheet_m < 0) return;
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int ci = fm_contact_of(&snap, s_fm[s_fm_sheet_m].k);
    if (ci >= 0) open_dm(ci);
}
static void fm_m_remove(int) { if (s_fm_sheet_m >= 0 && s_fm[s_fm_sheet_m].used) { fm_remove(&s_fm[s_fm_sheet_m]); flash("Removed from the group"); mark(); } }


static void fm_m_add_contact(int)
{
    if (s_fm_sheet_m < 0 || !s_fm[s_fm_sheet_m].used) return;
    const fm_member_t* m = &s_fm[s_fm_sheet_m];
    s_from_live_card = false;
    s_menu_have_chan = false;
    sender_menu(m->name, m->how == FH_NAME ? nullptr : m->k, m->how == FH_NAME ? 0 : 6);
}

static void fm_member_sheet(int mi)
{
    if (mi < 0 || mi >= FM_MAX || !s_fm[mi].used) return;
    s_fm_sheet_m = mi;
    const fm_member_t* m = &s_fm[mi];
    static char body[400];
    int k = 0;
    if (m->src != FS_NONE) {
        char age[16];
        fm_age(fm_now() - m->t, age, sizeof(age));
        k += snprintf(body + k, sizeof(body) - k, "From %s, %s ago. %.5f, %.5f",
                      m->src == FS_BEACON ? "a beacon" : m->src == FS_TELEM ? "telemetry" : m->src == FS_RELAY ? "a Master relay" : m->src == FS_TEAM ? "a team location" : "its advert", age, m->la / 1e6, m->lo / 1e6);
        if (m->speed >= 0) k += snprintf(body + k, sizeof(body) - k, ", %d km/h", m->speed);
        if (m->hops == -2) k += snprintf(body + k, sizeof(body) - k, ", direct");
        else if (m->hops >= 0) k += snprintf(body + k, sizeof(body) - k, ", %d hop%s", m->hops, m->hops == 1 ? "" : "s");
        if (m->have_snr) k += snprintf(body + k, sizeof(body) - k, ", SNR %.1f dB", m->snr4 / 4.0);
        if (s_fm_me_ok) {
            double d = dist_km(s_fm_me_la / 1e6, s_fm_me_lo / 1e6, m->la / 1e6, m->lo / 1e6);
            k += snprintf(body + k, sizeof(body) - k, ". %.2f km %s of you", d, compass(s_fm_me_la / 1e6, s_fm_me_lo / 1e6, m->la / 1e6, m->lo / 1e6));
        }
        k += snprintf(body + k, sizeof(body) - k, ".");
    } else k += snprintf(body + k, sizeof(body) - k, "No position yet.");
    if (m->ask == FA_NOGPS) snprintf(body + k, sizeof(body) - k, " Last ask: answered without a position (location not allowed or no GPS fix).");
    else if (m->ask == FA_NOANSWER) snprintf(body + k, sizeof(body) - k, " Last ask: no answer (out of range, or telemetry not allowed for you).");
    sheet_item_t it[8];
    int n = 0;
    if (m->contact) it[n++] = item(LV_SYMBOL_REFRESH "   Request position now", fm_m_ask, 0, C_BLUE);
    if (m->src != FS_NONE) it[n++] = item(LV_SYMBOL_GPS "   Centre on map", fm_m_center);
    it[n++] = item(LV_SYMBOL_GPS "   Compass", fm_m_compass);
    it[n++] = item(LV_SYMBOL_GPS "   Follow on map", fm_m_follow);
    if (m->contact) it[n++] = item(LV_SYMBOL_ENVELOPE "   Message", fm_m_msg);
    if (m->contact && !m->shr && n < 7) it[n++] = item(LV_SYMBOL_UPLOAD "   Send find-my invite by DM...", fm_m_invite, 0, C_BLUE);
    if (!m->contact) it[n++] = item(LV_SYMBOL_PLUS "   Add to contacts", fm_m_add_contact, 0, C_BLUE);
    it[n++] = item(LV_SYMBOL_TRASH "   Remove from group", fm_m_remove, 0, C_RED);
    it[n++] = item("Close", nullptr);
    sheet_open(m->name, body, it, n);
}
static void fm_mark_cb(lv_event_t* e)
{
    int mi = (int)(intptr_t)lv_event_get_user_data(e);
    if (mi < 0) { if (s_fm_me_ok) flash(s_fm_share ? "You - sharing your location" : "You - not sharing"); return; }
    fm_member_sheet(mi);
}

static void fm_help(int)
{
    toast("Letting the Master ask",
          "Request positions sends a telemetry request to each member. Their radio only answers with a position if: "
          "you are on its contact list; its telemetry setting allows you (Base and Location: \"Allow all\", or "
          "\"Per contact\" with your contact allowed); and it has a GPS that is on. Any app can set this; it is stored in "
          "their radio. Repeaters and rooms only answer an admin who is logged in. Your side: Settings > Allow my location to "
          "members, or a contact's menu > Permissions.");
}
/* ---------- invite by DM: the group's name + key, in the same meshcore://channel/add link the QR shows ----------
 * Only after the user reads the preview and presses Send. Split into "(i/n) " parts of at most MC_MAX_TEXT bytes. */
static uint8_t s_fm_iv_key[32];
static char    s_fm_iv_name[MC_NAME_LEN];
static bool    s_fm_iv_add;
static char    s_fm_iv_parts[3][MC_MAX_TEXT + 1];
static int     s_fm_iv_np;
static int fm_inv_build(const app_snapshot_t* s)
{
    s_fm_iv_np = 0;
    if (s_fm_ch_idx <= 0 || s_fm_ch_idx >= MC_MAX_CHANNELS) return 0;
    const channel_t* ch = &s->channels[s_fm_ch_idx];
    if (!ch->present || !ch->have_secret) return 0;
    char hex[40];
    to_hex(ch->secret, 16, hex);
    char url[160];
    int k = snprintf(url, sizeof(url), "meshcore://channel/add?name=");
    for (const char* p = ch->name; *p && k + 4 < (int)sizeof(url); ++p) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '-' || c == '_' || c == '.') url[k++] = (char)c;
        else k += snprintf(url + k, sizeof(url) - k, "%%%02X", c);
    }
    snprintf(url + k, sizeof(url) - k, "&secret=%s", hex);
    char full[480];
    int len = snprintf(full, sizeof(full), "Join %s to share locations; by joining you agree your location is shared with the group. "
                       "Private channel name: %s key: %s Add it: %s", ch->name, ch->name, hex, url);
    if (len >= (int)sizeof(full)) len = sizeof(full) - 1;
    const int lim = MC_MAX_TEXT;
    const int body = lim - 6; /* room for "(i/n) " */
    if (len <= lim) { memcpy(s_fm_iv_parts[0], full, (size_t)len); s_fm_iv_parts[0][len] = 0; s_fm_iv_np = 1; return 1; }
    int pos = 0, np = 0, cut[4];
    while (pos < len && np < 3) {
        int e = pos + body;
        if (e >= len) e = len;
        else { int sp = e; while (sp > pos + body / 2 && full[sp] != ' ') sp--; if (full[sp] == ' ') e = sp; }
        cut[np++] = pos;
        pos = e;
        while (pos < len && full[pos] == ' ') pos++;
        cut[np] = pos;
        if (np == 3 && pos < len) return 0; /* too long */
    }
    for (int i = 0; i < np; ++i) {
        int a = cut[i], b = (i + 1 < np) ? cut[i + 1] : len;
        while (b > a && full[b - 1] == ' ') b--;
        snprintf(s_fm_iv_parts[i], sizeof(s_fm_iv_parts[i]), "(%d/%d) %.*s", i + 1, np, b - a, full + a);
    }
    s_fm_iv_np = np;
    return np;
}
static fm_member_t* fm_chk_add(uint8_t perm, bool fix, int32_t la, int32_t lo);
static void fm_inv_send(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (snap.stage != CONN_ONLINE && snap.stage != CONN_SYNCING) { toast("Not connected", "Connect your radio first."); return; }
    if (find_contact(&snap, s_fm_iv_key) < 0) { toast("Not a contact", "They are no longer on your contacts."); return; }
    for (int i = 0; i < s_fm_iv_np; ++i) ble_transport_send_dm(s_fm_iv_key, s_fm_iv_parts[i]);
    fm_inv_mark(s_fm_iv_key);
    ESP_LOGI("findmy", "invite DM sent to %s (%d part%s, group \"%s\")", s_fm_iv_name, s_fm_iv_np, s_fm_iv_np == 1 ? "" : "s", s_fm_ch);
    if (s_fm_iv_add && !fm_find(s_fm_iv_key)) fm_chk_add(s_fm_chk_res, false, 0, 0);
    flash(s_fm_iv_add ? "Invite sent and added to Find My" : "Invite sent");
    mark();
}
static void fm_inv_preview(void)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (s_fm_ch_idx <= 0) { toast("No group", "Pick or create the find-my channel first."); return; }
    if (!fm_inv_build(&snap)) { toast("Key not known", "The radio has not sent this channel's key yet. Rescan channels and try again."); return; }
    static char body[760];
    int o = snprintf(body, sizeof(body), "Sends %d direct message%s to %.30s with the %s name and key. Anyone with the key can read "
                     "and post in %s.\n", s_fm_iv_np, s_fm_iv_np == 1 ? "" : "s", s_fm_iv_name, s_fm_ch, s_fm_ch);
    for (int i = 0; i < s_fm_iv_np && o < (int)sizeof(body); ++i) o += snprintf(body + o, sizeof(body) - o, "\n%s\n", s_fm_iv_parts[i]);
    static char title[48];
    snprintf(title, sizeof(title), "Invite %.28s?", s_fm_iv_name);
    sheet_item_t it[2] = { item(LV_SYMBOL_UPLOAD "   Send", fm_inv_send, 0, C_RED), item("Cancel", nullptr) };
    sheet_open(title, body, it, 2);
}
static void fm_inv_from_chk(int)
{
    memcpy(s_fm_iv_key, s_fm_chk_key, 32);
    snprintf(s_fm_iv_name, sizeof(s_fm_iv_name), "%s", s_fm_chk_name);
    s_fm_iv_add = true;
    fm_inv_preview();
}
static void fm_m_invite(int)
{
    if (s_fm_sheet_m < 0 || !s_fm[s_fm_sheet_m].used) return;
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int ci = fm_contact_of(&snap, s_fm[s_fm_sheet_m].k);
    if (ci < 0) {
        s_from_live_card = false;
        s_menu_have_chan = false;
        sender_menu(s_fm[s_fm_sheet_m].name, s_fm[s_fm_sheet_m].how == FH_NAME ? nullptr : s_fm[s_fm_sheet_m].k,
                    s_fm[s_fm_sheet_m].how == FH_NAME ? 0 : 6);
        return;
    }
    memcpy(s_fm_iv_key, snap.contacts[ci].pubkey, 32);
    snprintf(s_fm_iv_name, sizeof(s_fm_iv_name), "%s", snap.contacts[ci].name);
    s_fm_iv_add = false;
    fm_inv_preview();
}

/* contact menu entry: send the find-my invite by DM to this contact (preview first; nothing is sent
 * until Send is tapped on the preview sheet). */
static void act_fm_invite(int)
{
    if (s_fm_ch_idx <= 0) { toast("No Find My group", "Pick or create the find-my channel first (Find My tab)."); return; }
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int ci = find_contact(&snap, s_menu_key);
    if (ci < 0) return;
    memcpy(s_fm_iv_key, snap.contacts[ci].pubkey, 32);
    snprintf(s_fm_iv_name, sizeof(s_fm_iv_name), "%s", snap.contacts[ci].name);
    s_fm_iv_add = false;
    fm_inv_preview();
}

/* contact menu entry: Add to Find My checks permissions first (one telemetry request, started by the user) */
static fm_member_t* fm_chk_add(uint8_t perm, bool fix, int32_t la, int32_t lo)
{
    fm_blk_del(s_fm_chk_key);
    fm_unblock_name(s_fm_chk_name);
    fm_save_join();
    fm_member_t* m = fm_add(s_fm_chk_key, s_fm_chk_name);
    if (!m) { toast("Group is full", "Remove someone first (32 members at most)."); return nullptr; }
    m->saved = true;
    m->how = FH_MANUAL;
    m->gk = fm_group_key();
    m->contact = true;
    m->perm = perm;
    if (fix) { fm_fix(m, la, lo, FS_TELEM, fm_now(), -1, s_fm_chk_hops, 0, false); m->ask = FA_GPS; fm_relay_mark_v(m); }
    else m->ask = perm == FP_NOANS ? FA_NOANSWER : perm == FP_UNK ? FA_NONE : FA_NOGPS;
    fm_save_members();
    ESP_LOGI("findmy", "member added: %s (by hand, check %d)", m->name, perm);
    mark();
    return m;
}
static void fm_chk_start(void);
static void fm_chk_cancel(int) { if (s_fm_chk) ESP_LOGI("findmy", "permission check cancelled: %s", s_fm_chk_name); s_fm_chk = 0; s_fm_chk_id = 0; }
static void fm_chk_anyway(int) { if (fm_chk_add(s_fm_chk_res, false, 0, 0)) flash("Added to the Find My group"); }
static void fm_chk_retry(int) { fm_chk_start(); }
static uint32_t fm_chk_wait_s(void) { return s_fm_chk_hops < 0 ? 60u : (uint32_t)(30 + 10 * (s_fm_chk_hops > 6 ? 6 : s_fm_chk_hops)); }
static void fm_chk_start(void)
{
    s_fm_chk = 1;
    s_fm_chk_id = 0;
    s_fm_chk_t0 = up_s();
    s_fm_chk_dl = s_fm_chk_t0 + fm_chk_wait_s();
    static char body[220];
    snprintf(body, sizeof(body), "Asking %.40s for telemetry once, to see whether Find My will get their location (%s, up to %lu s).",
             s_fm_chk_name, s_fm_chk_hops < 0 ? "no known path: flood" : s_fm_chk_hops == 0 ? "direct" : "via repeaters",
             (unsigned long)fm_chk_wait_s());
    sheet_item_t it[1] = { item("Cancel", fm_chk_cancel) };
    sheet_open("Checking permissions...", body, it, 1);
    ESP_LOGI("findmy", "permission check: %s (path %d), wait %lu s", s_fm_chk_name, s_fm_chk_hops, (unsigned long)fm_chk_wait_s());
}
static void fm_chk_result(uint8_t perm, int32_t la, int32_t lo, const char* why)
{
    s_fm_chk = 0;
    s_fm_chk_id = 0;
    s_fm_chk_res = perm;
    ESP_LOGI("findmy", "permission check %s: result %d (%s)", s_fm_chk_name, perm, why);
    static char body[320];
    if (perm == FP_OK) {
        if (!fm_chk_add(FP_OK, true, la, lo)) return;
        snprintf(body, sizeof(body), "%.40s allows location. Added to Find My at %.5f, %.5f.", s_fm_chk_name, la / 1e6, lo / 1e6);
        sheet_item_t it[1] = { item("OK", nullptr) };
        sheet_open("Location OK", body, it, 1);
    } else if (perm == FP_NOFIX) {
        if (!fm_chk_add(FP_NOFIX, false, 0, 0)) return;
        snprintf(body, sizeof(body), "%.40s allows location, but their device has no GPS fix (GPS off, indoors or still searching). "
                 "Added to Find My: their position shows once they have a fix.", s_fm_chk_name);
        sheet_item_t it[1] = { item("OK", nullptr) };
        sheet_open("Allowed, but no GPS fix", body, it, 1);
    } else if (perm == FP_NOLOC) {
        snprintf(body, sizeof(body), "%.40s allows telemetry but not location. They must change it on their own radio: "
                 "Permissions for you > Location on (with Location \"Allow flagged contacts\"), or Location \"Allow all\".", s_fm_chk_name);
        sheet_item_t it[3] = { item(LV_SYMBOL_UPLOAD "   Send invite by DM...", fm_inv_from_chk, 0, C_BLUE),
                               item(LV_SYMBOL_PLUS "   Add anyway", fm_chk_anyway, 0, C_BLUE), item("Cancel", nullptr) };
        sheet_open("No location permission", body, it, 3);
    } else {
        snprintf(body, sizeof(body), "No answer from %.40s: telemetry denied, out of range, or no route. If denied, they must allow you on "
                 "their own radio (Permissions for you: Telemetry + Location, or Allow all).", s_fm_chk_name);
        sheet_item_t it[4] = { item(LV_SYMBOL_UPLOAD "   Send invite by DM...", fm_inv_from_chk, 0, C_BLUE),
                               item(LV_SYMBOL_PLUS "   Add anyway", fm_chk_anyway, 0, C_BLUE),
                               item(LV_SYMBOL_REFRESH "   Retry", fm_chk_retry, 0, C_BLUE), item("Cancel", nullptr) };
        sheet_open("No answer", body, it, 4);
    }
}
static void fm_chk_tick(const app_snapshot_t* s)
{
    (void)s;
    if (!s_fm_chk) return;
    mc_req_t r;
    ble_transport_req_get(&r);
    uint32_t now = up_s();
    if (s_fm_chk == 1) {
        if (!s_fm_online) { fm_chk_result(FP_NOANS, 0, 0, "not connected to a radio"); return; }
        bool busy = s_fm_req_id || s_fm_rf_id || r.state == RS_QUEUED || r.state == RS_WAITING;
        if (busy) { if (now >= s_fm_chk_dl) fm_chk_result(FP_NOANS, 0, 0, "radio busy with another request"); return; }
        s_fm_chk_id = ble_transport_request(RQ_TELEMETRY, s_fm_chk_key, nullptr, 0);
        if (!s_fm_chk_id) { fm_chk_result(FP_NOANS, 0, 0, "request not queued"); return; }
        s_fm_chk = 2;
        s_fm_chk_t0 = now;
        s_fm_chk_dl = now + fm_chk_wait_s();
        return;
    }
    bool gone = r.id != s_fm_chk_id;
    if (!gone && r.state == RS_WAITING && r.est_ms) { /* the radio's own estimate for this path */
        uint32_t e = s_fm_chk_t0 + r.est_ms * 3u / 2000u + 5u;
        if (e > s_fm_chk_dl) s_fm_chk_dl = e;
    }
    bool fin = gone || r.state == RS_DONE || r.state == RS_FAILED || r.state == RS_TIMEOUT || r.state == RS_IDLE;
    if (!fin && now < s_fm_chk_dl) return;
    if (!gone && r.state == RS_DONE && r.len > 8) {
        int32_t la = 0, lo = 0;
        int k = fm_lpp_gps_kind(r.data + 8, (int)r.len - 8, &la, &lo);
        fm_chk_result(k == 1 ? FP_OK : k == 0 ? FP_NOFIX : FP_NOLOC, la, lo, "reply");
    } else fm_chk_result(FP_NOANS, 0, 0, gone ? "request replaced" : r.state == RS_FAILED ? "send failed" :
                         r.state == RS_TIMEOUT ? "radio timeout" : !fin ? "our timeout" : "empty reply");
}
static void act_fm_toggle(int)
{
    if (!s_fm) return;
    fm_member_t* m = fm_find(s_menu_key);
    if (m) { fm_remove(m); flash("Removed from the Find My group"); mark(); return; }
    if (s_fm_chk) { flash("Still checking someone else: wait or cancel"); return; }
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int ci = find_contact(&snap, s_menu_key);
    if (ci < 0 || !s_fm_online) { /* cannot ask: add as before */
        fm_blk_del(s_menu_key);
        if (ci >= 0) fm_unblock_name(snap.contacts[ci].name);
        fm_save_join();
        m = fm_add(s_menu_key, ci >= 0 ? snap.contacts[ci].name : nullptr);
        if (!m) { toast("Group is full", "Remove someone first (32 members at most)."); return; }
        m->saved = true;
        m->how = FH_MANUAL;
        m->gk = fm_group_key();
        m->contact = ci >= 0;
        fm_save_members();
        ESP_LOGI("findmy", "member added: %s (by hand, unchecked: %s)", m->name, ci < 0 ? "not a contact" : "offline");
        flash(ci < 0 ? "Added (not on contacts: permissions not checked)" : "Added (not connected: permissions not checked)");
        mark();
        return;
    }
    memcpy(s_fm_chk_key, snap.contacts[ci].pubkey, 32);
    snprintf(s_fm_chk_name, sizeof(s_fm_chk_name), "%s", snap.contacts[ci].name);
    s_fm_chk_hops = snap.contacts[ci].path_len;
    fm_chk_start();
}

/* ---------- layout: actions on the left, map controls on the right, settings behind the gear ----------
 * Icons: Material Icons subset (Apache 2.0) built with lv_font_conv into fm_icons_NN.c. */
extern "C" {
LV_FONT_DECLARE(FM_ICON_FONT_SYM)
}
#define FMI_SETTINGS   "\xEE\xA2\xB8"
#define FMI_MYLOC      "\xEE\x95\x9C"
#define FMI_LOC_ON     "\xEE\x83\x88"
#define FMI_SHARE_LOC  "\xEF\x81\x9F"
#define FMI_SCHEDULE   "\xEE\xA2\xB5"
#define FMI_GROUP      "\xEE\x9F\xAF"
#define FMI_SEARCHING  "\xEE\x86\xB7"
#define FMI_ADD        "\xEE\x85\x85"
#define FMI_REMOVE     "\xEE\x85\x9B"
#define FMI_FIT        "\xEE\x95\xAB"
#define FMI_REFRESH    "\xEE\x97\x95"
#define FMI_DELETE     "\xEE\xA1\xB2"
#define FMI_STOP       "\xEE\x81\x87"
#define FMI_TAG        "\xEE\xA7\xAF"

typedef struct { lv_obj_t* btn; lv_obj_t* ico; lv_obj_t* cap; uint32_t sig; } fm_cbtn_t;
static fm_cbtn_t s_fc_set, s_fc_grp, s_fc_req, s_fc_share, s_fc_auto, s_fc_mem;
static fm_cbtn_t s_fc_zin, s_fc_zout, s_fc_me, s_fc_fit, s_fc_tiles, s_fc_det;
static lv_obj_t* s_fm_badge;
static lv_obj_t* s_fm_lcol;
static lv_obj_t* s_fm_rcol;

static void fm_cbtn_make(fm_cbtn_t* c, lv_obj_t* parent, const char* ico, const char* cap, lv_event_cb_t cb)
{
    lv_obj_t* b = lv_button_create(parent);
    lv_obj_set_size(b, FM_FAB, cap ? FM_FAB_CAP_H : FM_FAB);
    lv_obj_set_style_radius(b, 14, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 10, 0);
    lv_obj_set_style_shadow_opa(b, LV_OPA_30, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    c->ico = lv_label_create(b);
    lv_label_set_text(c->ico, ico);
    lv_obj_set_style_text_font(c->ico, &FM_ICON_FONT_SYM, 0);
    lv_obj_set_style_text_color(c->ico, lv_color_hex(C_INK), 0);
    c->cap = nullptr;
    if (cap) {
        lv_obj_align(c->ico, LV_ALIGN_TOP_MID, 0, 6);
        c->cap = lv_label_create(b);
        lv_label_set_text(c->cap, cap);
        lv_obj_set_width(c->cap, FM_FAB - 4);
        lv_label_set_long_mode(c->cap, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_align(c->cap, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(c->cap, FM_CAP_FONT, 0);
        lv_obj_set_style_text_color(c->cap, lv_color_hex(C_INK), 0);
        lv_obj_align(c->cap, LV_ALIGN_BOTTOM_MID, 0, -5);
    } else lv_obj_center(c->ico);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, nullptr);
    c->btn = b;
    c->sig = 0;
}
static void fm_cbtn_set(fm_cbtn_t* c, const char* ico, const char* cap, uint32_t bg, uint32_t fg)
{
    if (!c->btn) return;
    set_lbl(c->ico, ico);
    if (c->cap && cap) set_lbl(c->cap, cap);
    uint32_t sig = (bg * 31u) ^ fg ^ 0x80000000u;
    if (c->sig == sig) return; /* colours unchanged: no redraw */
    c->sig = sig;
    lv_obj_set_style_bg_color(c->btn, lv_color_hex(bg), 0);
    lv_obj_set_style_text_color(c->ico, lv_color_hex(fg), 0);
    if (c->cap) lv_obj_set_style_text_color(c->cap, lv_color_hex(fg), 0);
}

static void fm_refresh_columns(void)
{
    if (!s_fm_lcol || !s_fm) return;
    char cap[24];
    bool loading = s_fm_online && (!s_fm_ready || s_fm_pend > 0);
    if (s_fm_ch_idx > 0) snprintf(cap, sizeof(cap), "%.9s", s_fm_ch);
    else snprintf(cap, sizeof(cap), "%s", loading ? "..." : "none");
    fm_cbtn_set(&s_fc_grp, FMI_TAG, cap, C_BG, s_fm_ch_idx > 0 ? C_INK : C_RED);
    fm_cbtn_set(&s_fc_req, s_fm_round ? FMI_STOP : FMI_SEARCHING, s_fm_round ? "Stop" : "Ask", s_fm_round ? C_RED : C_BLUE, 0xFFFFFF);
    fm_cbtn_set(&s_fc_share, s_fm_share ? FMI_SHARE_LOC : FMI_LOC_ON, s_fm_share ? "Sharing" : "Share", s_fm_share ? C_RED : C_BG,
                s_fm_share ? 0xFFFFFF : C_INK);
    if (!s_fm_ivl) snprintf(cap, sizeof(cap), "Auto off");
    else if (s_fm_ivl % 60 == 0) snprintf(cap, sizeof(cap), "%uh%s", (unsigned)(s_fm_ivl / 60), s_fm_auto ? "" : " ||");
    else snprintf(cap, sizeof(cap), "%um%s", (unsigned)s_fm_ivl, s_fm_auto ? "" : " ||");
    fm_cbtn_set(&s_fc_auto, FMI_SCHEDULE, cap, s_fm_auto ? C_BLUE : C_BG, s_fm_auto ? 0xFFFFFF : (s_fm_ivl ? C_INK : C_MID));
    int mem = 0;
    for (int i = 0; i < FM_MAX; ++i) if (s_fm[i].used) mem++;
    fm_cbtn_set(&s_fc_mem, FMI_GROUP, "Members", C_BG, C_INK);
    if (s_fm_badge) {
        char b[8];
        snprintf(b, sizeof(b), "%d", mem);
        set_lbl(s_fm_badge, b);
        if (mem) lv_obj_remove_flag(s_fm_badge, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_fm_badge, LV_OBJ_FLAG_HIDDEN);
    }
}

/* members list: tap a row to centre the map on them, hold for details, the bin removes them from the group */
static void fm_members_panel(void);
static lv_obj_t* s_fm_mp_dl[FM_MAX];   /* detail label per member while the list is open (cleared on delete) */
static lv_obj_t* s_fm_mp_nl[FM_MAX];   /* name label (sharing tick) */
static void fm_mp_name(const fm_member_t* m, char* out, size_t n)
{
    if (m->shr) snprintf(out, n, "%s  " LV_SYMBOL_OK " sharing", m->name);
    else if (!m->contact) snprintf(out, n, "%s  (pending)", m->name);
    else if (fm_invited(m->k)) snprintf(out, n, "%s  - invite sent", m->name);
    else snprintf(out, n, "%s", m->name);
}
static int64_t   s_fm_mp_next;
static void fm_ago_long(int32_t secs, char* out, size_t n)
{
    if (secs < 0) secs = 0;
    if (secs < 10) snprintf(out, n, "just now");
    else if (secs < 60) snprintf(out, n, "%ld s ago", (long)secs);
    else if (secs < 3600) snprintf(out, n, "%ld min ago", (long)(secs / 60));
    else if (secs < 86400) snprintf(out, n, "%ld h %ld min ago", (long)(secs / 3600), (long)(secs % 3600 / 60));
    else snprintf(out, n, "%ld d ago", (long)(secs / 86400));
}
static const char* fm_compass8(int32_t la1, int32_t lo1, int32_t la2, int32_t lo2)
{
    const double r = M_PI / 180.0, a1 = la1 / 1e6 * r, a2 = la2 / 1e6 * r, dl = (lo2 - lo1) / 1e6 * r;
    double d = atan2(sin(dl) * cos(a2), cos(a1) * sin(a2) - sin(a1) * cos(a2) * cos(dl)) / r;
    if (d < 0) d += 360.0;
    static const char* n[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    return n[((int)((d + 22.5) / 45.0)) & 7];
}
/* two lines: position, then distance + direction from me and age of the fix */
static void fm_mp_detail(const fm_member_t* m, char* out, size_t n)
{
    const char* ps = m->perm == FP_OK ? "location OK" : m->perm == FP_NOLOC ? "no location permission" :
                     m->perm == FP_NOFIX ? "allowed, no GPS fix" : m->perm == FP_NOANS ? "no answer" : nullptr;
    if (m->src == FS_NONE) {
        if (!m->contact) snprintf(out, n, "No position yet\nheard on the group, not a contact yet");
        else if (m->ask == FA_ASKING) snprintf(out, n, "No position yet - asking...");
        else if (ps) snprintf(out, n, "No position yet\n%s", ps);
        else snprintf(out, n, "No position yet");
        return;
    }
    char ago[24];
    fm_ago_long(fm_now() - m->t, ago, sizeof(ago));
    const char* via = m->src == FS_BEACON ? "beacon" : m->src == FS_TELEM ? "telemetry" : m->src == FS_RELAY ? "via Master" : m->src == FS_TEAM ? "team" : "advert";
    int k = ps ? snprintf(out, n, "%.5f, %.5f - %s\n", m->la / 1e6, m->lo / 1e6, ps)
               : snprintf(out, n, "%.5f, %.5f\n", m->la / 1e6, m->lo / 1e6);
    if (k < 0 || k >= (int)n) return;
    if (s_fm_me_ok) {
        double d = fm_dist_m(s_fm_me_la, s_fm_me_lo, m->la, m->lo);
        char ds[24];
        if (d < 1000.0) snprintf(ds, sizeof(ds), "%d m", (int)lround(d));
        else snprintf(ds, sizeof(ds), "%.1f km", d / 1000.0);
        if (d < 5.0) snprintf(out + k, n - k, "%s - here - %s (%s)", ds, ago, via);
        else snprintf(out + k, n - k, "%s %s - %s (%s)", ds,
                      fm_compass8(s_fm_me_la, s_fm_me_lo, m->la, m->lo), ago, via);
    } else snprintf(out + k, n - k, "distance: no fix here - %s (%s)", ago, via);
}
static void fm_mp_dl_del_cb(lv_event_t* e)
{
    int mi = (int)(intptr_t)lv_event_get_user_data(e);
    if (mi >= 0 && mi < FM_MAX && s_fm_mp_dl[mi] == lv_event_get_target(e)) s_fm_mp_dl[mi] = nullptr;
}
static void fm_mp_nl_del_cb(lv_event_t* e)
{
    int mi = (int)(intptr_t)lv_event_get_user_data(e);
    if (mi >= 0 && mi < FM_MAX && s_fm_mp_nl[mi] == lv_event_get_target(e)) s_fm_mp_nl[mi] = nullptr;
}
static void fm_mp_refresh(void)
{
    int64_t now = fm_ms();
    if (now < s_fm_mp_next) return;
    s_fm_mp_next = now + 1000;
    char d[96];
    for (int i = 0; i < FM_MAX; ++i) {
        if (!s_fm_mp_dl[i] || !s_fm[i].used) continue;
        fm_mp_detail(&s_fm[i], d, sizeof(d));
        set_lbl(s_fm_mp_dl[i], d);
        if (s_fm_mp_nl[i]) { fm_mp_name(&s_fm[i], d, sizeof(d)); set_lbl(s_fm_mp_nl[i], d); }
    }
    fm_dt_refresh();
}
static void fm_mp_hold_cb(lv_event_t* e)
{
    int mi = (int)(intptr_t)lv_event_get_user_data(e);
    sheet_close();
    fm_member_sheet(mi);
}
static void fm_mp_row_cb(lv_event_t* e)
{
    int mi = (int)(intptr_t)lv_event_get_user_data(e);
    if (mi < 0 || mi >= FM_MAX || !s_fm[mi].used) return;
    sheet_close();
    if (s_fm[mi].src == FS_NONE) { fm_member_sheet(mi); return; }
    s_fm_sheet_m = mi;
    fm_m_center(0);
    char t[64];
    snprintf(t, sizeof(t), "Centred on %.40s", s_fm[mi].name);
    flash(t);
}
static void fm_mp_rm_cb(lv_event_t* e)
{
    int mi = (int)(intptr_t)lv_event_get_user_data(e);
    if (mi < 0 || mi >= FM_MAX || !s_fm[mi].used) return;
    char t[64];
    snprintf(t, sizeof(t), "Removed %.40s", s_fm[mi].name);
    ESP_LOGI("findmy", "member removed: %s (%s)", s_fm[mi].name, fm_how_name(s_fm[mi].how));
    fm_remove(&s_fm[mi]);
    flash(t);
    mark();
    fm_members_panel(); /* rebuild (closes the old sheet) */
}
static void fm_members_panel(void)
{
    int mem = 0;
    for (int i = 0; i < FM_MAX; ++i) if (s_fm[i].used) mem++;
    static char title[32];
    snprintf(title, sizeof(title), "Members (%d)", mem);
    static char body[420];
    int bo = snprintf(body, sizeof(body), "%s%s", mem ? "Tap someone to centre the map on them, hold for details. The bin removes someone (they are not "
                                                     "added again automatically; nothing is sent). "
                                                   : "Nobody yet. ",
                      fm_joined() ? "Joined: everyone who posts or beacons on find-my is added and allowed to see your location ("
                                    LV_SYMBOL_OK " sharing)."
                                  : "People are added when they post or beacon on find-my. Join (gear) to share your location with them.");
    if (s_fm_pn_n && bo > 0 && bo < (int)sizeof(body)) {
        bo += snprintf(body + bo, sizeof(body) - bo, "\nWaiting for their advert: ");
        for (int q = 0; q < s_fm_pn_n && bo < (int)sizeof(body) - 30; ++q) bo += snprintf(body + bo, sizeof(body) - bo, "%s%.20s", q ? ", " : "", s_fm_pn[q]);
    }
    sheet_open(title, body, nullptr, 0);
    if (!s_sheet) return;
    lv_obj_t* card = lv_obj_get_child(s_sheet, 0);
    s_fm_mp_next = fm_ms() + 1000;
    for (int i = 0; i < FM_MAX; ++i) {
        fm_member_t* m = &s_fm[i];
        if (!m->used) continue;
        lv_obj_t* r = lv_button_create(card);
        plain(r, C_BG);
        lv_obj_set_size(r, LV_PCT(100), FM_MP_ROW_H);
        lv_obj_set_style_bg_color(r, lv_color_hex(C_SURF), LV_STATE_PRESSED);
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(r, 1, 0);
        lv_obj_set_style_border_color(r, lv_color_hex(C_LINE), 0);
        lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t* dot = lv_obj_create(r);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, 22, 22);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hex(fm_col(i)), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(dot, LV_ALIGN_LEFT_MID, 8, 0);
        const int tw = M_SHEET_W - 32 - 44 - FM_FAB - 16; /* card text width */
        char nm[MC_NAME_LEN + 24];
        fm_mp_name(m, nm, sizeof(nm));
        lv_obj_t* nl = label(r, nm, FONT_ROW, C_INK);
        lv_label_set_long_mode(nl, LV_LABEL_LONG_DOT);
        s_fm_mp_nl[i] = nl;
        lv_obj_add_event_cb(nl, fm_mp_nl_del_cb, LV_EVENT_DELETE, (void*)(intptr_t)i);
        lv_obj_set_width(nl, tw);
        lv_obj_align(nl, LV_ALIGN_TOP_LEFT, 44, FM_MP_PAD);
        char d[96];
        fm_mp_detail(m, d, sizeof(d));
        lv_obj_t* dl = label(r, d, FM_MP_DET_FONT, m->src == FS_NONE ? C_MID : C_INK);
        lv_label_set_long_mode(dl, LV_LABEL_LONG_CLIP);
        lv_obj_set_width(dl, tw);
        lv_obj_set_style_text_line_space(dl, 2, 0);
        lv_obj_align_to(dl, nl, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 2);
        lv_obj_remove_flag(dl, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(nl, LV_OBJ_FLAG_CLICKABLE);
        s_fm_mp_dl[i] = dl;
        lv_obj_add_event_cb(dl, fm_mp_dl_del_cb, LV_EVENT_DELETE, (void*)(intptr_t)i);
        lv_obj_add_event_cb(r, fm_mp_hold_cb, LV_EVENT_LONG_PRESSED, (void*)(intptr_t)i);
        lv_obj_add_event_cb(r, fm_mp_row_cb, LV_EVENT_SHORT_CLICKED, (void*)(intptr_t)i);
        lv_obj_t* rm = lv_button_create(r);
        lv_obj_set_size(rm, FM_FAB - 8, FM_FAB - 8);
        lv_obj_set_style_radius(rm, 12, 0);
        lv_obj_set_style_bg_color(rm, lv_color_hex(C_RED), 0);
        lv_obj_set_style_shadow_width(rm, 0, 0);
        lv_obj_t* rl = lv_label_create(rm);
        lv_label_set_text(rl, FMI_DELETE);
        lv_obj_set_style_text_font(rl, &FM_ICON_FONT_SYM, 0);
        lv_obj_set_style_text_color(rl, lv_color_hex(0xFFFFFF), 0);
        lv_obj_center(rl);
        lv_obj_align(rm, LV_ALIGN_RIGHT_MID, -4, 0);
        lv_obj_add_event_cb(rm, fm_mp_rm_cb, LV_EVENT_CLICKED, (void*)(intptr_t)i);
    }
    /* plain sheet rows at the end */
    int n = 0;
    s_sheet_items[n] = item(LV_SYMBOL_WARNING "   Why no answer? (permissions)", fm_help, 0, C_BLUE); n++;
    s_sheet_items[n] = item("Close", nullptr); n++;
    for (int i = 0; i < n; ++i) {
        lv_obj_t* r = lv_button_create(card);
        plain(r, C_BG);
        lv_obj_set_size(r, LV_PCT(100), 72);
        lv_obj_set_style_bg_color(r, lv_color_hex(C_SURF), LV_STATE_PRESSED);
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(r, 1, 0);
        lv_obj_set_style_border_color(r, lv_color_hex(C_LINE), 0);
        lv_obj_t* l = label(r, s_sheet_items[i].label, FONT_ROW, s_sheet_items[i].color);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 8, 0);
        lv_obj_add_event_cb(r, sheet_item_cb, LV_EVENT_CLICKED, (void*)(intptr_t)i);
    }
}
static void fm_members_cb2(lv_event_t*) { fm_members_panel(); }

/* ---------- Details: full-screen table, one row per member ----------
 * Columns in three groups: Geo (distance, direction, speed, fix age, source), Tele (battery, temperature) and
 * Network (hops, SNR, ping, route). Route = the contact's out path on my radio (hop prefixes, "direct", "flood").
 * Ping = round trip of the last request that member answered (Refresh / Ask telemetry, or a delivered DM ack).
 * Battery and temperature come from telemetry replies (Cayenne LPP), RAM only. Column widths follow the widest
 * text in each column (measured with the real font), recomputed whenever values change. The sort icon opens a
 * list of fields grouped the same way, with ascending / descending; the chosen field is also the map pin label.
 * The chips (All / Geo / Tele / Net) show one group only. Refresh asks every member for telemetry, only when tapped. */
#if UI_BIG
#define FM_DT_FONT     (&g_font_24)
#define FM_DT_SFONT    (&g_font_16)
#define FM_DT_HFONT    (&g_font_20)
#define FM_DT_GFONT    (&g_font_16)
#define FM_DT_TFONT    (&g_font_28)
#define FM_DT_ROW_H    60
#define FM_DT_GH_H     24
#define FM_DT_CH_H     32
#define FM_DT_BAR_H    (FM_FAB + 16)
#define FM_DT_NAME_MIN 120
#define FM_DT_NAME_MAX 280
#define FM_DT_CPAD     18
#define FM_DT_POP_W    380
#define FM_DT_POP_ROW  50
#define FM_DT_FOOT_H   30
#define FM_DT_CHIP_W   100
#define FM_DT_CHIP_H   38
#else
#define FM_DT_FONT     (&g_font_16)
#define FM_DT_SFONT    (&g_font_14)
#define FM_DT_HFONT    (&g_font_14)
#define FM_DT_GFONT    (&g_font_14)
#define FM_DT_TFONT    (&g_font_20)
#define FM_DT_ROW_H    46
#define FM_DT_GH_H     20
#define FM_DT_CH_H     24
#define FM_DT_BAR_H    (FM_FAB + 12)
#define FM_DT_NAME_MIN 90
#define FM_DT_NAME_MAX 170
#define FM_DT_CPAD     12
#define FM_DT_POP_W    300
#define FM_DT_POP_ROW  44
#define FM_DT_FOOT_H   24
#define FM_DT_CHIP_W   68
#define FM_DT_CHIP_H   32
#endif
#define FM_DT_HDR_H    (FM_DT_GH_H + FM_DT_CH_H)
static const int8_t k_fl_grp[FL_N] = { -1, 0, 0, 0, 0, 0, 1, 1, 2, 2, 2, 2 };
static const char* const k_grp_names[3] = { "Geo", "Tele", "Network" };
static const char* const k_chip_names[4] = { "All", "Geo", "Tele", "Net" };
static const uint32_t k_grp_col[3] = { 0x2E9D57, 0xE67E22, 0x1E6FE0 };
static const char* const k_fl_short[FL_N] = { "Name", "Dist", "Dir", "Speed", "Age", "Src", "Batt", "Temp", "Hops", "SNR", "Ping", "Route" };
static uint8_t s_fm_dt_grp; /* 0 all, 1 Geo, 2 Tele, 3 Network (RAM) */

static double fm_bearing(int32_t la1, int32_t lo1, int32_t la2, int32_t lo2)
{
    const double r = M_PI / 180.0, a1 = la1 / 1e6 * r, a2 = la2 / 1e6 * r, dl = (lo2 - lo1) / 1e6 * r;
    double d = atan2(sin(dl) * cos(a2), cos(a1) * sin(a2) - sin(a1) * cos(a2) * cos(dl)) / r;
    return d < 0 ? d + 360.0 : d;
}
static int fm_batt_pct(int cv)
{
    static const int16_t v[] = { 420, 410, 400, 390, 380, 370, 360, 350, 340, 330 };
    static const int8_t p[] = { 100, 90, 80, 67, 55, 42, 30, 18, 8, 0 };
    if (cv >= v[0]) return 100;
    for (int i = 1; i < 10; ++i)
        if (cv >= v[i]) return p[i] + (p[i - 1] - p[i]) * (cv - v[i]) / (v[i - 1] - v[i]);
    return 0;
}
/* compact age: 5s 3m 1h5m 2d */
static void fm_age_c(int32_t s, char* o, size_t n)
{
    if (s < 0) s = 0;
    if (s < 60) snprintf(o, n, "%lds", (long)s);
    else if (s < 3600) snprintf(o, n, "%ldm", (long)(s / 60));
    else if (s < 86400) snprintf(o, n, "%ldh%ldm", (long)(s / 3600), (long)(s % 3600 / 60));
    else snprintf(o, n, "%ldd", (long)(s / 86400));
}
static void fm_route_text(const fm_member_t* m, char* o, size_t n)
{
    if (m->rt_n == -3) { snprintf(o, n, "-"); return; }
    if (m->rt_n < 0) { snprintf(o, n, "flood"); return; }
    if (m->rt_n == 0) { snprintf(o, n, "direct"); return; }
    int hs = m->rt_hs ? m->rt_hs : 1, hops = m->rt_n, k = 0;
    if (hops * hs > 16) hops = 16 / hs;
    o[0] = 0;
    for (int h = 0; h < hops && k + 4 < (int)n; ++h) {
        if (h) k += snprintf(o + k, n - k, ">");
        for (int b = 0; b < hs && k + 3 < (int)n; ++b) k += snprintf(o + k, n - k, "%02x", m->rt_p[h * hs + b]);
    }
    if (hops < m->rt_n && k + 4 < (int)n) snprintf(o + k, n - k, ">..");
}
/* value + " <age>" when older than a minute */
static void fm_with_age(char* o, size_t n, int32_t t)
{
    int32_t age = fm_now() - t;
    if (age < 60) return;
    char a[16];
    fm_age_c(age, a, sizeof(a));
    size_t k = strlen(o);
    if (k + 1 < n) snprintf(o + k, n - k, " %s", a);
}
/* Table cell (compact): false (and "-") when unknown. */
static bool fm_cell_text(const fm_member_t* m, int f, char* o, size_t n)
{
    bool pos = m->src != FS_NONE;
    switch (f) {
    case FL_NAME: snprintf(o, n, "%s", m->name); return true;
    case FL_DIST:
        if (pos && s_fm_me_ok) {
            double d = fm_dist_m(s_fm_me_la, s_fm_me_lo, m->la, m->lo);
            if (d < 1000.0) snprintf(o, n, "%dm", (int)lround(d));
            else if (d < 100000.0) snprintf(o, n, "%.1fkm", d / 1000.0);
            else snprintf(o, n, "%.0fkm", d / 1000.0);
            return true;
        }
        break;
    case FL_DIR: if (pos && s_fm_me_ok) { snprintf(o, n, "%s", fm_compass8(s_fm_me_la, s_fm_me_lo, m->la, m->lo)); return true; } break;
    case FL_SPEED: if (m->speed >= 0) { snprintf(o, n, "%dkm/h", m->speed); return true; } break;
    case FL_AGE: if (pos) { fm_age_c(fm_now() - m->t, o, n); return true; } break;
    case FL_SRC:
        if (pos) { snprintf(o, n, "%s", m->src == FS_BEACON ? "bcn" : m->src == FS_TELEM ? "tel" : m->src == FS_RELAY ? "relay" : m->src == FS_TEAM ? "team" : "adv"); return true; }
        break;
    case FL_BATT:
        if (m->bat_cv) { snprintf(o, n, "%.1fV %d%%", m->bat_cv / 100.0, fm_batt_pct(m->bat_cv)); fm_with_age(o, n, m->bat_t); return true; }
        break;
    case FL_TEMP:
        if (m->have_tmp) { snprintf(o, n, "%.0fC", m->tmp10 / 10.0); fm_with_age(o, n, m->tmp_t); return true; }
        break;
    case FL_HOPS:
        if (m->hops == -2) { snprintf(o, n, "direct"); return true; }
        if (m->hops >= 0) { snprintf(o, n, "%d", m->hops); return true; }
        if (m->rt_n >= 0) { snprintf(o, n, "%d", m->rt_n); return true; } /* out path on my radio */
        break;
    case FL_SNR: if (m->have_snr) { snprintf(o, n, "%.1f", m->snr4 / 4.0); return true; } break;
    case FL_PING:
        if (m->ping_ms) { snprintf(o, n, "%.1fs", m->ping_ms / 1000.0); fm_with_age(o, n, m->ping_t); return true; }
        break;
    case FL_ROUTE: fm_route_text(m, o, n); return m->rt_n != -3;
    }
    snprintf(o, n, "-");
    return false;
}
/* Map pin label: unknown shows "<field> ?". */
static void fm_field_text(const void* mv, int f, char* o, size_t n)
{
    const fm_member_t* m = (const fm_member_t*)mv;
    char c[48];
    if (!fm_cell_text(m, f, c, sizeof(c))) {
        static const char* const q[FL_N] = { "", "dist ?", "dir ?", "speed ?", "no fix", "src ?", "batt ?", "temp ?", "hops ?", "SNR ?", "ping ?", "route ?" };
        snprintf(o, n, "%s", q[f]);
        return;
    }
    int hp = m->hops == -1 && m->rt_n >= 0 ? m->rt_n : m->hops;
    if (f == FL_HOPS && hp >= 0) snprintf(o, n, "%d hop%s", hp, hp == 1 ? "" : "s");
    else if (f == FL_AGE) snprintf(o, n, "%s ago", c);
    else if (f == FL_DIST) snprintf(o, n, "%s %s", c, fm_compass8(s_fm_me_la, s_fm_me_lo, m->la, m->lo));
    else if (f == FL_SNR) snprintf(o, n, "%s dB", c);
    else if (f == FL_PING) snprintf(o, n, "ping %s", c);
    else snprintf(o, n, "%s", c);
}
/* Sort key: *known false puts the row last whatever the direction. */
static double fm_sort_key(const fm_member_t* m, int f, bool* known)
{
    *known = true;
    bool pos = m->src != FS_NONE;
    switch (f) {
    case FL_DIST: if (pos && s_fm_me_ok) return fm_dist_m(s_fm_me_la, s_fm_me_lo, m->la, m->lo); break;
    case FL_DIR: if (pos && s_fm_me_ok) return fm_bearing(s_fm_me_la, s_fm_me_lo, m->la, m->lo); break;
    case FL_SPEED: if (m->speed >= 0) return m->speed; break;
    case FL_AGE: if (pos) return (double)(fm_now() - m->t); break;
    case FL_SRC: if (pos) return m->src; break;
    case FL_BATT: if (m->bat_cv) return m->bat_cv; break;
    case FL_TEMP: if (m->have_tmp) return m->tmp10; break;
    case FL_HOPS: if (m->hops == -2) return -1; if (m->hops >= 0) return m->hops; if (m->rt_n >= 0) return m->rt_n; break;
    case FL_SNR: if (m->have_snr) return m->snr4; break;
    case FL_PING: if (m->ping_ms) return m->ping_ms; break;
    case FL_ROUTE: if (m->rt_n != -3) return m->rt_n < 0 ? 1000 : m->rt_n; break;
    default: return 0;
    }
    *known = false;
    return 0;
}
static void fm_set_ping(fm_member_t* m, uint32_t ms, int32_t t)
{
    if (!ms) return;
    if (m->ping_ms && t < m->ping_t) return; /* older than what we have */
    m->ping_ms = ms;
    m->ping_t = t;
}
/* Delivered DMs to members carry the ack round trip: use the newest one (checked once a second). */
static void fm_ping_from_dms(const app_snapshot_t* s)
{
    static uint32_t last;
    uint32_t now = up_s();
    if (now == last) return;
    last = now;
    time_t wall = time(nullptr);
    for (int i = 0; i < FM_MAX; ++i) {
        fm_member_t* m = &s_fm[i];
        if (!m->used) continue;
        for (int j = s->n_msgs - 1; j >= 0; --j) {
            const mc_msg_t* g = &s->msgs[j];
            if (g->kind != MC_MSG_DM_OUT || g->status != MC_ST_DELIVERED || !g->rtt_ms || memcmp(g->prefix, m->k, 6) != 0) continue;
            if (g->id != m->ping_mid) {
                m->ping_mid = g->id;
                int32_t t = fm_now();
                if (wall > 1700000000 && g->ts > 1600000000u && (uint32_t)wall >= g->ts) t -= (int32_t)((uint32_t)wall - g->ts);
                fm_set_ping(m, g->rtt_ms, t);
            }
            break;
        }
    }
}

/* Hops / SNR from (a) the radio's RX log (0x88): adverts carry the full key; requests, replies, DMs and path packets
 * addressed to me carry a 1-byte source hash, used only when exactly one contact has it; and (b) received DMs and
 * channel posts (frame v3 SNR + path byte kept with each message), matched by key / sender name. */
static int fm_snr_bars(int8_t snr4)
{
    return snr4 >= 20 ? 4 : snr4 >= 0 ? 3 : snr4 >= -28 ? 2 : snr4 >= -48 ? 1 : 0;
}
static fm_member_t* fm_by_hash(const app_snapshot_t* s, uint8_t h)
{
    int hit = -1, n = 0;
    for (int c = 0; c < s->n_contacts; ++c) if (s->contacts[c].pubkey[0] == h) { hit = c; if (++n > 1) return nullptr; }
    return hit >= 0 ? fm_find(s->contacts[hit].pubkey) : nullptr;
}
static void fm_link_tick(const app_snapshot_t* s)
{
    rx_log_t x;
    int guard = 0;
    while (guard++ < 16 && ble_transport_next_rx_log(&x)) {
        if (x.len < 3) continue;
        const uint8_t* d = x.data;
        uint8_t route = d[0] & 3, pt = (d[0] >> 2) & 15;
        int i = 1;
        if (route == 0 || route == 3) i += 4; /* transport codes */
        if (i >= x.len) continue;
        uint8_t pl = d[i++];
        int hops = pl & 63, hs = (pl >> 6) + 1;
        bool flood = route == 0 || route == 1;
        i += hops * hs;
        if (i >= x.len) continue;
        const uint8_t* p = d + i;
        int pn = x.len - i;
        fm_member_t* m = nullptr;
        if (pt == 4 && pn >= 32) m = fm_find(p); /* advert: full public key */
        else if ((pt == 0 || pt == 1 || pt == 2 || pt == 8) && pn >= 2 && s_fm_have_key && p[0] == s_fm_self_key[0])
            m = fm_by_hash(s, p[1]);
        if (!m || !m->used) continue;
        if (s_fm_have_key && memcmp(m->k, s_fm_self_key, 6) == 0) continue;
        fm_link(m, flood ? hops : -2, x.snr4, true, fm_now());
        if (m->lk_n++ < 3) ESP_LOGI("findmy", "link from rx log: %s type %u %s %d hops, SNR %.1f dB", m->name, pt, flood ? "flood" : "direct", hops, x.snr4 / 4.0);
    }
    static uint32_t last;
    uint32_t now = up_s();
    if (now == last) return;
    last = now;
    time_t wall = time(nullptr);
    for (int i2 = 0; i2 < FM_MAX; ++i2) {
        fm_member_t* m = &s_fm[i2];
        if (!m->used) continue;
        for (int j = s->n_msgs - 1; j >= 0; --j) {
            const mc_msg_t* g = &s->msgs[j];
            bool mine = (g->kind == MC_MSG_DM_IN && memcmp(g->prefix, m->k, 6) == 0) ||
                        (g->kind == MC_MSG_CHANNEL && g->who[0] && strcmp(g->who, m->name) == 0);
            if (!mine) continue;
            if (g->id != m->lk_mid && MC_IN_KNOWN(g->rtt_ms)) {
                m->lk_mid = g->id;
                int32_t t = fm_now();
                if (wall > 1700000000 && g->ts > 1600000000u && (uint32_t)wall >= g->ts) t -= (int32_t)((uint32_t)wall - g->ts);
                int h = MC_IN_HOPS(g->rtt_ms);
                fm_link(m, h == 0xFF ? -2 : h, MC_IN_SNR4(g->rtt_ms), MC_IN_HAS_SNR(g->rtt_ms), t);
            }
            break;
        }
    }
}

/* ---------- Refresh: telemetry from every member, paced, cancelable ---------- */
#define FM_RF_GAP_S 2
static int      s_fm_rf_tgt[FM_MAX];
static int      s_fm_rf_n, s_fm_rf_i, s_fm_rf_ok, s_fm_rf_done;
static int      s_fm_rf_m = -1;
static uint32_t s_fm_rf_next, s_fm_rf_t0, s_fm_rf_dl, s_fm_rf_end;
static void fm_rf_cancel(const char* why)
{
    if (!s_fm_rf) return;
    if (s_fm_rf_id) {
        mc_req_t r;
        ble_transport_req_get(&r);
        if (r.id == s_fm_rf_id && (r.state == RS_QUEUED || r.state == RS_WAITING)) ble_transport_req_cancel();
    }
    for (int i = 0; i < FM_MAX; ++i) {
        if (!s_fm[i].used) continue;
        if (s_fm[i].rf == RF_WAIT || s_fm[i].rf == RF_ASK) s_fm[i].rf = RF_NONE;
        if (s_fm[i].ask == FA_ASKING && i == s_fm_rf_m) s_fm[i].ask = FA_NONE;
    }
    s_fm_rf = false;
    s_fm_rf_id = 0;
    s_fm_rf_m = -1;
    s_fm_rf_end = up_s();
    ESP_LOGI("findmy", "details refresh stopped (%s) after %d of %d", why, s_fm_rf_done, s_fm_rf_n);
}
static bool fm_rf_start(const app_snapshot_t* s)
{
    if (s_fm_rf) return false;
    if (!s_fm_online) { flash("Not connected to a radio"); return false; }
    if (s_fm_round) { flash("An Ask round is running: stop it first"); return false; }
    if (s_fm_chk) { flash("Still checking someone: wait a moment"); return false; }
    s_fm_rf_n = 0;
    for (int i = 0; i < FM_MAX; ++i) {
        fm_member_t* m = &s_fm[i];
        if (!m->used) continue;
        if (s_fm_have_key && memcmp(m->k, s_fm_self_key, 6) == 0) continue; /* never myself */
        if (fm_contact_of(s, m->k) < 0) { m->rf = RF_SKIP; continue; }
        m->rf = RF_WAIT;
        s_fm_rf_tgt[s_fm_rf_n++] = i;
    }
    if (!s_fm_rf_n) { flash("No members on your contact list to ask"); return false; }
    s_fm_rf = true;
    s_fm_rf_i = s_fm_rf_ok = s_fm_rf_done = 0;
    s_fm_rf_id = 0;
    s_fm_rf_m = -1;
    s_fm_rf_next = up_s();
    ESP_LOGI("findmy", "details refresh started: %d member(s), one every %d s", s_fm_rf_n, FM_RF_GAP_S);
    return true;
}
static void fm_rf_tick(const app_snapshot_t* s)
{
    fm_ping_from_dms(s);
    fm_link_tick(s);
    if (!s_fm_rf) return;
    if (!s_fm_online) { fm_rf_cancel("radio offline"); return; }
    mc_req_t r;
    ble_transport_req_get(&r);
    uint32_t now = up_s();
    if (s_fm_rf_id) {
        bool gone = r.id != s_fm_rf_id;
        if (!gone && r.state == RS_WAITING && r.est_ms) {
            uint32_t e = s_fm_rf_t0 + r.est_ms * 3u / 2000u + 5u;
            if (e > s_fm_rf_dl) s_fm_rf_dl = e;
        }
        bool fin = gone || r.state == RS_DONE || r.state == RS_FAILED || r.state == RS_TIMEOUT || r.state == RS_IDLE;
        if (!fin && now < s_fm_rf_dl) return;
        fm_member_t* m = s_fm_rf_m >= 0 ? &s_fm[s_fm_rf_m] : nullptr;
        if (m && m->used) {
            if (!gone && r.state == RS_DONE && r.len > 8) {
                const uint8_t* p = r.data + 8;
                int n = (int)r.len - 8;
                fm_tel_vals(m, p, n);
                int32_t la, lo;
                int gk = fm_lpp_gps_kind(p, n, &la, &lo);
                if (gk == 1) {
                    m->perm = FP_OK; m->ask = FA_GPS;
                    fm_fix(m, la, lo, FS_TELEM, fm_now(), -1, r.flood ? -1 : m->hops, 0, false);
                    fm_relay_mark_v(m);
                } else { m->perm = gk == 0 ? FP_NOFIX : FP_NOLOC; m->ask = FA_NOGPS; }
                record_telem(m->k, p, n); /* charts + contact pin, same as the telemetry page */
                m->rf = RF_OK;
                m->rf_t = fm_now();
                m->rf_rtt = r.rtt_ms;
                m->rf_flood = r.flood;
                fm_set_ping(m, r.rtt_ms, fm_now());
                s_fm_rf_ok++;
            } else {
                if (!fin && r.id == s_fm_rf_id) ble_transport_req_cancel(); /* our own deadline passed */
                m->rf = RF_NOANS;
                m->perm = FP_NOANS;
                m->ask = FA_NOANSWER;
            }
        }
        s_fm_rf_done++;
        s_fm_rf_id = 0;
        s_fm_rf_m = -1;
        s_fm_rf_next = now + FM_RF_GAP_S;
        return;
    }
    if (now < s_fm_rf_next || s_fm_chk || s_fm_req_id) return;
    if (r.state == RS_QUEUED || r.state == RS_WAITING) return; /* someone else's request in flight */
    while (s_fm_rf_i < s_fm_rf_n) {
        int mi = s_fm_rf_tgt[s_fm_rf_i++];
        fm_member_t* m = &s_fm[mi];
        if (!m->used) { s_fm_rf_done++; continue; }
        int ci = fm_contact_of(s, m->k);
        if (ci < 0) { m->rf = RF_SKIP; s_fm_rf_done++; continue; }
        s_fm_rf_id = ble_transport_request(RQ_TELEMETRY, s->contacts[ci].pubkey, nullptr, 0);
        if (!s_fm_rf_id) { m->rf = RF_NONE; fm_rf_cancel("request not queued"); return; }
        s_fm_rf_m = mi;
        m->rf = RF_ASK;
        m->ask = FA_ASKING;
        s_fm_rf_t0 = now;
        int pl = s->contacts[ci].path_len;
        s_fm_rf_dl = now + (pl < 0 ? 30u : 12u + 4u * (uint32_t)pl);
        return;
    }
    s_fm_rf = false;
    s_fm_rf_end = now;
    ESP_LOGI("findmy", "details refresh done: %d of %d answered", s_fm_rf_ok, s_fm_rf_n);
    char t[64];
    snprintf(t, sizeof(t), "Refresh done: %d of %d answered", s_fm_rf_ok, s_fm_rf_n);
    flash(t);
}

/* ---------- the full-screen view ---------- */
static lv_obj_t* s_fm_dt_root;
static lv_obj_t* s_fm_dt_c[FM_MAX][FL_N]; /* [FL_NAME] = status line under the name */
static lv_obj_t* s_fm_dt_nl[FM_MAX];      /* name labels */
static lv_obj_t* s_fm_dt_rl[FM_MAX];      /* left (name) row */
static lv_obj_t* s_fm_dt_rr[FM_MAX];      /* right (values) row */
static lv_obj_t* s_fm_dt_snr[FM_MAX];     /* 4-bar signal icon in the SNR cell */
#if UI_BIG
#define FM_SB_W 5
#define FM_SB_H 20
#else
#define FM_SB_W 4
#define FM_SB_H 14
#endif
#define FM_SB_GAP   2
#define FM_SB_ICON  (4 * FM_SB_W + 3 * FM_SB_GAP)
#define FM_SB_PAD   (FM_SB_ICON + 6)
static void fm_sb_set(lv_obj_t* ic, const fm_member_t* m)
{
    if (!ic) return;
    int nb = m->have_snr ? fm_snr_bars(m->snr4) : -1;
    if (nb < 0) { lv_obj_add_flag(ic, LV_OBJ_FLAG_HIDDEN); return; }
    lv_obj_remove_flag(ic, LV_OBJ_FLAG_HIDDEN);
    uint32_t on = nb >= 3 ? 0x2E9D57 : nb == 2 ? 0xE0A020 : 0xE53935;
    for (int b = 0; b < 4; ++b) {
        lv_obj_t* r = lv_obj_get_child(ic, b);
        if (!r) continue;
        lv_color_t v = lv_color_hex(b < nb ? on : 0xB8B8B8);
        if (!lv_color_eq(lv_obj_get_style_bg_color(r, LV_PART_MAIN), v)) lv_obj_set_style_bg_color(r, v, 0);
    }
}
static lv_obj_t* fm_sb_make(lv_obj_t* parent)
{
    lv_obj_t* ic = lv_obj_create(parent);
    lv_obj_remove_style_all(ic);
    lv_obj_set_size(ic, FM_SB_ICON, FM_SB_H);
    lv_obj_remove_flag(ic, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ic, LV_OBJ_FLAG_SCROLLABLE);
    for (int b = 0; b < 4; ++b) {
        lv_obj_t* r = lv_obj_create(ic);
        lv_obj_remove_style_all(r);
        int h = FM_SB_H * (b + 1) / 4;
        lv_obj_set_size(r, FM_SB_W, h);
        lv_obj_set_pos(r, b * (FM_SB_W + FM_SB_GAP), FM_SB_H - h);
        lv_obj_set_style_radius(r, 1, 0);
        lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(r, lv_color_hex(0xB8B8B8), 0);
        lv_obj_remove_flag(r, LV_OBJ_FLAG_CLICKABLE);
    }
    return ic;
}
static lv_obj_t* s_fm_dt_hc[FL_N];        /* column headers */
static lv_obj_t* s_fm_dt_gl[3];           /* group headers */
static lv_obj_t* s_fm_dt_gb[3];           /* group colour bars */
static lv_obj_t* s_fm_dt_chip[4];
static lv_obj_t* s_fm_dt_prog;
static lv_obj_t* s_fm_dt_sub;
static lv_obj_t* s_fm_dt_nh;              /* name header pane */
static lv_obj_t* s_fm_dt_hpad;
static fm_cbtn_t s_fd_rf, s_fd_sort, s_fd_close;
static lv_obj_t* s_fm_dt_hdr;
static lv_obj_t* s_fm_dt_left;
static lv_obj_t* s_fm_dt_body;
static lv_obj_t* s_fm_dt_pop;
static int16_t   s_dt_w[FL_N];
static int       s_dt_nw;

static void fm_txt_col(lv_obj_t* l, uint32_t c)
{
    lv_color_t v = lv_color_hex(c);
    if (!lv_color_eq(lv_obj_get_style_text_color(l, LV_PART_MAIN), v)) lv_obj_set_style_text_color(l, v, 0);
}
static int fm_tw(const char* t, const lv_font_t* f)
{
    lv_point_t p;
    lv_text_get_size(&p, t, f, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return (int)p.x;
}
static bool fm_dt_vis(int f) { return f > 0 && (s_fm_dt_grp == 0 || k_fl_grp[f] == s_fm_dt_grp - 1); }
static void fm_dt_hdr_text(int f, char* o, size_t n)
{
    if (f == s_fm_lm) snprintf(o, n, "%s %s", k_fl_short[f], s_fm_desc ? LV_SYMBOL_DOWN : LV_SYMBOL_UP);
    else snprintf(o, n, "%s", k_fl_short[f]);
}
static void fm_dt_status(const fm_member_t* m, char* o, size_t n, uint32_t* col)
{
    char a[24];
    *col = C_MID;
    if (s_fm_have_key && memcmp(m->k, s_fm_self_key, 6) == 0) { snprintf(o, n, "me"); return; }
    switch (m->rf) {
    case RF_WAIT: snprintf(o, n, LV_SYMBOL_REFRESH " waiting"); return;
    case RF_ASK: *col = C_BLUE; snprintf(o, n, LV_SYMBOL_REFRESH " asking..."); return;
    case RF_NOANS: *col = C_RED; snprintf(o, n, LV_SYMBOL_CLOSE " no answer"); return;
    case RF_SKIP: snprintf(o, n, "not a contact"); return;
    case RF_OK: *col = C_GREEN; fm_ago_long(fm_now() - m->rf_t, a, sizeof(a)); snprintf(o, n, LV_SYMBOL_OK " %s", a); return;
    default: break;
    }
    if (!m->contact) snprintf(o, n, "pending");
    else if (m->shr) snprintf(o, n, "sharing");
    else o[0] = 0;
}
/* widths from the widest text per column (header or values) */
static void fm_dt_measure(int16_t* w, int* nw)
{
    char b[64];
    int nmax = fm_tw("Name " LV_SYMBOL_UP, FM_DT_HFONT) + 24;
    for (int f = 1; f < FL_N; ++f) {
        if (!fm_dt_vis(f)) { w[f] = 0; continue; }
        fm_dt_hdr_text(f, b, sizeof(b));
        w[f] = (int16_t)(fm_tw(b, FM_DT_HFONT) + FM_DT_CPAD);
    }
    for (int i = 0; i < FM_MAX; ++i) {
        if (!s_fm[i].used || !s_fm_dt_rr[i]) continue;
        int t = fm_tw(s_fm[i].name, FM_DT_FONT) + 30 + 10;
        if (t > nmax) nmax = t;
        for (int f = 1; f < FL_N; ++f) {
            if (!w[f]) continue;
            fm_cell_text(&s_fm[i], f, b, sizeof(b));
            int cw = fm_tw(b, FM_DT_FONT) + FM_DT_CPAD + (f == FL_SNR ? FM_SB_PAD : 0);
            if (cw > w[f]) w[f] = (int16_t)cw;
        }
    }
    for (int g = 0; g < 3; ++g) { /* a group is at least as wide as its title */
        int sum = 0, last = -1;
        for (int f = 1; f < FL_N; ++f) if (w[f] && k_fl_grp[f] == g) { sum += w[f]; last = f; }
        int need = fm_tw(k_grp_names[g], FM_DT_GFONT) + FM_DT_CPAD;
        if (last > 0 && sum < need) w[last] = (int16_t)(w[last] + need - sum);
    }
    *nw = nmax < FM_DT_NAME_MIN ? FM_DT_NAME_MIN : nmax > FM_DT_NAME_MAX ? FM_DT_NAME_MAX : nmax;
}
static void fm_dt_cell_place(lv_obj_t* l, int x, int w, bool div, bool show)
{
    if (!l) return;
    if (!show) { lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN); return; }
    lv_obj_remove_flag(l, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_x(l, x);
    lv_obj_set_width(l, w);
    lv_obj_set_style_border_width(l, div ? 1 : 0, 0);
}
static void fm_dt_place(void)
{
    if (!s_fm_dt_root) return;
    const int nw = s_dt_nw, rw = M_SCREEN_W - nw, top = FM_DT_BAR_H;
    lv_obj_set_width(s_fm_dt_nh, nw);
    lv_obj_set_width(s_fm_dt_left, nw);
    lv_obj_set_pos(s_fm_dt_hdr, nw, top);
    lv_obj_set_width(s_fm_dt_hdr, rw);
    lv_obj_set_pos(s_fm_dt_body, nw, top + FM_DT_HDR_H);
    lv_obj_set_width(s_fm_dt_body, rw);
    int x = 0, gx[3] = { -1, -1, -1 }, gw[3] = { 0, 0, 0 }, pg = -1;
    for (int f = 1; f < FL_N; ++f) {
        bool v = s_dt_w[f] > 0;
        int g = k_fl_grp[f];
        bool div = v && pg >= 0 && g != pg;
        if (v) { if (gx[g] < 0) gx[g] = x; gw[g] += s_dt_w[f]; pg = g; }
        fm_dt_cell_place(s_fm_dt_hc[f], x, s_dt_w[f], div, v);
        for (int i = 0; i < FM_MAX; ++i) {
            if (!s_fm_dt_rr[i]) continue;
            fm_dt_cell_place(s_fm_dt_c[i][f], x, s_dt_w[f], div, v);
            if (f == FL_SNR && s_fm_dt_snr[i]) {
                if (!v) lv_obj_add_flag(s_fm_dt_snr[i], LV_OBJ_FLAG_HIDDEN);
                else { lv_obj_set_pos(s_fm_dt_snr[i], x + FM_DT_CPAD / 2 + 1, (FM_DT_ROW_H - FM_SB_H) / 2 - 1); fm_sb_set(s_fm_dt_snr[i], &s_fm[i]); }
            }
        }
        if (v) x += s_dt_w[f];
    }
    for (int g = 0; g < 3; ++g) {
        if (!s_fm_dt_gl[g]) continue;
        if (gw[g] <= 0) { lv_obj_add_flag(s_fm_dt_gl[g], LV_OBJ_FLAG_HIDDEN); lv_obj_add_flag(s_fm_dt_gb[g], LV_OBJ_FLAG_HIDDEN); continue; }
        lv_obj_remove_flag(s_fm_dt_gl[g], LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_fm_dt_gb[g], LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(s_fm_dt_gl[g], gx[g], 0);
        lv_obj_set_width(s_fm_dt_gl[g], gw[g]);
        lv_obj_set_pos(s_fm_dt_gb[g], gx[g] + 3, FM_DT_GH_H - 3);
        lv_obj_set_width(s_fm_dt_gb[g], gw[g] - 6 > 4 ? gw[g] - 6 : 4);
    }
    if (s_fm_dt_hpad) lv_obj_set_x(s_fm_dt_hpad, x);
    for (int i = 0; i < FM_MAX; ++i) {
        if (s_fm_dt_rr[i]) lv_obj_set_width(s_fm_dt_rr[i], x + 24);
        if (s_fm_dt_rl[i]) lv_obj_set_width(s_fm_dt_rl[i], nw);
        if (s_fm_dt_nl[i]) lv_obj_set_width(s_fm_dt_nl[i], nw - 36);
        if (s_fm_dt_c[i][FL_NAME]) lv_obj_set_width(s_fm_dt_c[i][FL_NAME], nw - 30);
    }
    lv_obj_update_layout(s_fm_dt_root);
    lv_obj_readjust_scroll(s_fm_dt_body, LV_ANIM_OFF);
    if (lv_obj_get_scroll_x(s_fm_dt_hdr) != lv_obj_get_scroll_x(s_fm_dt_body))
        lv_obj_scroll_to_x(s_fm_dt_hdr, lv_obj_get_scroll_x(s_fm_dt_body), LV_ANIM_OFF);
}
static void fm_dt_relayout(bool force)
{
    int16_t w[FL_N];
    int nw;
    fm_dt_measure(w, &nw);
    if (!force && nw == s_dt_nw && memcmp(w, s_dt_w, sizeof(w)) == 0) return;
    memcpy(s_dt_w, w, sizeof(w));
    s_dt_nw = nw;
    fm_dt_place();
}
static void fm_dt_refresh(void)
{
    if (!s_fm_dt_root) return;
    char b[64];
    for (int i = 0; i < FM_MAX; ++i) {
        if (!s_fm[i].used || !s_fm_dt_rr[i]) continue;
        for (int f = 1; f < FL_N; ++f)
            if (s_fm_dt_c[i][f]) {
                bool known = fm_cell_text(&s_fm[i], f, b, sizeof(b));
                set_lbl(s_fm_dt_c[i][f], b);
                fm_txt_col(s_fm_dt_c[i][f], f == s_fm_lm ? C_BLUE : known ? C_INK : C_MID);
            }
        if (s_fm_dt_nl[i]) set_lbl(s_fm_dt_nl[i], s_fm[i].name);
        if (s_fm_dt_snr[i] && s_dt_w[FL_SNR] > 0) fm_sb_set(s_fm_dt_snr[i], &s_fm[i]);
        if (s_fm_dt_c[i][FL_NAME]) {
            uint32_t col;
            fm_dt_status(&s_fm[i], b, sizeof(b), &col);
            set_lbl(s_fm_dt_c[i][FL_NAME], b);
            fm_txt_col(s_fm_dt_c[i][FL_NAME], col);
        }
    }
    if (s_fm_dt_prog) {
        if (s_fm_rf) snprintf(b, sizeof(b), "Refreshing %d/%d - tap stop to cancel", s_fm_rf_done + (s_fm_rf_id ? 1 : 0), s_fm_rf_n);
        else if (s_fm_rf_end) { char a[24]; fm_ago_long((int32_t)(up_s() - s_fm_rf_end), a, sizeof(a)); snprintf(b, sizeof(b), "Last refresh %s: %d of %d answered", a, s_fm_rf_ok, s_fm_rf_n); }
        else snprintf(b, sizeof(b), "Refresh: battery, temp, position and ping from everyone");
        set_lbl(s_fm_dt_prog, b);
    }
    if (s_fd_rf.btn) {
        char c[16];
        if (s_fm_rf) snprintf(c, sizeof(c), "%d/%d", s_fm_rf_done + (s_fm_rf_id ? 1 : 0), s_fm_rf_n);
        fm_cbtn_set(&s_fd_rf, s_fm_rf ? FMI_STOP : FMI_REFRESH, s_fm_rf ? c : "Refresh", s_fm_rf ? C_RED : C_BLUE, 0xFFFFFF);
    }
    fm_dt_relayout(false);
}
static void fm_dt_root_del_cb(lv_event_t*)
{
    s_fm_dt_root = nullptr;
    memset(s_fm_dt_c, 0, sizeof(s_fm_dt_c));
    memset(s_fm_dt_nl, 0, sizeof(s_fm_dt_nl));
    memset(s_fm_dt_rl, 0, sizeof(s_fm_dt_rl));
    memset(s_fm_dt_rr, 0, sizeof(s_fm_dt_rr));
    memset(s_fm_dt_snr, 0, sizeof(s_fm_dt_snr));
    memset(s_fm_dt_hc, 0, sizeof(s_fm_dt_hc));
    memset(s_fm_dt_gl, 0, sizeof(s_fm_dt_gl));
    memset(s_fm_dt_gb, 0, sizeof(s_fm_dt_gb));
    memset(s_fm_dt_chip, 0, sizeof(s_fm_dt_chip));
    s_fm_dt_prog = s_fm_dt_sub = s_fm_dt_hdr = s_fm_dt_left = s_fm_dt_body = s_fm_dt_pop = s_fm_dt_nh = s_fm_dt_hpad = nullptr;
    memset(&s_fd_rf, 0, sizeof(s_fd_rf));
    memset(&s_fd_sort, 0, sizeof(s_fd_sort));
    memset(&s_fd_close, 0, sizeof(s_fd_close));
}
static void fm_details_panel(void);
static void fm_dt_rebuild_async(void*) { if (s_fm_dt_root) fm_details_panel(); }
static void fm_dt_close_async(void*) { if (s_fm_dt_root && s_sheet == s_fm_dt_root) sheet_close(); }
static void fm_dt_close_cb(lv_event_t*) { lv_async_call(fm_dt_close_async, nullptr); }
static void fm_dt_rf_cb(lv_event_t*)
{
    if (s_fm_rf) { fm_rf_cancel("stopped by user"); flash("Refresh stopped"); }
    else {
        app_snapshot_t& snap = *snapbuf();
        app_state_snapshot(&snap);
        fm_rf_start(&snap);
    }
    fm_dt_refresh();
}
static void fm_dt_chip_style(void)
{
    for (int c = 0; c < 4; ++c) {
        if (!s_fm_dt_chip[c]) continue;
        bool on = c == s_fm_dt_grp;
        uint32_t gc = c ? k_grp_col[c - 1] : C_BLUE;
        lv_obj_set_style_bg_color(s_fm_dt_chip[c], lv_color_hex(on ? gc : C_BG), 0);
        lv_obj_set_style_border_color(s_fm_dt_chip[c], lv_color_hex(gc), 0);
        lv_obj_t* l = lv_obj_get_child(s_fm_dt_chip[c], 0);
        if (l) lv_obj_set_style_text_color(l, lv_color_hex(on ? 0xFFFFFF : C_INK), 0);
    }
}
static void fm_dt_chip_cb(lv_event_t* e)
{
    int c = (int)(intptr_t)lv_event_get_user_data(e);
    if (c < 0 || c > 3 || c == s_fm_dt_grp) return;
    s_fm_dt_grp = (uint8_t)c;
    fm_dt_chip_style();
    if (s_fm_dt_body) { lv_obj_scroll_to_x(s_fm_dt_body, 0, LV_ANIM_OFF); }
    fm_dt_relayout(true);
    ESP_LOGI("findmy", "details: showing %s columns", k_chip_names[c]);
}
static void fm_dt_body_scroll_cb(lv_event_t*)
{
    if (!s_fm_dt_body) return;
    int32_t x = lv_obj_get_scroll_x(s_fm_dt_body), y = lv_obj_get_scroll_y(s_fm_dt_body);
    if (s_fm_dt_hdr && lv_obj_get_scroll_x(s_fm_dt_hdr) != x) lv_obj_scroll_to_x(s_fm_dt_hdr, x, LV_ANIM_OFF);
    if (s_fm_dt_left && lv_obj_get_scroll_y(s_fm_dt_left) != y) lv_obj_scroll_to_y(s_fm_dt_left, y, LV_ANIM_OFF);
}
static void fm_dt_left_scroll_cb(lv_event_t*)
{
    if (!s_fm_dt_left || !s_fm_dt_body) return;
    int32_t y = lv_obj_get_scroll_y(s_fm_dt_left);
    if (lv_obj_get_scroll_y(s_fm_dt_body) != y) lv_obj_scroll_to_y(s_fm_dt_body, y, LV_ANIM_OFF);
}
/* sort dropdown */
static void fm_dt_pop_close(void) { if (s_fm_dt_pop) { lv_obj_delete_async(s_fm_dt_pop); s_fm_dt_pop = nullptr; } }
static void fm_dt_pop_bg_cb(lv_event_t* e) { if (lv_event_get_target(e) == lv_event_get_current_target(e)) fm_dt_pop_close(); }
static void fm_dt_pick_cb(lv_event_t* e)
{
    int f = (int)(intptr_t)lv_event_get_user_data(e);
    if (f >= 100) s_fm_desc = f == 101;
    else if (f >= 0 && f < FL_N) s_fm_lm = (uint8_t)f;
    else return;
    fm_save_relay();
    s_fm_pos_dirty = true;
    ESP_LOGI("findmy", "details: sort and pin labels by %s, %s", k_fl_names[s_fm_lm], s_fm_desc ? "descending" : "ascending");
    s_fm_dt_pop = nullptr; /* deleted with the rebuild */
    lv_async_call(fm_dt_rebuild_async, nullptr);
}
static lv_obj_t* fm_dt_pop_row(lv_obj_t* card, const char* t, bool on, int ud)
{
    lv_obj_t* r = lv_button_create(card);
    plain(r, on ? C_SURF : C_BG);
    lv_obj_set_size(r, LV_PCT(100), FM_DT_POP_ROW);
    lv_obj_set_style_bg_color(r, lv_color_hex(C_LINE), LV_STATE_PRESSED);
    lv_obj_set_style_radius(r, 8, 0);
    lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* l = label(r, t, FM_DT_FONT, on ? C_BLUE : C_INK);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 12, 0);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    if (on) { lv_obj_t* k = label(r, LV_SYMBOL_OK, FM_DT_FONT, C_BLUE); lv_obj_align(k, LV_ALIGN_RIGHT_MID, -12, 0); lv_obj_remove_flag(k, LV_OBJ_FLAG_CLICKABLE); }
    lv_obj_add_event_cb(r, fm_dt_pick_cb, LV_EVENT_CLICKED, (void*)(intptr_t)ud);
    return r;
}
static void fm_dt_pop_head(lv_obj_t* card, const char* t, uint32_t col)
{
    lv_obj_t* h = label(card, t, FM_DT_GFONT, col);
    lv_obj_set_style_pad_left(h, 6, 0);
    lv_obj_set_style_pad_top(h, 6, 0);
}
static void fm_dt_sort_cb(lv_event_t*)
{
    if (!s_fm_dt_root) return;
    if (s_fm_dt_pop) { fm_dt_pop_close(); return; }
    s_fm_dt_pop = lv_obj_create(s_fm_dt_root);
    plain(s_fm_dt_pop, 0x000000);
    lv_obj_set_style_bg_opa(s_fm_dt_pop, LV_OPA_20, 0);
    lv_obj_set_size(s_fm_dt_pop, M_SCREEN_W, M_SCREEN_H);
    lv_obj_add_flag(s_fm_dt_pop, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_pos(s_fm_dt_pop, 0, 0);
    lv_obj_remove_flag(s_fm_dt_pop, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_fm_dt_pop, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_fm_dt_pop, fm_dt_pop_bg_cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* card = box(s_fm_dt_pop, C_BG);
    lv_obj_set_width(card, FM_DT_POP_W);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_max_height(card, M_SCREEN_H - FM_DT_BAR_H - 12, 0);
    lv_obj_set_style_radius(card, 14, 0);
    lv_obj_set_style_shadow_width(card, 24, 0);
    lv_obj_set_style_shadow_opa(card, LV_OPA_40, 0);
    lv_obj_set_style_pad_all(card, 8, 0);
    lv_obj_set_style_pad_row(card, 2, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(card, LV_DIR_VER);
    lv_obj_align(card, LV_ALIGN_TOP_RIGHT, -8, FM_DT_BAR_H);
    fm_dt_pop_head(card, "Sort by (also the map pin label)", C_MID);
    fm_dt_pop_row(card, LV_SYMBOL_UP "  Ascending", !s_fm_desc, 100);
    fm_dt_pop_row(card, LV_SYMBOL_DOWN "  Descending", s_fm_desc, 101);
    fm_dt_pop_row(card, k_fl_names[FL_NAME], s_fm_lm == FL_NAME, FL_NAME);
    for (int g = 0; g < 3; ++g) {
        fm_dt_pop_head(card, k_grp_names[g], k_grp_col[g]);
        for (int f = 1; f < FL_N; ++f) if (k_fl_grp[f] == g) fm_dt_pop_row(card, k_fl_names[f], f == s_fm_lm, f);
    }
}
static lv_obj_t* fm_dt_cell(lv_obj_t* parent, const char* t, const lv_font_t* font, uint32_t col, int y, int h)
{
    lv_obj_t* l = label(parent, t, font, col);
    lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_pad_left(l, FM_DT_CPAD / 2, 0);
    lv_obj_set_style_border_side(l, LV_BORDER_SIDE_LEFT, 0);
    lv_obj_set_style_border_color(l, lv_color_hex(C_LINE), 0);
    lv_obj_set_style_border_width(l, 0, 0);
    int lh = (int)lv_font_get_line_height(font);
    lv_obj_set_style_pad_top(l, (h - lh) / 2, 0);
    lv_obj_set_height(l, h);
    lv_obj_set_pos(l, 0, y);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    return l;
}
static lv_obj_t* fm_dt_pane(lv_obj_t* parent, int x, int y, int w, int h)
{
    lv_obj_t* p = lv_obj_create(parent);
    lv_obj_remove_style_all(p);
    lv_obj_set_pos(p, x, y);
    lv_obj_set_size(p, w, h);
    lv_obj_set_style_pad_all(p, 0, 0);
    lv_obj_set_scrollbar_mode(p, LV_SCROLLBAR_MODE_OFF);
    return p;
}
static void fm_details_panel(void)
{
    if (!s_fm) return;
    sheet_close(); /* also deletes a Details view that is open (rebuild) */
    int mem = 0;
    for (int i = 0; i < FM_MAX; ++i) if (s_fm[i].used) mem++;
    lv_obj_t* root = lv_obj_create(lv_screen_active());
    s_sheet = root;
    s_fm_dt_root = root;
    plain(root, C_BG);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(root, 0, 0);
    lv_obj_set_style_pad_all(root, 0, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_add_flag(root, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_pos(root, 0, 0);
    lv_obj_set_size(root, M_SCREEN_W, M_SCREEN_H);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(root, LV_OBJ_FLAG_CLICKABLE); /* taps never fall through to the map */
    lv_obj_add_event_cb(root, fm_dt_root_del_cb, LV_EVENT_DELETE, nullptr);
    memset(s_fm_dt_c, 0, sizeof(s_fm_dt_c));

    /* top bar: title, sort subtitle and group chips on the left; Refresh, Sort, Close on the right */
    const int bw = FM_FAB + 8;
    lv_obj_t* bar = fm_dt_pane(root, 0, 0, M_SCREEN_W, FM_DT_BAR_H);
    lv_obj_set_style_bg_color(bar, lv_color_hex(C_SURF), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    char t[80];
    snprintf(t, sizeof(t), "Details (%d)", mem);
    lv_obj_t* tl = label(bar, t, FM_DT_TFONT, C_INK);
    lv_obj_set_pos(tl, 12, 4);
    snprintf(t, sizeof(t), "by %s %s", k_fl_names[s_fm_lm], s_fm_desc ? LV_SYMBOL_DOWN : LV_SYMBOL_UP);
    s_fm_dt_sub = label(bar, t, FM_DT_SFONT, C_BLUE);
    lv_label_set_long_mode(s_fm_dt_sub, LV_LABEL_LONG_DOT);
    {
        int tw0 = fm_tw("Details (00)", FM_DT_TFONT) + 26;
        int sw = M_SCREEN_W - 3 * bw - 16 - tw0;
        lv_obj_set_width(s_fm_dt_sub, sw > 40 ? sw : 40);
        lv_obj_set_pos(s_fm_dt_sub, tw0, 4 + (int)lv_font_get_line_height(FM_DT_TFONT) - (int)lv_font_get_line_height(FM_DT_SFONT) - 2);
    }
    for (int c = 0; c < 4; ++c) {
        lv_obj_t* b = lv_button_create(bar);
        lv_obj_set_size(b, FM_DT_CHIP_W, FM_DT_CHIP_H);
        lv_obj_set_pos(b, 12 + c * (FM_DT_CHIP_W + 6), FM_DT_BAR_H - FM_DT_CHIP_H - 5);
        lv_obj_set_style_radius(b, FM_DT_CHIP_H / 2, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_set_style_border_width(b, 2, 0);
        lv_obj_set_style_pad_all(b, 0, 0);
        lv_obj_t* l = label(b, k_chip_names[c], FM_DT_HFONT, C_INK);
        lv_obj_center(l);
        lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(b, fm_dt_chip_cb, LV_EVENT_CLICKED, (void*)(intptr_t)c);
        s_fm_dt_chip[c] = b;
    }
    fm_dt_chip_style();
    fm_cbtn_make(&s_fd_close, bar, LV_SYMBOL_CLOSE, "Close", fm_dt_close_cb);
    lv_obj_set_style_text_font(s_fd_close.ico, FM_DT_TFONT, 0);
    lv_obj_align(s_fd_close.btn, LV_ALIGN_RIGHT_MID, -8, 0);
    fm_cbtn_make(&s_fd_sort, bar, LV_SYMBOL_LIST, "Sort", fm_dt_sort_cb);
    lv_obj_set_style_text_font(s_fd_sort.ico, FM_DT_TFONT, 0);
    lv_obj_align(s_fd_sort.btn, LV_ALIGN_RIGHT_MID, -8 - bw, 0);
    fm_cbtn_make(&s_fd_rf, bar, FMI_REFRESH, "Refresh", fm_dt_rf_cb);
    lv_obj_align(s_fd_rf.btn, LV_ALIGN_RIGHT_MID, -8 - 2 * bw, 0);

    /* footer: Refresh progress */
    lv_obj_t* foot = fm_dt_pane(root, 0, M_SCREEN_H - FM_DT_FOOT_H, M_SCREEN_W, FM_DT_FOOT_H);
    lv_obj_set_style_bg_color(foot, lv_color_hex(C_SURF), 0);
    lv_obj_set_style_bg_opa(foot, LV_OPA_COVER, 0);
    lv_obj_remove_flag(foot, LV_OBJ_FLAG_SCROLLABLE);
    s_fm_dt_prog = label(foot, "", FM_DT_SFONT, C_MID);
    lv_label_set_long_mode(s_fm_dt_prog, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_fm_dt_prog, M_SCREEN_W - 24);
    lv_obj_align(s_fm_dt_prog, LV_ALIGN_LEFT_MID, 12, 0);

    /* order */
    int ord[FM_MAX], k = 0;
    for (int i = 0; i < FM_MAX; ++i) if (s_fm[i].used) ord[k++] = i;
    for (int a = 1; a < k; ++a) { /* insertion sort, stable; unknown values last in both directions */
        int v = ord[a], b = a - 1;
        while (b >= 0) {
            bool less;
            if (s_fm_lm == FL_NAME) {
                int c = strcasecmp(s_fm[v].name, s_fm[ord[b]].name);
                less = s_fm_desc ? c > 0 : c < 0;
            } else {
                bool kva, kvb;
                double ka = fm_sort_key(&s_fm[v], s_fm_lm, &kva), kb = fm_sort_key(&s_fm[ord[b]], s_fm_lm, &kvb);
                less = kva && (!kvb || (s_fm_desc ? ka > kb : ka < kb));
            }
            if (!less) break;
            ord[b + 1] = ord[b];
            b--;
        }
        ord[b + 1] = v;
    }

    /* table: name column pinned on the left, the rest scrolls both ways; the two-row header follows sideways */
    const int top = FM_DT_BAR_H, bh = M_SCREEN_H - top - FM_DT_HDR_H - FM_DT_FOOT_H;
    s_fm_dt_nh = fm_dt_pane(root, 0, top, FM_DT_NAME_MIN, FM_DT_HDR_H);
    lv_obj_remove_flag(s_fm_dt_nh, LV_OBJ_FLAG_SCROLLABLE);
    {
        lv_obj_t* l = fm_dt_cell(s_fm_dt_nh, s_fm_lm == FL_NAME ? (s_fm_desc ? "Name " LV_SYMBOL_DOWN : "Name " LV_SYMBOL_UP) : "Name",
                                 FM_DT_HFONT, s_fm_lm == FL_NAME ? C_BLUE : C_MID, FM_DT_GH_H, FM_DT_CH_H);
        lv_obj_set_x(l, 4);
        lv_obj_set_width(l, LV_SIZE_CONTENT); /* short header; the pane width follows the names */
    }
    s_fm_dt_hdr = fm_dt_pane(root, FM_DT_NAME_MIN, top, M_SCREEN_W - FM_DT_NAME_MIN, FM_DT_HDR_H);
    lv_obj_remove_flag(s_fm_dt_hdr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scroll_dir(s_fm_dt_hdr, LV_DIR_HOR);
    for (int g = 0; g < 3; ++g) {
        s_fm_dt_gl[g] = label(s_fm_dt_hdr, k_grp_names[g], FM_DT_GFONT, k_grp_col[g]);
        lv_obj_set_style_text_align(s_fm_dt_gl[g], LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(s_fm_dt_gl[g], LV_LABEL_LONG_CLIP);
        lv_obj_remove_flag(s_fm_dt_gl[g], LV_OBJ_FLAG_CLICKABLE);
        s_fm_dt_gb[g] = lv_obj_create(s_fm_dt_hdr);
        lv_obj_remove_style_all(s_fm_dt_gb[g]);
        lv_obj_set_height(s_fm_dt_gb[g], 3);
        lv_obj_set_style_radius(s_fm_dt_gb[g], 2, 0);
        lv_obj_set_style_bg_color(s_fm_dt_gb[g], lv_color_hex(k_grp_col[g]), 0);
        lv_obj_set_style_bg_opa(s_fm_dt_gb[g], LV_OPA_70, 0);
        lv_obj_remove_flag(s_fm_dt_gb[g], LV_OBJ_FLAG_CLICKABLE);
    }
    for (int f = 1; f < FL_N; ++f) {
        fm_dt_hdr_text(f, t, sizeof(t));
        s_fm_dt_hc[f] = fm_dt_cell(s_fm_dt_hdr, t, FM_DT_HFONT, f == s_fm_lm ? C_BLUE : C_MID, FM_DT_GH_H, FM_DT_CH_H);
    }
    s_fm_dt_hpad = fm_dt_pane(s_fm_dt_hdr, 0, 0, 24, 1); /* room for the body's vertical scrollbar */
    lv_obj_t* line = fm_dt_pane(root, 0, top + FM_DT_HDR_H - 1, M_SCREEN_W, 1);
    lv_obj_set_style_bg_color(line, lv_color_hex(C_LINE), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);

    s_fm_dt_left = fm_dt_pane(root, 0, top + FM_DT_HDR_H, FM_DT_NAME_MIN, bh);
    lv_obj_set_scroll_dir(s_fm_dt_left, LV_DIR_VER);
    lv_obj_add_event_cb(s_fm_dt_left, fm_dt_left_scroll_cb, LV_EVENT_SCROLL, nullptr);
    s_fm_dt_body = fm_dt_pane(root, FM_DT_NAME_MIN, top + FM_DT_HDR_H, M_SCREEN_W - FM_DT_NAME_MIN, bh);
    lv_obj_set_scroll_dir(s_fm_dt_body, LV_DIR_ALL);
    lv_obj_set_scrollbar_mode(s_fm_dt_body, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_add_event_cb(s_fm_dt_body, fm_dt_body_scroll_cb, LV_EVENT_SCROLL, nullptr);

    if (!k) {
        lv_obj_t* l = label(s_fm_dt_left, "Nobody yet", FM_DT_FONT, C_MID);
        lv_obj_set_pos(l, 12, 16);
    }
    char b[64];
    const int lh = (int)lv_font_get_line_height(FM_DT_FONT), slh = (int)lv_font_get_line_height(FM_DT_SFONT);
    const int ny = (FM_DT_ROW_H - lh - slh) / 2;
    for (int q = 0; q < k; ++q) {
        int i = ord[q];
        fm_member_t* m = &s_fm[i];
        const int y = q * FM_DT_ROW_H;
        uint32_t zebra = (q & 1) ? C_SURF : C_BG;
        lv_obj_t* r = lv_button_create(s_fm_dt_left);
        plain(r, zebra);
        lv_obj_set_style_radius(r, 0, 0);
        lv_obj_set_pos(r, 0, y);
        lv_obj_set_size(r, FM_DT_NAME_MIN, FM_DT_ROW_H);
        lv_obj_set_style_bg_color(r, lv_color_hex(C_LINE), LV_STATE_PRESSED);
        lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t* dot = lv_obj_create(r);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, 14, 14);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hex(fm_col(i)), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_pos(dot, 8, ny + (lh - 14) / 2);
        lv_obj_t* nl = label(r, m->name, FM_DT_FONT, C_INK);
        lv_label_set_long_mode(nl, LV_LABEL_LONG_DOT);
        lv_obj_set_pos(nl, 28, ny);
        lv_obj_remove_flag(nl, LV_OBJ_FLAG_CLICKABLE);
        s_fm_dt_nl[i] = nl;
        uint32_t col;
        fm_dt_status(m, b, sizeof(b), &col);
        lv_obj_t* sl = label(r, b, FM_DT_SFONT, col);
        lv_label_set_long_mode(sl, LV_LABEL_LONG_DOT);
        lv_obj_set_pos(sl, 28, ny + lh);
        lv_obj_remove_flag(sl, LV_OBJ_FLAG_CLICKABLE);
        s_fm_dt_c[i][FL_NAME] = sl;
        s_fm_dt_rl[i] = r;
        lv_obj_add_event_cb(r, fm_mp_hold_cb, LV_EVENT_LONG_PRESSED, (void*)(intptr_t)i);
        lv_obj_add_event_cb(r, fm_mp_row_cb, LV_EVENT_SHORT_CLICKED, (void*)(intptr_t)i);

        lv_obj_t* rr = lv_button_create(s_fm_dt_body);
        plain(rr, zebra);
        lv_obj_set_style_radius(rr, 0, 0);
        lv_obj_set_pos(rr, 0, y);
        lv_obj_set_size(rr, 100, FM_DT_ROW_H);
        lv_obj_set_style_bg_color(rr, lv_color_hex(C_LINE), LV_STATE_PRESSED);
        lv_obj_remove_flag(rr, LV_OBJ_FLAG_SCROLLABLE);
        for (int f = 1; f < FL_N; ++f) {
            bool known = fm_cell_text(m, f, b, sizeof(b));
            s_fm_dt_c[i][f] = fm_dt_cell(rr, b, FM_DT_FONT, f == s_fm_lm ? C_BLUE : known ? C_INK : C_MID, 0, FM_DT_ROW_H);
            if (f == FL_SNR) {
                lv_obj_set_style_pad_left(s_fm_dt_c[i][f], FM_DT_CPAD / 2 + FM_SB_PAD, 0);
                s_fm_dt_snr[i] = fm_sb_make(rr);
                fm_sb_set(s_fm_dt_snr[i], m);
            }
        }
        s_fm_dt_rr[i] = rr;
        lv_obj_add_event_cb(rr, fm_mp_hold_cb, LV_EVENT_LONG_PRESSED, (void*)(intptr_t)i);
        lv_obj_add_event_cb(rr, fm_mp_row_cb, LV_EVENT_SHORT_CLICKED, (void*)(intptr_t)i);
    }
    if (k) { /* same scroll height on both panes, so the name column always lines up */
        fm_dt_pane(s_fm_dt_left, 0, k * FM_DT_ROW_H, 1, 24);
        fm_dt_pane(s_fm_dt_body, 0, k * FM_DT_ROW_H, 1, 24);
    }
    fm_dt_refresh();
    fm_dt_relayout(true);
    int tw = 0, nvis = 0;
    for (int f = 1; f < FL_N; ++f) if (s_dt_w[f]) { tw += s_dt_w[f]; nvis++; }
    ESP_LOGI("findmy", "details view %dx%d at %d,%d (screen %dx%d), %d rows, name %d px, %d columns %d px in %d px",
             (int)lv_obj_get_width(root), (int)lv_obj_get_height(root), (int)lv_obj_get_x(root), (int)lv_obj_get_y(root),
             (int)lv_obj_get_width(lv_screen_active()), (int)lv_obj_get_height(lv_screen_active()), k, s_dt_nw, nvis, tw, M_SCREEN_W - s_dt_nw);
}
static void fm_details_cb(lv_event_t*) { fm_details_panel(); }
static void fm_s_members(int) { fm_members_panel(); }
static void fm_s_group(int) { fm_group_cb(nullptr); }
static void fm_s_auto(int) { fm_auto_cb(nullptr); }

/* Allow my location to members: sets Telemetry + Location in my radio's contact flags for every member
 * that is on my contacts (confirm first). A Deny mode is switched to Allow flagged in the same step. */
static uint8_t s_fm_al_keys[FM_MAX][32];
static int     s_fm_al_n;
static void fm_allow_yes(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (snap.self.other_have && (snap.self.tel_base == 0 || snap.self.tel_loc == 0)) {
        uint8_t b = snap.self.tel_base == 0 ? 1 : snap.self.tel_base, l = snap.self.tel_loc == 0 ? 1 : snap.self.tel_loc;
        if (ble_transport_set_sharing(b, l, snap.self.tel_env, snap.self.adv_loc))
            ESP_LOGI("perms", "find my: radio telemetry %u->%u, location %u->%u", snap.self.tel_base, b, snap.self.tel_loc, l);
    }
    int q = 0;
    for (int i = 0; i < s_fm_al_n; ++i)
        if (ble_transport_set_contact_flags(s_fm_al_keys[i], MC_CF_TBASE | MC_CF_TLOC, MC_CF_TBASE | MC_CF_TLOC)) q++;
    ESP_LOGI("perms", "find my: allow location for %d members (%d queued)", s_fm_al_n, q);
    if (!q) { flash(s_fm_al_n ? "Not sent: radio offline" : "Nothing to change"); return; }
    flash("Saving on your radio...");
    perm_watch(1, 6 + 3 * q);
}
static void fm_allow_members(int)
{
    if (!s_fm) return;
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (snap.stage != CONN_ONLINE && snap.stage != CONN_SYNCING) { toast("Not connected", "Connect your radio first."); return; }
    int mem = 0, skip = 0, have = 0;
    s_fm_al_n = 0;
    static char names[160];
    int no = 0;
    names[0] = 0;
    for (int i = 0; i < FM_MAX; ++i) {
        if (!s_fm[i].used) continue;
        mem++;
        int ci = -1;
        for (int j = 0; j < snap.n_contacts; ++j) if (memcmp(snap.contacts[j].pubkey, s_fm[i].k, 6) == 0) { ci = j; break; }
        if (ci < 0) { skip++; continue; }
        uint8_t f = snap.contacts[ci].flags;
        if ((f & (MC_CF_TBASE | MC_CF_TLOC)) == (MC_CF_TBASE | MC_CF_TLOC)) { have++; continue; }
        memcpy(s_fm_al_keys[s_fm_al_n++], snap.contacts[ci].pubkey, 32);
        if (no < (int)sizeof(names) - 40) no += snprintf(names + no, sizeof(names) - no, "%s%.20s", no ? ", " : "", snap.contacts[ci].name);
    }
    static char b[520];
    int o;
    if (!s_fm_al_n) o = snprintf(b, sizeof(b), "Nothing to change: %d of %d members already have Telemetry + Location in your radio%s.", have, mem,
                                 skip ? " (others are not on your contacts)" : "");
    else o = snprintf(b, sizeof(b), "Lets %d member%s read your location when they request it: %s. Sets Telemetry + Location for them in "
                      "your own radio's contacts (nothing is sent over the mesh).%s", s_fm_al_n, s_fm_al_n == 1 ? "" : "s", names,
                      have ? " Others already allowed." : "");
    if (skip && s_fm_al_n && o < (int)sizeof(b)) o += snprintf(b + o, sizeof(b) - o, " %d not on your contacts: skipped.", skip);
    if (snap.self.other_have && o < (int)sizeof(b)) {
        if (snap.self.tel_base == 0 || snap.self.tel_loc == 0)
            o += snprintf(b + o, sizeof(b) - o, "\nYour radio is set to Deny for %s: this also switches it to Allow flagged contacts.",
                          snap.self.tel_base == 0 && snap.self.tel_loc == 0 ? "telemetry and location" : snap.self.tel_base == 0 ? "telemetry" : "location");
        else if (snap.self.tel_base == 2 && snap.self.tel_loc == 2)
            o += snprintf(b + o, sizeof(b) - o, "\nYour radio already allows everyone (Allow all); the flags matter only if you switch to Allow flagged.");
    }
    if (o < (int)sizeof(b)) snprintf(b + o, sizeof(b) - o, "\nEach member still has to allow you on their own radio for you to see them.");
    if (!s_fm_al_n) { sheet_item_t it[1] = { item("OK", nullptr) }; sheet_open("Allow my location to members", b, it, 1); return; }
    sheet_item_t it[2] = { item(LV_SYMBOL_OK "   Allow on my radio", fm_allow_yes, 0, C_BLUE), item("Cancel", nullptr) };
    sheet_open("Allow my location to members?", b, it, 2);
}

/* Members whose Telemetry + Location flags are missing in my radio (fills s_fm_al_keys for fm_allow_yes). */
static void fm_al_collect(const app_snapshot_t* s, char* names, size_t nn, char* nc, size_t ncn, int* have, int* skip)
{
    s_fm_al_n = 0;
    *have = *skip = 0;
    int no = 0, nco = 0;
    names[0] = nc[0] = 0;
    for (int i = 0; i < FM_MAX; ++i) {
        if (!s_fm[i].used) continue;
        int ci = fm_contact_of(s, s_fm[i].k);
        if (ci < 0) {
            (*skip)++;
            if (nco < (int)ncn - 30) nco += snprintf(nc + nco, ncn - nco, "%s%.20s", nco ? ", " : "", s_fm[i].name);
            continue;
        }
        uint8_t f = s->contacts[ci].flags;
        if ((f & (MC_CF_TBASE | MC_CF_TLOC)) == (MC_CF_TBASE | MC_CF_TLOC)) { (*have)++; continue; }
        memcpy(s_fm_al_keys[s_fm_al_n++], s->contacts[ci].pubkey, 32);
        if (no < (int)nn - 30) no += snprintf(names + no, nn - no, "%s%.20s", no ? ", " : "", s->contacts[ci].name);
    }
}
static void fm_share_enable(int)
{
    fm_allow_yes(0);
    fm_share_consent(0);
}
/* Before sharing: every known member allowed (Telemetry + Location) and the radio not on Deny. Prompt if not. */
static void fm_share_check(void)
{
    if (!s_fm) return;
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    static char names[200], nc[160];
    int have = 0, skip = 0;
    fm_al_collect(&snap, names, sizeof(names), nc, sizeof(nc), &have, &skip);
    bool deny = snap.self.other_have && (snap.self.tel_base == 0 || snap.self.tel_loc == 0);
    ESP_LOGI("findmy", "share check: %d member%s allowed, %d missing Telemetry + Location, %d not contacts, radio modes %s",
             have, have == 1 ? "" : "s", s_fm_al_n, skip, !snap.self.other_have ? "not read" : deny ? "Deny" : "ok");
    bool dry = s_fm_share_dry; /* self-test: show the check only, never start sharing */
    s_fm_share_dry = false;
    if (!s_fm_al_n && !deny) { if (!dry) fm_share_consent(0); return; }
    static char body[720];
    int o = snprintf(body, sizeof(body), "Some members cannot read your location yet:");
    if (deny && o < (int)sizeof(body))
        o += snprintf(body + o, sizeof(body) - o, "\n- Your radio's %s is set to Deny (Enable switches it to Allow flagged contacts).",
                      snap.self.tel_base == 0 && snap.self.tel_loc == 0 ? "Telemetry and Location" : snap.self.tel_base == 0 ? "Telemetry" : "Location");
    if (s_fm_al_n && o < (int)sizeof(body))
        o += snprintf(body + o, sizeof(body) - o, "\n- No Telemetry + Location for %d member%s: %s.", s_fm_al_n, s_fm_al_n == 1 ? "" : "s", names);
    if (skip && o < (int)sizeof(body))
        o += snprintf(body + o, sizeof(body) - o, "\n- Not on your contacts yet (allowed once their advert arrives): %s.", nc);
    if (o < (int)sizeof(body))
        snprintf(body + o, sizeof(body) - o, "\nEnable writes these permissions on your own radio (nothing is sent over the mesh), then asks to start sharing.");
    sheet_item_t it[3] = { item(LV_SYMBOL_OK "   Enable permissions & share", fm_share_enable, 0, C_BLUE),
                           item("Share without them", fm_share_consent, 0), item("Cancel", nullptr) };
    sheet_open("Permissions missing", body, it, 3);
}

/* Join: radio-wide Telemetry and Location to at least Allow flagged contacts (Allow all is kept). The modes before are
 * kept so Leave can put them back. */
static void fm_join_modes(const app_snapshot_t* s)
{
    uint8_t b = s->self.tel_base ? s->self.tel_base : 1, l = s->self.tel_loc ? s->self.tel_loc : 1;
    if (b == s->self.tel_base && l == s->self.tel_loc) {
        ESP_LOGI("findmy", "join: radio telemetry %u / location %u already allow members, unchanged", s->self.tel_base, s->self.tel_loc);
        return;
    }
    bool ok = ble_transport_set_sharing(b, l, s->self.tel_env, s->self.adv_loc);
    if (ok) { s_fm_prev_b = s->self.tel_base; s_fm_prev_l = s->self.tel_loc; fm_save_join(); }
    ESP_LOGI("findmy", "join: radio telemetry %u->%u, location %u->%u (%s)", s->self.tel_base, b, s->self.tel_loc, l, ok ? "sent" : "not sent");
}

/* ---------- Join & share / Leave ----------
 * Join (user presses it): radio-wide Telemetry and Location to at least Allow flagged contacts (Allow all is kept),
 * auto-share on for this group, one "joined Find My" text post on the group channel, one SAR beacon if the radio
 * has a fresh GPS fix, and a flood self advert so members can add me as a contact. */
static void fm_join_yes(int qr)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (s_fm_ch_idx <= 0) { toast("No group", "Pick or create the find-my channel first."); return; }
    if (snap.stage != CONN_ONLINE && snap.stage != CONN_SYNCING) {
        toast("Not connected", "Connect your radio, then Join in Settings > Find My.");
        return;
    }
    if (snap.self.other_have) fm_join_modes(&snap);
    else { s_fm_modes_pend = true; ESP_LOGW("findmy", "join: radio sharing modes not read yet; set once they are"); }
    s_fm_as = true;
    s_fm_jk = fm_group_key();
    for (int i = 0; i < FM_MAX; ++i) { s_fm[i].ap_n = 0; s_fm[i].ap_t = 0; }
    fm_save_join();
    ble_transport_send_channel((uint8_t)s_fm_ch_idx, "joined Find My");
    bool bc = false;
    if (s_fm_have_key && snap.self.tel_have && snap.self.tel_gps && (snap.self.tel_lat_e6 || snap.self.tel_lon_e6) &&
        up_s() - snap.self.tel_up_s <= 60) {
        uint8_t p[FM_LEN];
        p[0] = FM_MAGIC;
        memcpy(p + 1, s_fm_self_key, 6);
        fm_wr_i32(p + 7, snap.self.tel_lat_e6);
        fm_wr_i32(p + 11, snap.self.tel_lon_e6);
        p[15] = 0;
        bc = ble_transport_send_channel_data((uint8_t)s_fm_ch_idx, FM_DTYPE, p, FM_LEN);
    }
    ble_transport_advert_mode(true);
    ESP_LOGI("findmy", "joined \"%s\" slot %d (key %08lx): post \"joined Find My\", %s, flood advert", s_fm_ch, s_fm_ch_idx,
             (unsigned long)s_fm_jk, bc ? "position beacon" : "no beacon (no fresh GPS fix)");
    /* "Join & share": live beacons start now when a GPS is usable (the join notice was the consent). */
    if (!s_fm_share && fm_gps_state() == 2) {
        fm_share_reset();
        s_fm_share = true;
        s_fm_gps_poll = 0;
        ble_transport_refresh_gps();
        fm_save_join();
        ESP_LOGI("findmy", "joined: live position beacons on");
        flash("Joined: sharing my location with members");
    } else flash(s_fm_share ? "Joined: sharing my location with members" : "Joined. No GPS yet: tap Share when it has one");
    mark();
    if (qr) fm_show_qr(0);
}
static void fm_join_no(int qr)
{
    ESP_LOGI("findmy", "join declined for \"%s\"", s_fm_ch);
    if (qr) fm_show_qr(0);
}
static void fm_join_prompt(bool qr)
{
    if (s_fm_ch_idx <= 0) { if (qr) fm_show_qr(0); return; }
    if (fm_joined()) { if (qr) fm_show_qr(0); return; }
    static char title[48];
    static char body[900];
    snprintf(title, sizeof(title), "Join %.24s?", s_fm_ch);
    snprintf(body, sizeof(body),
             "Join %s: your location will be shared with group members and you will see theirs.\n"
             "Join sets your radio's Telemetry and Location to at least \"Allow flagged contacts\" (Allow all is kept) and "
             "allows Telemetry + Location for every member, now and as people join. It posts \"joined Find My\" on %s "
             "(plus one position beacon if your radio has a GPS fix), sends a flood advert so members can add you and starts "
             "your live position beacons when a GPS is available. "
             "Leave any time: Settings > Find My.\nBy joining you agree your location is shared with this group and may be relayed by the Master. Leave find-my to stop.%s",
             s_fm_ch, s_fm_ch,
             s_fm_ch_kind == MC_CHAN_HASHTAG ? "\nWARNING: hashtag channel - anyone who knows its name can join and see you." : "");
    sheet_item_t it[2] = { item(LV_SYMBOL_OK "   Join & share", fm_join_yes, qr ? 1 : 0, C_BLUE), item("Cancel", fm_join_no, qr ? 1 : 0) };
    sheet_open(title, body, it, 2);
}
static void fm_s_join(int) { fm_join_prompt(false); }

/* ---------- received invite DM: parse, show Join, add the channel only after confirm ---------- */
static char    s_fm_inv_name[MC_NAME_LEN];
static uint8_t s_fm_inv_secret[16];

static bool fm_invite_fill(const mc_msg_t* m, fm_invite_t* out)
{
    if (!m || !out) return false;
    if (m->kind != MC_MSG_DM_IN && m->kind != MC_MSG_DM_OUT) return false;
    /* A bare channel link is not a location invite. */
    if (fm_invite_parse(m->text, out) && fm_invite_location(m->text)) return true;
    if (!fm_invite_looks(m->text)) return false;
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    char buf[512];
    fm_invite_gather(&snap, m, buf, sizeof(buf));
    return fm_invite_parse(buf, out) && fm_invite_location(buf);
}
static bool fm_invite_is(const mc_msg_t* m)
{
    fm_invite_t iv;
    return fm_invite_fill(m, &iv);
}
static int fm_invite_existing_slot(const app_snapshot_t* s, const uint8_t secret[16])
{
    for (int i = 1; i < MC_MAX_CHANNELS; ++i) {
        const channel_t* c = &s->channels[i];
        if (c->present && c->have_secret && memcmp(c->secret, secret, 16) == 0) return i;
    }
    return -1;
}
static void fm_invite_join_yes(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (snap.stage != CONN_ONLINE && snap.stage != CONN_SYNCING) {
        toast("Not connected", "Connect your radio, then tap the invite again.");
        return;
    }
    int slot = fm_invite_existing_slot(&snap, s_fm_inv_secret);
    uint8_t idx = 0;
    if (slot > 0) idx = (uint8_t)slot;
    else {
        int rc = ble_transport_set_channel(-1, s_fm_inv_name, s_fm_inv_secret, MC_CHAN_PRIVATE, &idx);
        if (rc != 0) { toast("Could not add channel", chan_err(rc)); return; }
    }
    fm_adopt_group(s_fm_inv_name, s_fm_inv_secret, idx);
    if (s_fm_ch_idx <= 0) {
        toast("Could not use channel", "The channel was added but Find My did not take it. Open Find My and pick it.");
        return;
    }
    fm_join_yes(0);
}
static void fm_invite_open(uint32_t id)
{
    mc_msg_t m;
    if (!app_state_get_msg(id, &m)) return;
    fm_invite_t iv;
    if (!fm_invite_fill(&m, &iv)) {
        toast("Not an invite", "This message does not contain a Find My channel name and key.");
        return;
    }
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int slot = fm_invite_existing_slot(&snap, iv.secret);
    if (fm_joined() && slot > 0 && slot == s_fm_ch_idx) {
        char body[160];
        snprintf(body, sizeof(body), "You have already joined %.40s.", iv.name[0] ? iv.name : "this Find My group");
        toast("Already a member", body);
        return;
    }
    snprintf(s_fm_inv_name, sizeof(s_fm_inv_name), "%s", iv.name);
    memcpy(s_fm_inv_secret, iv.secret, 16);
    static char title[48];
    static char body[900];
    snprintf(title, sizeof(title), "Join %.24s?", iv.name);
    const char* switch_note = (fm_joined() && s_fm_ch[0] && slot != s_fm_ch_idx)
        ? " You are already in another Find My group; joining this one switches to it."
        : "";
    snprintf(body, sizeof(body),
             "This is an invite to the Find My group %s. Your location will be shared with group members and you will see theirs.%s\n"
             "Join adds that private channel to this radio if it is not there already, sets Telemetry and Location to at least "
             "\"Allow flagged contacts\" (Allow all is kept), allows Telemetry + Location for every member, posts \"joined Find My\" "
             "on %s (plus one position beacon if your radio has a GPS fix) and sends a flood advert so members can add you. "
             "Leave any time: Settings > Find My.\nBy joining you agree your location is shared with this group and may be relayed by the Master. Leave find-my to stop.",
             iv.name, switch_note, iv.name);

    sheet_item_t it[2] = { item(LV_SYMBOL_OK "   Join & share", fm_invite_join_yes, 0, C_BLUE), item("Cancel", nullptr) };
    sheet_open(title, body, it, 2);
}
static void fm_invite_btn_cb(lv_event_t* e)
{
    lv_event_stop_bubbling(e);
    fm_invite_open((uint32_t)(uintptr_t)lv_event_get_user_data(e));
}
static void fm_leave_do(int all)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int n = 0;
    for (int i = 0; i < s_fm_apk_n; ++i) {
        int ci = fm_contact_of(&snap, s_fm_apk[i]);
        if (ci < 0) continue; /* contact gone: nothing to clear */
        fm_wq_push(s_fm_apk[i], 0, snap.contacts[ci].name);
        n++;
    }
    s_fm_apk_n = 0;
    s_fm_modes_pend = false;
    if (s_fm_prev_b != 0xFF && snap.self.other_have) {
        uint8_t jb = s_fm_prev_b ? s_fm_prev_b : 1, jl = s_fm_prev_l ? s_fm_prev_l : 1;
        if (snap.self.tel_base == jb && snap.self.tel_loc == jl) { /* still what Join set: restore */
            bool ok = ble_transport_set_sharing(s_fm_prev_b, s_fm_prev_l, snap.self.tel_env, snap.self.adv_loc);
            ESP_LOGI("findmy", "leave: radio telemetry %u->%u, location %u->%u (%s)", jb, s_fm_prev_b, jl, s_fm_prev_l, ok ? "sent" : "not sent");
        }
        s_fm_prev_b = s_fm_prev_l = 0xFF;
    }
    if (all)
        for (int i = 0; i < FM_MAX; ++i) {
            if (!s_fm[i].used) continue;
            int ci = fm_contact_of(&snap, s_fm[i].k);
            if (ci < 0 || !(snap.contacts[ci].flags & (MC_CF_TBASE | MC_CF_TLOC))) continue;
            fm_wq_push(snap.contacts[ci].pubkey, 0, snap.contacts[ci].name);
            n++;
        }
    s_fm_as = false;
    s_fm_jk = 0;
    s_fm_resume = false;
    if (s_fm_share) { s_fm_share = false; fm_share_reset(); }
    fm_save_join();
    ESP_LOGI("findmy", "left Find My: auto-share off, beacons off, clearing Telemetry + Location for %d contact%s (%s)", n, n == 1 ? "" : "s",
             all ? "all members" : "only the ones Find My allowed");
    flash("Left: stopped sharing");
    mark();
    fm_gpx_ask(true); /* after the stop: never in its way */
}
static void fm_leave_prompt(int)
{
    static char body[520];
    snprintf(body, sizeof(body),
             "Turns auto-share off, stops your position beacons and clears Telemetry + Location for the %d contact%s Find My "
             "allowed automatically. Contacts you allowed yourself keep theirs unless you pick the second option. If Join "
             "changed your radio-wide Telemetry / Location modes, they go back to what they were. Members stay on your map. "
             "Nothing is sent over the mesh.", s_fm_apk_n, s_fm_apk_n == 1 ? "" : "s");
    sheet_item_t it[3] = { item(LV_SYMBOL_CLOSE "   Leave & stop sharing", fm_leave_do, 0, C_RED),
                           item(LV_SYMBOL_CLOSE "   Leave & clear every member", fm_leave_do, 1, C_RED), item("Cancel", nullptr) };
    sheet_open("Leave find-my?", body, it, 3);
}

static void fm_relay_on(int)
{
    s_fm_relay = true;
    fm_save_relay();
    ESP_LOGI("findmy", "relay (Master) turned on");
    flash("Relaying positions to find-my");
    mark();
}
static void fm_relay_toggle(int)
{
    if (s_fm_relay) {
        s_fm_relay = false;
        s_fm_wl_n = 0;
        for (int i = 0; i < FM_MAX; ++i) s_fm[i].rl_pend = false;
        fm_save_relay();
        ESP_LOGI("findmy", "relay (Master) turned off");
        flash("Relay off");
        mark();
        return;
    }
    static char body[420];
    snprintf(body, sizeof(body),
             "As Master, every position a member answers to your telemetry request is re-sent on %s (at most once a minute "
             "per member, 4 s apart) so the whole group sees it. Relays never get relayed again. New members who post "
             "\"joined Find My\" get one welcome notice (editable). Each relay or notice is a mesh transmission.", s_fm_ch);
    sheet_item_t it[2] = { item(LV_SYMBOL_SHUFFLE "   Turn relay on", fm_relay_on, 0, C_RED), item("Cancel", nullptr) };
    sheet_open("Relay positions (Master)?", body, it, 2);
}
static void fm_wt_save(void)
{
    const char* v = gf_val(0);
    if (!v[0]) snprintf(s_fm_wt, sizeof(s_fm_wt), "%s", FM_WELCOME_DEF);
    else snprintf(s_fm_wt, sizeof(s_fm_wt), "%s", v);
    gf_close();
    fm_save_relay();
    ESP_LOGI("findmy", "welcome text set (%u bytes)", (unsigned)strlen(s_fm_wt));
    flash(v[0] ? "Welcome notice saved" : "Welcome notice reset to default");
}
static void fm_wt_edit(int)
{
    const char* l[1] = { "Text" };
    gf_show("Welcome notice", "Sent once on find-my to each new member while Relay (Master) is on. <name> becomes their name. "
            "Up to 150 characters; empty = default. Long texts are cut to fit one message.", 1, l, nullptr, fm_wt_save);
    lv_textarea_set_max_length(s_gf_ta[0], FM_WT_MAX);
    lv_textarea_set_text(s_gf_ta[0], s_fm_wt);
}

/* gear: opens the one Settings screen at its Find My section */
static void fm_settings_cb(lv_event_t*) { s_st_focus = 1; go(V_SETTINGS); }
/* the old gear sheet; every entry now lives in Settings > Find My */
__attribute__((unused)) static void fm_settings_sheet(lv_event_t*)
{
    sheet_item_t it[13];
    int n = 0;
    char l[48];
    if (s_fm_ch_idx > 0) snprintf(l, sizeof(l), LV_SYMBOL_LIST "   Group: %.16s (slot %d)", s_fm_ch, s_fm_ch_idx);
    else snprintf(l, sizeof(l), LV_SYMBOL_LIST "   Group: none - pick or create");
    it[n++] = item(l, fm_s_group, 0, s_fm_ch_idx > 0 ? C_INK : C_RED);
    if (s_fm_ch_idx > 0) {
        if (fm_joined()) it[n++] = item(LV_SYMBOL_CLOSE "   Leave find-my / stop sharing", fm_leave_prompt, 0, C_RED);
        else it[n++] = item(LV_SYMBOL_OK "   Join find-my & share", fm_s_join, 0, C_BLUE);
    }
    it[n++] = item(LV_SYMBOL_REFRESH "   Rescan radio channels", fm_rescan, 0, C_BLUE);
    if (s_fm_ch_idx > 0) it[n++] = item(LV_SYMBOL_IMAGE "   Show QR to invite", fm_show_qr, 0, C_BLUE);
    int ex = fm_named_slot();
    if (ex > 0 && ex != s_fm_ch_idx) {
        snprintf(l, sizeof(l), LV_SYMBOL_OK "   find-my exists: use slot %d", ex);
        it[n++] = item(l, fm_use_existing, 0, C_BLUE);
    } else if (ex <= 0 && s_fm_ready && !s_fm_pend && s_fm_online)
        it[n++] = item(LV_SYMBOL_PLUS "   Create private channel find-my", fm_create, 0, C_BLUE);
    if (!s_fm_ivl) snprintf(l, sizeof(l), LV_SYMBOL_LOOP "   Auto-request interval: off");
    else snprintf(l, sizeof(l), LV_SYMBOL_LOOP "   Auto-request every %u min", (unsigned)s_fm_ivl);
    it[n++] = item(l, fm_s_auto);
    int mem = 0;
    for (int i = 0; i < FM_MAX; ++i) if (s_fm[i].used) mem++;
    snprintf(l, sizeof(l), LV_SYMBOL_DIRECTORY "   Members (%d): view, remove", mem);
    it[n++] = item(l, fm_s_members);
    it[n++] = item(LV_SYMBOL_EYE_OPEN "   Allow my location to members", fm_allow_members, 0, C_BLUE);
    it[n++] = item(s_fm_relay ? LV_SYMBOL_SHUFFLE "   Relay positions to find-my (Master): on" : LV_SYMBOL_SHUFFLE "   Relay positions to find-my (Master): off",
                   fm_relay_toggle, 0, s_fm_relay ? C_RED : C_INK);
    it[n++] = item(LV_SYMBOL_EDIT "   Welcome notice text...", fm_wt_edit, 0, C_INK);
    it[n++] = item(LV_SYMBOL_WARNING "   Why no answer? (permissions)", fm_help, 0, C_BLUE);
    it[n++] = item(LV_SYMBOL_DOWNLOAD "   Update maps (this view)...", wifi_update_maps_fm, 0, C_BLUE);
    it[n++] = item("Close", nullptr);
    static char body[200];
    fm_state_text(body, sizeof(body));
    sheet_open("Find My settings", body, it, n);
}
/* auto button: tap toggles (first tap with no interval opens the choice) */
static void fm_autobtn_cb(lv_event_t*)
{
    if (!s_fm_ivl) { fm_auto_cb(nullptr); return; }
    if (s_fm_auto) { fm_auto_stop(0); fm_gpx_ask(true); }
    else fm_auto_start(0);
}

static lv_obj_t* fm_col(lv_obj_t* parent, lv_align_t al)
{
    lv_obj_t* c = lv_obj_create(parent);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(c, 12, 0);
    lv_obj_set_style_pad_row(c, FM_COL_GAP, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    /* never taller than the map: on a short map (JC1060 landscape) the buttons scroll up and down */
    lv_obj_set_style_max_height(c, LV_PCT(100), 0);
    lv_obj_set_scroll_dir(c, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(c, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE); /* the gaps still pan the map */
    lv_obj_align(c, al, 0, 0);
    return c;
}

static void fm_log_layout(const char* when)
{
    if (!s_fm_box) return;
    lv_obj_t* par = lv_obj_get_parent(s_fm_box);
    ESP_LOGI("findmy", "%s: screen %dx%d, find-my box %dx%d at y=%d, map %dx%d, tile grid %dx%d px", when, (int)lv_obj_get_width(par),
             (int)lv_obj_get_height(par), (int)lv_obj_get_width(s_fm_box), (int)lv_obj_get_height(s_fm_box), (int)lv_obj_get_y(s_fm_box),
             (int)lv_obj_get_width(s_fm_map), (int)lv_obj_get_height(s_fm_map), FM_GC * FM_TILE, FM_GR * FM_TILE);
    ESP_LOGI("findmy", "%s: left actions column x=%d y=%d %dx%d (%u buttons %dx%d), right map column x=%d y=%d %dx%d (%u buttons), "
             "status at x=%d", when, (int)lv_obj_get_x(s_fm_lcol), (int)lv_obj_get_y(s_fm_lcol), (int)lv_obj_get_width(s_fm_lcol),
             (int)lv_obj_get_height(s_fm_lcol), (unsigned)lv_obj_get_child_count(s_fm_lcol), (int)lv_obj_get_width(s_fc_req.btn),
             (int)lv_obj_get_height(s_fc_req.btn), (int)lv_obj_get_x(s_fm_rcol), (int)lv_obj_get_y(s_fm_rcol), (int)lv_obj_get_width(s_fm_rcol),
             (int)lv_obj_get_height(s_fm_rcol), (unsigned)lv_obj_get_child_count(s_fm_rcol), (int)lv_obj_get_x(s_fm_status));
    int bottom = lv_obj_get_y(s_fm_lcol) + lv_obj_get_height(s_fm_lcol);
    if (bottom > lv_obj_get_height(s_fm_map) || lv_obj_get_x(s_fm_rcol) + lv_obj_get_width(s_fm_rcol) > lv_obj_get_width(s_fm_map))
        ESP_LOGW("findmy", "%s: a column does not fit the map (left bottom %d, map h %d)", when, bottom, (int)lv_obj_get_height(s_fm_map));
}

/* Boot check of the Find My geometry, laid out as the tab really shows it (other views hidden, footer kept),
 * all within one LVGL lock so nothing of it reaches the screen. */
static void fm_boot_layout_check(void)
{
    static bool checked;
    if (checked || !s_fm_box || s_view == V_FIND) return;
    checked = true;
    lv_obj_t* par = lv_obj_get_parent(s_fm_box);
    uint32_t n = lv_obj_get_child_count(par);
    if (n > 24) n = 24;
    bool was_hidden[24];
    for (uint32_t i = 0; i < n; ++i) {
        lv_obj_t* c = lv_obj_get_child(par, (int32_t)i);
        was_hidden[i] = lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN);
        if (c == s_fm_box) lv_obj_remove_flag(c, LV_OBJ_FLAG_HIDDEN);
        else if (c != s_nav && !lv_obj_has_flag(c, LV_OBJ_FLAG_FLOATING)) lv_obj_add_flag(c, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_remove_flag(s_nav, LV_OBJ_FLAG_HIDDEN);
    lv_obj_update_layout(par);
    fm_log_layout("boot layout check");
    for (uint32_t i = 0; i < n; ++i) {
        lv_obj_t* c = lv_obj_get_child(par, (int32_t)i);
        if (was_hidden[i]) lv_obj_add_flag(c, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(c, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_update_layout(par);
}

/* ---------- build ---------- */
static void build_findmy(lv_obj_t* scr)
{
    fm_load();
    /* The map is the whole tab (app bar hidden, bottom nav kept). Actions: icon column on the left.
     * Map controls: icon column on the right (as on the Map tab). Configuration: the gear. */
    s_fm_box = box(scr, C_BG);
    lv_obj_set_width(s_fm_box, LV_PCT(100));
    lv_obj_set_flex_grow(s_fm_box, 1);
    lv_obj_set_style_pad_all(s_fm_box, 0, 0);
    lv_obj_add_flag(s_fm_box, LV_OBJ_FLAG_HIDDEN);

    s_fm_map = box(s_fm_box, FM_MAP_BG);
    lv_obj_set_size(s_fm_map, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_pad_all(s_fm_map, 0, 0);
    s_fm_tiles = lv_obj_create(s_fm_map);
    lv_obj_add_flag(s_fm_tiles, LV_OBJ_FLAG_USER_1); /* map layer: tiles and pins sit outside the view on purpose (layout self-test skips it) */
    lv_obj_remove_style_all(s_fm_tiles);
    lv_obj_set_size(s_fm_tiles, LV_PCT(100), LV_PCT(100));
    lv_obj_remove_flag(s_fm_tiles, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_fm_tiles, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_fm_tiles, fm_drag_cb, LV_EVENT_PRESSING, nullptr);
    for (int i = 0; i < FM_GC * FM_GR; ++i) {
        s_fm_dsc[i].header.magic = LV_IMAGE_HEADER_MAGIC;
        s_fm_dsc[i].header.cf = LV_COLOR_FORMAT_RGB565;
        s_fm_dsc[i].header.w = FM_TILE;
        s_fm_dsc[i].header.h = FM_TILE;
        s_fm_dsc[i].header.stride = FM_TILE * 2;
        s_fm_dsc[i].data_size = FM_TILE * FM_TILE * 2;
        s_fm_img[i] = lv_image_create(s_fm_tiles);
        lv_obj_add_flag(s_fm_img[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_fm_img[i], LV_OBJ_FLAG_CLICKABLE);
    }

    const int side = FM_FAB + 24 + 8; /* column width + margin */
    /* slim status overlay, top, between the columns */
    s_fm_status = lv_label_create(s_fm_map);
    lv_label_set_text(s_fm_status, " ");
    lv_obj_set_width(s_fm_status, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(s_fm_status, M_SCREEN_W - 2 * side, 0);
    lv_label_set_long_mode(s_fm_status, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_fm_status, FONT_META, 0);
    lv_obj_set_style_text_color(s_fm_status, lv_color_hex(C_INK), 0);
    lv_obj_set_style_bg_color(s_fm_status, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_fm_status, LV_OPA_80, 0);
    lv_obj_set_style_radius(s_fm_status, 10, 0);
    lv_obj_set_style_pad_hor(s_fm_status, 12, 0);
    lv_obj_set_style_pad_ver(s_fm_status, 6, 0);
    lv_obj_align(s_fm_status, LV_ALIGN_TOP_LEFT, side, 12);

    s_fm_nomap = lv_label_create(s_fm_map);
    lv_label_set_text(s_fm_nomap, "No map");
    lv_obj_set_style_text_font(s_fm_nomap, FONT_BODY, 0);
    lv_obj_set_style_text_color(s_fm_nomap, lv_color_hex(C_MID), 0);
    lv_obj_set_style_bg_color(s_fm_nomap, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_fm_nomap, LV_OPA_80, 0);
    lv_obj_set_style_radius(s_fm_nomap, 8, 0);
    lv_obj_set_style_pad_hor(s_fm_nomap, 10, 0);
    lv_obj_set_style_pad_ver(s_fm_nomap, 4, 0);
    lv_obj_align(s_fm_nomap, LV_ALIGN_BOTTOM_LEFT, side, -40);
    lv_obj_add_flag(s_fm_nomap, LV_OBJ_FLAG_HIDDEN);

    /* left: gear (config), then the on-screen actions */
    s_fm_lcol = fm_col(s_fm_map, LV_ALIGN_TOP_LEFT);
    fm_cbtn_make(&s_fc_set, s_fm_lcol, FMI_SETTINGS, "Settings", fm_settings_cb);
    fm_cbtn_make(&s_fc_grp, s_fm_lcol, FMI_TAG, "find-my", fm_group_cb);
    fm_cbtn_make(&s_fc_req, s_fm_lcol, FMI_SEARCHING, "Ask", fm_req_cb);
    fm_cbtn_make(&s_fc_share, s_fm_lcol, FMI_LOC_ON, "Share", fm_share_cb);
    fm_cbtn_make(&s_fc_auto, s_fm_lcol, FMI_SCHEDULE, "Auto off", fm_autobtn_cb);
    lv_obj_add_event_cb(s_fc_auto.btn, fm_auto_cb, LV_EVENT_LONG_PRESSED, nullptr); /* hold: choose the interval */
    fm_cbtn_make(&s_fc_mem, s_fm_lcol, FMI_GROUP, "Members", fm_members_cb2);
    s_fm_badge = lv_label_create(s_fc_mem.btn);
    lv_label_set_text(s_fm_badge, "0");
    lv_obj_set_style_text_font(s_fm_badge, FM_CAP_FONT, 0);
    lv_obj_set_style_text_color(s_fm_badge, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_color(s_fm_badge, lv_color_hex(C_RED), 0);
    lv_obj_set_style_bg_opa(s_fm_badge, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_fm_badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_hor(s_fm_badge, 6, 0);
    lv_obj_set_style_pad_ver(s_fm_badge, 1, 0);
    lv_obj_align(s_fm_badge, LV_ALIGN_TOP_RIGHT, -2, 2);
    lv_obj_add_flag(s_fm_badge, LV_OBJ_FLAG_HIDDEN);

    /* right: map controls */
    s_fm_rcol = fm_col(s_fm_map, LV_ALIGN_TOP_RIGHT);
    fm_cbtn_make(&s_fc_zin, s_fm_rcol, FMI_ADD, nullptr, fm_zin_cb);
    fm_cbtn_make(&s_fc_zout, s_fm_rcol, FMI_REMOVE, nullptr, fm_zout_cb);
    s_fm_zlbl = lv_label_create(s_fm_rcol);
    lv_label_set_text(s_fm_zlbl, "z14");
    lv_obj_set_style_text_font(s_fm_zlbl, FONT_META, 0);
    lv_obj_set_style_text_color(s_fm_zlbl, lv_color_hex(C_INK), 0);
    lv_obj_set_style_bg_color(s_fm_zlbl, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_fm_zlbl, LV_OPA_70, 0);
    lv_obj_set_style_radius(s_fm_zlbl, 6, 0);
    lv_obj_set_style_pad_hor(s_fm_zlbl, 6, 0);
    fm_cbtn_make(&s_fc_me, s_fm_rcol, FMI_MYLOC, nullptr, fm_me_cb);
    fm_cbtn_make(&s_fc_fit, s_fm_rcol, FMI_FIT, nullptr, fm_fit_cb);
    fm_cbtn_make(&s_fc_tiles, s_fm_rcol, FMI_REFRESH, nullptr, fm_refresh_cb);
    fm_cbtn_make(&s_fc_det, s_fm_rcol, FMI_FIT, nullptr, fm_details_cb); /* Details list (hops, SNR, distance, ...) */
    lv_obj_set_style_text_font(s_fc_det.ico, FONT_ROW, 0);
    lv_label_set_text(s_fc_det.ico, LV_SYMBOL_LIST);

    lv_obj_t* attr = lv_label_create(s_fm_map);
    map_attr_add(attr); /* pill + text; follows the map source */
    lv_obj_align(attr, LV_ALIGN_BOTTOM_LEFT, 8, -8);

    fm_center(FM_HOME_LAT, FM_HOME_LON);
    map_tiles_listen(fm_tiles_cb);
}
