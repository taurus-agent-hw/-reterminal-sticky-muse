/*
 * Muse Native Traditional Chinese Mini-Games Hub (Plan B) +
 * Taurus CrossPlay ota_2 Dual-Boot Switcher (Plan A).
 *
 * All 6 Native E-Ink Games support 單人 (AI/Solo) + 雙人同機 (Local 2P) +
 * ESP-NOW 鄰近雙機連線 (NearbyHost / NearbyJoin):
 *  1. 四子棋 (Connect Four 7x6): AI / 雙人 / ESP-NOW + 悔棋 + 落子箭頭 + 連線標記
 *  2. 五子棋 (Gomoku 9x9): 格線交叉點落子 + 星位 + 強化 AI + 雙人 / ESP-NOW + 悔棋
 *  3. 2048 (4x4): 滑動/按鍵雙操作 + 雙人輪流共盤比高分 + ESP-NOW 同步隨機種子
 *  4. 踩地雷 (Minesweeper 9x9): 首擊必安全 + 雙人輪流翻格避雷 + ESP-NOW 同盤對戰
 *  5. 海戰 (Battleship 8x8): AI / 雙人同機過場交接 / ESP-NOW 雙機各自看己方艦隊開火
 *  6. 記憶翻牌 (Memory Match 4x4): 高對比幾何圖形 + 雙人回合配對計分 + ESP-NOW 同步牌組
 *  7. 切換 Taurus CrossPlay (ota_2 雙系統): 1-tap reboot to 15+ CrossPlay games
 */

#include "muse_eink_games.h"
#include "muse_eink_otadata.h"
extern "C" {
#include "muse_state.h"
#if CONFIG_PM_ENABLE
#include "esp_pm.h"
#endif
}
#include "taurus/sticky_toolbox_kbd.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "muse_eink_util.h"
#include "esp_heap_caps.h"

#include "esp_app_format.h"
#include "esp_log.h"
#include "esp_now.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_rom_crc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs.h"

namespace muse_eink {

static const char *TAG = "muse.games";

enum class GameView : uint8_t {
    Hub = 0,
    ConnectFour = 1,
    Gomoku = 2,
    Game2048 = 3,
    Minesweeper = 4,
    Battleship = 5,
    Memory = 6,
};

enum class PlayMode : uint8_t { VsAi = 0, Local2P = 1, NearbyHost = 2, NearbyJoin = 3 };

struct __attribute__((packed)) MuseGamePkt {
    char magic[4];      /* "MGAM" */
    uint8_t game_id;    /* 1..6 */
    uint8_t msg_type;   /* 1=BEACON, 2=JOIN, 3=MOVE, 4=RESET, 5=BS_ACK, 6=MEM_DECK, 7=UNDO_REQ, 8=UNDO_RSP, 9=PING, 10=PONG, 11=MOVE_ACK */
    uint8_t x;
    uint8_t y;
    uint16_t seq;
    uint32_t seed;
    uint8_t extra[16];
};

static uint32_t next_rng(uint32_t &state)
{
    if (state == 0) state = 0x12345678u;
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

static bool s_open = false;
static bool s_switching_ota2 = false;
static bool s_switch_drawn = false;
static const esp_partition_t *s_switch_target = nullptr;
static GameView s_view = GameView::Hub;
static PlayMode s_mode = PlayMode::VsAi;
static char s_notice[96] = "";
static int s_partial_cnt = 0;

/* --- Shared Turn & Board State (ConnectFour 7x6 & Gomoku 9x9) --- */
static constexpr int kC4Cols = 7, kC4Rows = 6;
static constexpr int kGmSize = 9;
static uint8_t s_board[9][9] = {};  /* 0=empty, 1=P1, 2=P2 */
static uint8_t s_turn = 1;          /* 1 or 2 (shared across all 2P games) */
static uint8_t s_winner = 0;        /* 0=playing, 1=P1, 2=P2, 3=draw */
static int8_t s_last_x = -1, s_last_y = -1;
static uint8_t s_hist_x[81] = {};
static uint8_t s_hist_y[81] = {};
static uint8_t s_hist_p[81] = {};
static int s_hist_len = 0;
static int8_t s_win_x[5] = {};
static int8_t s_win_y[5] = {};
static int s_win_len = 0;

/* --- 2048 State --- */
static int s_2048[4][4] = {};
static int s_2048_score = 0;
static int s_2048_best = 0;
static int s_2048_scores[2] = {0, 0};
static bool s_2048_over = false;
static bool s_2048_won = false;
static uint32_t s_2048_rng = 0;
struct State2048 {
    int grid[4][4];
    int score;
    int scores[2];
    uint8_t turn;
};
static State2048 *s_2048_hist = nullptr;
static State2048 *ensure_2048_hist(void)
{
    if (!s_2048_hist) {
        s_2048_hist = (State2048 *)muse_eink_util::psram_calloc(16, sizeof(State2048));
    }
    return s_2048_hist;
}
static int s_2048_hist_len = 0;
static bool s_swipe_active = false;
static int16_t s_swipe_x0 = 0, s_swipe_y0 = 0;

/* --- Minesweeper 9x9 State --- */
static constexpr int kMsN = 9;
static constexpr int kMsMines = 10;
static uint8_t s_ms_mine[9][9] = {};
static uint8_t s_ms_state[9][9] = {}; /* 0=hidden, 1=open, 2=flag */
static uint8_t s_ms_adj[9][9] = {};
static bool s_ms_placed = false;
static bool s_ms_flag_mode = false;
static uint8_t s_ms_result = 0; /* 0=playing, 1=P1 won, 2=P2 won, 3=draw/lost */
static uint8_t s_ms_loser = 0;  /* 1 or 2 when hitting a mine */
static int s_ms_scores[2] = {0, 0};
static int8_t s_ms_boom_x = -1, s_ms_boom_y = -1;
static uint32_t s_ms_seed = 0;

/* --- Battleship 8x8 State --- */
static constexpr int kBsN = 8;
static constexpr int kBsShipCount = 4;
static constexpr int kBsShipLens[4] = {4, 3, 3, 2};
static constexpr int kBsTotalCells = 12;
/* In VsAi & Nearby: p_ship = my fleet, e_ship = enemy fleet (empty in Nearby until sunk/ack),
   p_shot = enemy shots on me, e_shot = my shots on enemy.
   In Local2P: [0]=P1, [1]=P2 */
static uint8_t s_bs_ship[2][8][8] = {};
static uint8_t s_bs_shot[2][8][8] = {}; /* shot[target_idx][r][c]: 0=none, 1=miss, 2=hit */
static int s_bs_hits[2] = {0, 0};       /* hits scored by P1 ([0]) and P2 ([1]) */
static int s_bs_moves[2] = {0, 0};
static int s_bs_e_sunk_remote = 0;      /* sunk enemy ships in Nearby mode */
static uint8_t s_bs_winner = 0;         /* 0=playing, 1=P1, 2=P2/AI */
static int8_t s_bs_last_x[2] = {-1, -1};
static int8_t s_bs_last_y[2] = {-1, -1};
static bool s_bs_handoff = false;       /* Local2P privacy screen before current player's turn */
static bool s_bs_wait_pass = false;     /* Local2P shot fired, waiting for player to tap 換手 */
static bool s_bs_wait_ack = false;      /* Nearby waiting for opponent BS_ACK */
static int64_t s_bs_ack_sent_us = 0;
static uint8_t s_bs_ack_col = 0;
static uint8_t s_bs_ack_row = 0;
static uint8_t s_bs_ack_retries = 0;

/* --- Memory Match 4x4 State --- */
static uint8_t s_mem_val[16] = {};
static uint8_t s_mem_state[16] = {}; /* 0=down, 1=up, 2=matched */
static int8_t s_mem_p1 = -1, s_mem_p2 = -1;
static bool s_mem_mismatch = false;
static int s_mem_moves = 0;
static int s_mem_pairs = 0;
static int s_mem_scores[2] = {0, 0};
static int s_mem_best_moves = 0;
static bool s_scores_loaded = false;

static void games_load_scores(void)
{
    if (s_scores_loaded) return;
    s_scores_loaded = true;
    nvs_handle_t h{};
    if (nvs_open("muse_games", NVS_READONLY, &h) == ESP_OK) {
        int32_t v = 0;
        if (nvs_get_i32(h, "best_2048", &v) == ESP_OK && v > s_2048_best) s_2048_best = (int)v;
        if (nvs_get_i32(h, "best_mem", &v) == ESP_OK && v > 0) s_mem_best_moves = (int)v;
        nvs_close(h);
    }
}

static void games_save_i32(const char *key, int val)
{
    nvs_handle_t h{};
    if (nvs_open("muse_games", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i32(h, key, (int32_t)val);
        nvs_commit(h);
        nvs_close(h);
    }
}

/* --- UI Menu, Touch-Up, Preview & Undo Quota/Consent state --- */
static bool s_menu_open = false;
static bool s_menu_confirm_reset = false;
static bool s_menu_confirm_mode = false;
static int16_t s_touch_down_x = -1, s_touch_down_y = -1;
static int64_t s_touch_down_us = 0;
static bool s_touch_down_valid = false;
static int8_t s_preview_x = -1, s_preview_y = -1; /* Tap-to-preview for ConnectFour & Gomoku */

static constexpr int kUndoLimitSolo = 3;
static constexpr int kUndoLimit2P = 2;
static int s_undo_left[2] = {kUndoLimitSolo, kUndoLimitSolo};
static uint8_t s_2048_bonus_mask = 0; /* bit0=512 bonus, bit1=1024 bonus */
static bool s_undo_wait_ack = false;
static bool s_undo_prompt_open = false;
static uint8_t s_undo_req_player = 1;
static int64_t s_undo_req_us = 0;
static char s_game_toast[64] = "";
static int64_t s_toast_until_us = 0;

/* --- ESP-NOW Nearby Multiplayer state --- */
static bool s_espnow_active = false;
static bool s_peer_connected = false;
static bool s_peer_reconnecting = false;
static uint8_t s_peer_mac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
static uint16_t s_pkt_seq = 0;
static uint16_t s_last_peer_seq = 0;
static int64_t s_last_beacon_us = 0;
static int64_t s_last_ping_us = 0;
static int64_t s_last_rx_us = 0;
static bool s_pending_move_active = false;
static MuseGamePkt s_pending_move_pkt{};
static int64_t s_pending_move_us = 0;
static uint8_t s_pending_move_retries = 0;
static constexpr int kRxQueueCap = 8;
static std::atomic<uint8_t> s_rx_head{0};
static std::atomic<uint8_t> s_rx_tail{0};
static MuseGamePkt s_rx_q[kRxQueueCap] = {};
static uint8_t s_rx_src_q[kRxQueueCap][6] = {};
static int8_t s_saved_tx_power = 80;
static int8_t s_cur_tx_power = -1;
static int64_t s_last_activity_us = 0;
static bool s_espnow_idle_paused = false;

static void set_game_toast(const char *msg, int64_t dur_us = 3500000LL)
{
    if (!msg || !msg[0]) { s_game_toast[0] = '\0'; return; }
    snprintf(s_game_toast, sizeof(s_game_toast), "%s", msg);
    s_toast_until_us = esp_timer_get_time() + dur_us;
}

static void note_refresh(bool clean = false)
{
    if (clean || ++s_partial_cnt >= 16) {
        s_partial_cnt = 0;
        request_clean_refresh();
    } else {
        request_draw();
    }
}

/* --- Plan A: Taurus CrossPlay ota_2 Dual-Boot Detection & Switch --- */
using muse_eink::write_otadata_direct;

static void launch_crossplay_ota2(void)
{
    const esp_partition_t *p = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, nullptr);
    if (!p) {
        snprintf(s_notice, sizeof(s_notice), "找不到 ota_1 分區（請確認已刷 32MB 分區表）");
        note_refresh(false);
        return;
    }
    esp_app_desc_t desc{};
    if (esp_ota_get_partition_description(p, &desc) != ESP_OK || desc.magic_word != ESP_APP_DESC_MAGIC_WORD) {
        snprintf(s_notice, sizeof(s_notice), "ota_1 尚未燒錄 CrossPlay，請先執行 [2] 雙系統升級");
        note_refresh(false);
        return;
    }
    ESP_LOGI(TAG, "Switching boot partition to ota_1 (%s) and restarting...", desc.project_name);
    s_switching_ota2 = true;
    s_switch_target = p;
    s_switch_drawn = false;
    request_draw();
}

/* --- ESP-NOW Nearby P2P Multiplayer --- */
static void espnow_recv_cb(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (!info || !data || len != (int)sizeof(MuseGamePkt)) return;
    MuseGamePkt pkt{};
    memcpy(&pkt, data, sizeof(pkt));
    if (memcmp(pkt.magic, "MGAM", 4) != 0) return;
    uint8_t head = s_rx_head.load(std::memory_order_relaxed);
    uint8_t next = (uint8_t)((head + 1u) % kRxQueueCap);
    if (next == s_rx_tail.load(std::memory_order_acquire)) return; /* queue full */
    s_rx_q[head] = pkt;
    if (info->src_addr) memcpy(s_rx_src_q[head], info->src_addr, 6);
    else memset(s_rx_src_q[head], 0, 6);
    s_rx_head.store(next, std::memory_order_release);
    request_draw(); /* Wake ui_task immediately instead of waiting on IDLE sleep */
}

static void espnow_apply_tx_power(bool boost)
{
    if (!s_espnow_active) return;
    const muse_power_t pw = muse_state_power();
    const int8_t target = (pw.usb || boost || s_peer_reconnecting) ? 72 : 44; /* 18 dBm vs 11 dBm */
    if (target != s_cur_tx_power) {
        if (esp_wifi_set_max_tx_power(target) == ESP_OK) {
            s_cur_tx_power = target;
        }
    }
}

#if CONFIG_PM_ENABLE
static esp_pm_lock_handle_t s_espnow_pm_lock = nullptr;
static bool s_espnow_pm_held = false;
#endif

static void espnow_stop(void)
{
    s_espnow_idle_paused = false;
    if (!s_espnow_active) return;
    esp_now_unregister_recv_cb();
    esp_now_deinit();
    if (s_cur_tx_power >= 0 && s_saved_tx_power > 0) {
        esp_wifi_set_max_tx_power(s_saved_tx_power);
    }
    s_cur_tx_power = -1;
#if CONFIG_PM_ENABLE
    if (s_espnow_pm_held && s_espnow_pm_lock) {
        esp_pm_lock_release(s_espnow_pm_lock);
        s_espnow_pm_held = false;
    }
#endif
    muse_power_t pw = muse_state_power();
    esp_wifi_set_ps(pw.usb ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM);
    s_espnow_active = false;
    s_peer_connected = false;
    s_peer_reconnecting = false;
    s_pending_move_active = false;
    s_bs_wait_ack = false;
    s_undo_wait_ack = false;
    s_undo_prompt_open = false;
    s_last_peer_seq = 0;
    s_rx_head.store(0);
    s_rx_tail.store(0);
    memset(s_peer_mac, 0xFF, 6);
}

static bool espnow_start(void)
{
    if (s_espnow_active) return true;
    s_espnow_idle_paused = false;
    esp_wifi_scan_stop();
    esp_wifi_get_max_tx_power(&s_saved_tx_power);
    wifi_ap_record_t ap{};
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE);
    }
    esp_wifi_set_ps(WIFI_PS_NONE);
    if (esp_now_init() != ESP_OK) {
        ESP_LOGW(TAG, "esp_now_init failed (Wi-Fi may not be started yet)");
        muse_power_t pw = muse_state_power();
        esp_wifi_set_ps(pw.usb ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM);
        return false;
    }
#if CONFIG_PM_ENABLE
    if (!s_espnow_pm_lock) {
        esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "espnow_game", &s_espnow_pm_lock);
    }
    if (s_espnow_pm_lock && !s_espnow_pm_held) {
        esp_pm_lock_acquire(s_espnow_pm_lock);
        s_espnow_pm_held = true;
    }
#endif
    s_rx_head.store(0);
    s_rx_tail.store(0);
    esp_now_register_recv_cb(espnow_recv_cb);
    esp_now_peer_info_t bcast{};
    memset(bcast.peer_addr, 0xFF, 6);
    bcast.channel = 0;
    bcast.encrypt = false;
    esp_now_add_peer(&bcast);
    s_espnow_active = true;
    s_peer_connected = false;
    s_peer_reconnecting = false;
    s_pending_move_active = false;
    s_last_peer_seq = 0;
    s_last_beacon_us = 0;
    s_last_ping_us = 0;
    const int64_t now_us = esp_timer_get_time();
    s_last_rx_us = now_us;
    s_last_activity_us = now_us;
    s_cur_tx_power = -1;
    espnow_apply_tx_power(false);
    return true;
}

static void espnow_send(uint8_t msg_type, uint8_t x = 0, uint8_t y = 0, uint32_t seed = 0, const uint8_t *extra = nullptr)
{
    if (!s_espnow_active) return;
    MuseGamePkt pkt{};
    memcpy(pkt.magic, "MGAM", 4);
    pkt.game_id = (uint8_t)s_view;
    pkt.msg_type = msg_type;
    pkt.x = x;
    pkt.y = y;
    pkt.seq = ++s_pkt_seq;
    pkt.seed = seed;
    if (extra) memcpy(pkt.extra, extra, 16);
    const uint8_t *dst = (msg_type == 1 || !s_peer_connected)
                             ? (const uint8_t *)"\xFF\xFF\xFF\xFF\xFF\xFF"
                             : s_peer_mac;
    esp_now_send(dst, reinterpret_cast<const uint8_t *>(&pkt), sizeof(pkt));
    if (msg_type != 9 && msg_type != 10) {
        const int64_t now_tx = esp_timer_get_time();
        s_last_ping_us = now_tx;
        s_last_activity_us = now_tx;
    }
    if (msg_type == 3 && s_view != GameView::Battleship && s_peer_connected) {
        s_pending_move_active = true;
        s_pending_move_pkt = pkt;
        s_pending_move_us = esp_timer_get_time();
        s_pending_move_retries = 0;
    }
}

static bool is_my_turn(void)
{
    if (s_mode == PlayMode::VsAi) return s_turn == 1;
    if (s_mode == PlayMode::Local2P) return true;
    if (s_mode == PlayMode::NearbyHost) return s_peer_connected && s_turn == 1;
    if (s_mode == PlayMode::NearbyJoin) return s_peer_connected && s_turn == 2;
    return false;
}

static const char *mode_label(PlayMode m)
{
    switch (m) {
        case PlayMode::VsAi: return "單人";
        case PlayMode::Local2P: return "雙人";
        case PlayMode::NearbyHost: return "開房";
        case PlayMode::NearbyJoin: return "加入";
    }
    return "單人";
}

/* --- Game Logic: Connect Four & Gomoku 9x9 --- */
static void reset_undo_quotas(void)
{
    int lim = (s_mode == PlayMode::VsAi) ? kUndoLimitSolo : kUndoLimit2P;
    s_undo_left[0] = lim;
    s_undo_left[1] = lim;
    s_undo_wait_ack = false;
    s_undo_prompt_open = false;
}

static void reset_board(void)
{
    memset(s_board, 0, sizeof(s_board));
    s_turn = 1;
    s_winner = 0;
    s_last_x = -1;
    s_last_y = -1;
    s_preview_x = -1;
    s_preview_y = -1;
    s_hist_len = 0;
    s_win_len = 0;
    s_notice[0] = '\0';
    reset_undo_quotas();
}

static bool check_line_dir(int x, int y, int dx, int dy, int need, int maxX, int maxY, uint8_t p, bool store)
{
    int8_t lx[9] = {(int8_t)x};
    int8_t ly[9] = {(int8_t)y};
    int cnt = 1;
    for (int s = 1; s < need; ++s) {
        int nx = x + dx * s, ny = y + dy * s;
        if (nx < 0 || nx >= maxX || ny < 0 || ny >= maxY || s_board[ny][nx] != p) break;
        if (cnt < 9) { lx[cnt] = (int8_t)nx; ly[cnt] = (int8_t)ny; }
        ++cnt;
    }
    for (int s = 1; s < need; ++s) {
        int nx = x - dx * s, ny = y - dy * s;
        if (nx < 0 || nx >= maxX || ny < 0 || ny >= maxY || s_board[ny][nx] != p) break;
        if (cnt < 9) { lx[cnt] = (int8_t)nx; ly[cnt] = (int8_t)ny; }
        ++cnt;
    }
    if (cnt >= need) {
        if (store) {
            s_win_len = std::min(cnt, need);
            for (int i = 0; i < s_win_len; ++i) {
                s_win_x[i] = lx[i];
                s_win_y[i] = ly[i];
            }
        }
        return true;
    }
    return false;
}

static bool check_win(int x, int y, int need, int maxX, int maxY, uint8_t p, bool store = false)
{
    return check_line_dir(x, y, 1, 0, need, maxX, maxY, p, store) ||
           check_line_dir(x, y, 0, 1, need, maxX, maxY, p, store) ||
           check_line_dir(x, y, 1, 1, need, maxX, maxY, p, store) ||
           check_line_dir(x, y, 1, -1, need, maxX, maxY, p, store);
}

static bool is_win_cell(int x, int y)
{
    for (int i = 0; i < s_win_len; ++i) {
        if (s_win_x[i] == x && s_win_y[i] == y) return true;
    }
    return false;
}

static bool board_full(int maxX, int maxY)
{
    for (int r = 0; r < maxY; ++r)
        for (int c = 0; c < maxX; ++c)
            if (s_board[r][c] == 0) return false;
    return true;
}

static bool apply_c4_move(int col, uint8_t player)
{
    if (s_winner != 0 || col < 0 || col >= kC4Cols) return false;
    for (int r = kC4Rows - 1; r >= 0; --r) {
        if (s_board[r][col] == 0) {
            s_board[r][col] = player;
            s_last_x = (int8_t)col;
            s_last_y = (int8_t)r;
            if (s_hist_len < 81) {
                s_hist_x[s_hist_len] = (uint8_t)col;
                s_hist_y[s_hist_len] = (uint8_t)r;
                s_hist_p[s_hist_len] = player;
                ++s_hist_len;
            }
            if (check_win(col, r, 4, kC4Cols, kC4Rows, player, true)) s_winner = player;
            else if (board_full(kC4Cols, kC4Rows)) s_winner = 3;
            else s_turn = (player == 1) ? 2 : 1;
            return true;
        }
    }
    return false;
}

static void ai_c4_move(void)
{
    if (s_winner != 0) return;
    for (uint8_t check_p : {uint8_t(2), uint8_t(1)}) {
        for (int c = 0; c < kC4Cols; ++c) {
            for (int r = kC4Rows - 1; r >= 0; --r) {
                if (s_board[r][c] == 0) {
                    s_board[r][c] = check_p;
                    bool win = check_win(c, r, 4, kC4Cols, kC4Rows, check_p);
                    s_board[r][c] = 0;
                    if (win) { apply_c4_move(c, 2); return; }
                    break;
                }
            }
        }
    }
    static constexpr int kOrder[7] = {3, 2, 4, 1, 5, 0, 6};
    for (int c : kOrder) {
        for (int r = kC4Rows - 1; r >= 0; --r) {
            if (s_board[r][c] == 0) {
                bool unsafe = false;
                if (r > 0) {
                    s_board[r][c] = 2;
                    s_board[r - 1][c] = 1;
                    unsafe = check_win(c, r - 1, 4, kC4Cols, kC4Rows, 1);
                    s_board[r - 1][c] = 0;
                    s_board[r][c] = 0;
                }
                if (!unsafe && apply_c4_move(c, 2)) return;
                break;
            }
        }
    }
    for (int c : kOrder) {
        if (apply_c4_move(c, 2)) return;
    }
}

static bool apply_gm_move(int x, int y, uint8_t player)
{
    if (s_winner != 0 || x < 0 || x >= kGmSize || y < 0 || y >= kGmSize || s_board[y][x] != 0) return false;
    s_board[y][x] = player;
    s_last_x = (int8_t)x;
    s_last_y = (int8_t)y;
    if (s_hist_len < 81) {
        s_hist_x[s_hist_len] = (uint8_t)x;
        s_hist_y[s_hist_len] = (uint8_t)y;
        s_hist_p[s_hist_len] = player;
        ++s_hist_len;
    }
    if (check_win(x, y, 5, kGmSize, kGmSize, player, true)) s_winner = player;
    else if (board_full(kGmSize, kGmSize)) s_winner = 3;
    else s_turn = (player == 1) ? 2 : 1;
    return true;
}

static int gm_eval_dir(int x, int y, int dx, int dy, uint8_t p)
{
    int cnt = 1;
    bool open1 = false, open2 = false;
    for (int s = 1; s < 5; ++s) {
        int nx = x + dx * s, ny = y + dy * s;
        if (nx < 0 || nx >= kGmSize || ny < 0 || ny >= kGmSize) break;
        if (s_board[ny][nx] == p) ++cnt;
        else { if (s_board[ny][nx] == 0) open1 = true; break; }
    }
    for (int s = 1; s < 5; ++s) {
        int nx = x - dx * s, ny = y - dy * s;
        if (nx < 0 || nx >= kGmSize || ny < 0 || ny >= kGmSize) break;
        if (s_board[ny][nx] == p) ++cnt;
        else { if (s_board[ny][nx] == 0) open2 = true; break; }
    }
    if (cnt >= 5) return 1000000;
    if (cnt == 4) return (open1 && open2) ? 100000 : ((open1 || open2) ? 12000 : 0);
    if (cnt == 3) return (open1 && open2) ? 4500 : ((open1 || open2) ? 500 : 0);
    if (cnt == 2) return (open1 && open2) ? 180 : ((open1 || open2) ? 35 : 0);
    return (open1 && open2) ? 12 : 2;
}

static int gm_point_score(int x, int y, uint8_t p)
{
    static constexpr int kDirs[4][2] = {{1, 0}, {0, 1}, {1, 1}, {1, -1}};
    int total = 0;
    for (int i = 0; i < 4; ++i) total += gm_eval_dir(x, y, kDirs[i][0], kDirs[i][1], p);
    return total;
}

static void ai_gm_move(void)
{
    if (s_winner != 0) return;
    int best_score = -1, best_x = 4, best_y = 4;
    for (int y = 0; y < kGmSize; ++y) {
        for (int x = 0; x < kGmSize; ++x) {
            if (s_board[y][x] != 0) continue;
            int atk = gm_point_score(x, y, 2);
            int def = gm_point_score(x, y, 1);
            int score = atk + (def * 9) / 10 + (20 - (abs(x - 4) + abs(y - 4)));
            if (atk >= 1000000) score = 2000000;
            else if (def >= 1000000) score = 1500000;
            if (score > best_score) {
                best_score = score;
                best_x = x;
                best_y = y;
            }
        }
    }
    apply_gm_move(best_x, best_y, 2);
}

static bool undo_board_move(bool force_single_step = false)
{
    if (s_hist_len <= 0) return false;
    auto pop_one = [&]() {
        if (s_hist_len <= 0) return;
        --s_hist_len;
        s_board[s_hist_y[s_hist_len]][s_hist_x[s_hist_len]] = 0;
    };
    if (force_single_step || s_mode != PlayMode::VsAi) {
        pop_one();
    } else {
        pop_one();
        if (s_hist_len > 0 && s_hist_p[s_hist_len] == 2) pop_one();
    }
    s_winner = 0;
    s_win_len = 0;
    s_preview_x = -1;
    s_preview_y = -1;
    if (s_hist_len > 0) {
        s_last_x = (int8_t)s_hist_x[s_hist_len - 1];
        s_last_y = (int8_t)s_hist_y[s_hist_len - 1];
        s_turn = (s_hist_p[s_hist_len - 1] == 1) ? 2 : 1;
    } else {
        s_last_x = -1;
        s_last_y = -1;
        s_turn = 1;
    }
    if (s_mode == PlayMode::VsAi) s_turn = 1;
    return true;
}

/* --- Game Logic: 2048 (Solo + 2P Turn-Based + ESP-NOW) --- */
static void spawn_2048(void)
{
    int empty_r[16], empty_c[16], n = 0;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            if (s_2048[r][c] == 0) { empty_r[n] = r; empty_c[n] = c; ++n; }
    if (n == 0) return;
    int idx = (int)(next_rng(s_2048_rng) % (uint32_t)n);
    s_2048[empty_r[idx]][empty_c[idx]] = ((next_rng(s_2048_rng) % 10) == 0) ? 4 : 2;
}

static void reset_2048(uint32_t seed_override = 0)
{
    memset(s_2048, 0, sizeof(s_2048));
    s_2048_score = 0;
    s_2048_scores[0] = 0;
    s_2048_scores[1] = 0;
    s_turn = 1;
    s_2048_over = false;
    s_2048_won = false;
    s_2048_hist_len = 0;
    s_2048_bonus_mask = 0;
    reset_undo_quotas();
    s_2048_rng = seed_override ? seed_override : (esp_random() | 1u);
    spawn_2048();
    spawn_2048();
}

static bool can_move_2048(void)
{
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            if (s_2048[r][c] == 0) return true;
            if (c < 3 && s_2048[r][c] == s_2048[r][c + 1]) return true;
            if (r < 3 && s_2048[r][c] == s_2048[r + 1][c]) return true;
        }
    }
    return false;
}

static bool move_2048(int dir, uint8_t player)
{
    if (s_2048_over || dir < 0 || dir > 3) return false;
    State2048 prev{};
    memcpy(prev.grid, s_2048, sizeof(s_2048));
    prev.score = s_2048_score;
    prev.scores[0] = s_2048_scores[0];
    prev.scores[1] = s_2048_scores[1];
    prev.turn = s_turn;

    bool moved = false;
    int gained = 0;
    for (int i = 0; i < 4; ++i) {
        int line[4] = {};
        for (int j = 0; j < 4; ++j) {
            if (dir == 0) line[j] = s_2048[i][j];
            else if (dir == 1) line[j] = s_2048[i][3 - j];
            else if (dir == 2) line[j] = s_2048[j][i];
            else line[j] = s_2048[3 - j][i];
        }
        int out[4] = {}, k = 0;
        for (int j = 0; j < 4; ++j) if (line[j] != 0) out[k++] = line[j];
        for (int j = 0; j < 3; ++j) {
            if (out[j] != 0 && out[j] == out[j + 1]) {
                out[j] *= 2;
                gained += out[j];
                if (out[j] >= 512 && !(s_2048_bonus_mask & 1u) && s_mode == PlayMode::VsAi) {
                    s_2048_bonus_mask |= 1u;
                    ++s_undo_left[0];
                    set_game_toast("合成 512！獎勵悔棋 +1 次");
                }
                if (out[j] >= 1024 && !(s_2048_bonus_mask & 2u) && s_mode == PlayMode::VsAi) {
                    s_2048_bonus_mask |= 2u;
                    ++s_undo_left[0];
                    set_game_toast("合成 1024！獎勵悔棋 +1 次");
                }
                if (out[j] >= 2048) s_2048_won = true;
                out[j + 1] = 0;
                ++j;
            }
        }
        int fin[4] = {}, f = 0;
        for (int j = 0; j < 4; ++j) if (out[j] != 0) fin[f++] = out[j];
        for (int j = 0; j < 4; ++j) {
            int *cell = nullptr;
            if (dir == 0) cell = &s_2048[i][j];
            else if (dir == 1) cell = &s_2048[i][3 - j];
            else if (dir == 2) cell = &s_2048[j][i];
            else cell = &s_2048[3 - j][i];
            if (*cell != fin[j]) moved = true;
            *cell = fin[j];
        }
    }
    if (!moved) return false;
    s_2048_score += gained;
    if (player >= 1 && player <= 2) s_2048_scores[player - 1] += gained;
    State2048 *hist = ensure_2048_hist();
    if (hist) {
        if (s_2048_hist_len < 16) {
            hist[s_2048_hist_len++] = prev;
        } else {
            memmove(&hist[0], &hist[1], sizeof(State2048) * 15);
            hist[15] = prev;
        }
    }
    if (s_2048_score > s_2048_best) { s_2048_best = s_2048_score; games_save_i32("best_2048", s_2048_best); }
    spawn_2048();
    if (!can_move_2048()) s_2048_over = true;
    if (s_mode != PlayMode::VsAi && !s_2048_over) s_turn = (player == 1) ? 2 : 1;
    return true;
}

static bool undo_2048(void)
{
    State2048 *hist = ensure_2048_hist();
    if (!hist || s_2048_hist_len <= 0) return false;
    --s_2048_hist_len;
    memcpy(s_2048, hist[s_2048_hist_len].grid, sizeof(s_2048));
    s_2048_score = hist[s_2048_hist_len].score;
    s_2048_scores[0] = hist[s_2048_hist_len].scores[0];
    s_2048_scores[1] = hist[s_2048_hist_len].scores[1];
    s_turn = hist[s_2048_hist_len].turn ? hist[s_2048_hist_len].turn : 1;
    s_2048_over = false;
    return true;
}

static bool can_request_undo(uint8_t player_1based)
{
    int idx = (player_1based == 2) ? 1 : 0;
    if (s_undo_left[idx] <= 0) return false;
    if (s_view == GameView::ConnectFour || s_view == GameView::Gomoku) return s_hist_len > 0;
    if (s_view == GameView::Game2048) return s_2048_hist_len > 0;
    return false;
}

static bool execute_undo_step(uint8_t player_1based)
{
    int idx = (player_1based == 2) ? 1 : 0;
    if (s_undo_left[idx] <= 0) return false;
    bool ok = false;
    if (s_view == GameView::ConnectFour || s_view == GameView::Gomoku) ok = undo_board_move(s_mode != PlayMode::VsAi);
    else if (s_view == GameView::Game2048) ok = undo_2048();
    if (ok) --s_undo_left[idx];
    return ok;
}

/* --- Game Logic: Minesweeper 9x9 (Solo + 2P Turn-Based + ESP-NOW) --- */
static void reset_ms(uint32_t seed_override = 0)
{
    memset(s_ms_mine, 0, sizeof(s_ms_mine));
    memset(s_ms_state, 0, sizeof(s_ms_state));
    memset(s_ms_adj, 0, sizeof(s_ms_adj));
    s_ms_placed = false;
    s_ms_flag_mode = false;
    s_ms_result = 0;
    s_ms_loser = 0;
    s_ms_scores[0] = 0;
    s_ms_scores[1] = 0;
    s_turn = 1;
    s_ms_boom_x = -1;
    s_ms_boom_y = -1;
    s_ms_seed = seed_override ? seed_override : (esp_random() | 1u);
}

static void place_ms_mines(int safe_r, int safe_c)
{
    uint32_t rng = s_ms_seed;
    int placed = 0;
    while (placed < kMsMines) {
        int r = (int)(next_rng(rng) % kMsN);
        int c = (int)(next_rng(rng) % kMsN);
        if (s_ms_mine[r][c]) continue;
        if (abs(r - safe_r) <= 1 && abs(c - safe_c) <= 1) continue;
        s_ms_mine[r][c] = 1;
        ++placed;
    }
    for (int r = 0; r < kMsN; ++r) {
        for (int c = 0; c < kMsN; ++c) {
            if (s_ms_mine[r][c]) continue;
            uint8_t cnt = 0;
            for (int dr = -1; dr <= 1; ++dr) {
                for (int dc = -1; dc <= 1; ++dc) {
                    int nr = r + dr, nc = c + dc;
                    if (nr >= 0 && nr < kMsN && nc >= 0 && nc < kMsN && s_ms_mine[nr][nc]) ++cnt;
                }
            }
            s_ms_adj[r][c] = cnt;
        }
    }
    s_ms_placed = true;
}

static bool reveal_ms_cell(int r0, int c0, uint8_t player)
{
    if (s_ms_result != 0 || r0 < 0 || r0 >= kMsN || c0 < 0 || c0 >= kMsN) return false;
    if (s_ms_state[r0][c0] != 0) return false;
    if (!s_ms_placed) place_ms_mines(r0, c0);
    if (s_ms_mine[r0][c0]) {
        s_ms_state[r0][c0] = 1;
        s_ms_loser = player;
        s_ms_result = (s_mode == PlayMode::VsAi) ? 3 : ((player == 1) ? 2 : 1);
        s_ms_boom_x = (int8_t)c0;
        s_ms_boom_y = (int8_t)r0;
        for (int r = 0; r < kMsN; ++r)
            for (int c = 0; c < kMsN; ++c)
                if (s_ms_mine[r][c]) s_ms_state[r][c] = 1;
        return true;
    }
    uint8_t qr[81], qc[81];
    int head = 0, tail = 0;
    s_ms_state[r0][c0] = 1;
    if (player >= 1 && player <= 2) ++s_ms_scores[player - 1];
    qr[tail] = (uint8_t)r0;
    qc[tail] = (uint8_t)c0;
    ++tail;
    while (head < tail) {
        int r = qr[head], c = qc[head];
        ++head;
        if (s_ms_adj[r][c] != 0) continue;
        for (int dr = -1; dr <= 1; ++dr) {
            for (int dc = -1; dc <= 1; ++dc) {
                int nr = r + dr, nc = c + dc;
                if (nr >= 0 && nr < kMsN && nc >= 0 && nc < kMsN &&
                    s_ms_state[nr][nc] == 0 && !s_ms_mine[nr][nc]) {
                    s_ms_state[nr][nc] = 1;
                    if (player >= 1 && player <= 2) ++s_ms_scores[player - 1];
                    qr[tail] = (uint8_t)nr;
                    qc[tail] = (uint8_t)nc;
                    ++tail;
                }
            }
        }
    }
    int hidden_safe = 0;
    for (int r = 0; r < kMsN; ++r)
        for (int c = 0; c < kMsN; ++c)
            if (!s_ms_mine[r][c] && s_ms_state[r][c] != 1) ++hidden_safe;
    if (hidden_safe == 0) {
        if (s_mode == PlayMode::VsAi) s_ms_result = 1;
        else if (s_ms_scores[0] > s_ms_scores[1]) s_ms_result = 1;
        else if (s_ms_scores[1] > s_ms_scores[0]) s_ms_result = 2;
        else s_ms_result = 3;
    } else if (s_mode != PlayMode::VsAi) {
        s_turn = (player == 1) ? 2 : 1;
    }
    return true;
}

static bool tap_ms_cell(int r, int c, uint8_t player, bool force_flag)
{
    if (s_ms_result != 0 || r < 0 || r >= kMsN || c < 0 || c >= kMsN) return false;
    if (s_ms_state[r][c] == 1 && s_ms_adj[r][c] > 0) {
        int flags = 0;
        for (int dr = -1; dr <= 1; ++dr) {
            for (int dc = -1; dc <= 1; ++dc) {
                int nr = r + dr, nc = c + dc;
                if (nr >= 0 && nr < kMsN && nc >= 0 && nc < kMsN && s_ms_state[nr][nc] == 2) ++flags;
            }
        }
        if (flags == s_ms_adj[r][c]) {
            bool any = false;
            uint8_t orig_turn = s_turn;
            for (int dr = -1; dr <= 1; ++dr) {
                for (int dc = -1; dc <= 1; ++dc) {
                    int nr = r + dr, nc = c + dc;
                    if (nr >= 0 && nr < kMsN && nc >= 0 && nc < kMsN && s_ms_state[nr][nc] == 0) {
                        if (reveal_ms_cell(nr, nc, player)) any = true;
                        if (s_ms_result != 0) break;
                    }
                }
                if (s_ms_result != 0) break;
            }
            if (any && s_ms_result == 0 && s_mode != PlayMode::VsAi) {
                s_turn = (orig_turn == 1) ? 2 : 1;
            }
            return any;
        }
        return false;
    }
    if (force_flag) {
        if (s_ms_state[r][c] == 0) s_ms_state[r][c] = 2;
        else if (s_ms_state[r][c] == 2) s_ms_state[r][c] = 0;
        return false; /* Flagging doesn't consume turn or send move */
    }
    return reveal_ms_cell(r, c, player);
}

/* --- Game Logic: Battleship 8x8 (VsAi + Local2P + ESP-NOW) --- */
static void place_bs_fleet(uint8_t grid[8][8])
{
    memset(grid, 0, 64);
    for (int id = 0; id < kBsShipCount; ++id) {
        int len = kBsShipLens[id];
        for (int attempt = 0; attempt < 200; ++attempt) {
            bool horiz = (esp_random() & 1) != 0;
            int r = (int)(esp_random() % (horiz ? kBsN : (kBsN - len + 1)));
            int c = (int)(esp_random() % (horiz ? (kBsN - len + 1) : kBsN));
            bool ok = true;
            for (int k = 0; k < len; ++k) {
                int rr = r + (horiz ? 0 : k), cc = c + (horiz ? k : 0);
                if (grid[rr][cc] != 0) { ok = false; break; }
            }
            if (ok) {
                for (int k = 0; k < len; ++k) {
                    int rr = r + (horiz ? 0 : k), cc = c + (horiz ? k : 0);
                    grid[rr][cc] = (uint8_t)(id + 1);
                }
                break;
            }
        }
    }
}

static bool bs_ship_sunk(const uint8_t ship[8][8], const uint8_t shot[8][8], uint8_t id)
{
    if (id == 0) return false;
    for (int r = 0; r < kBsN; ++r)
        for (int c = 0; c < kBsN; ++c)
            if (ship[r][c] == id && shot[r][c] != 2) return false;
    return true;
}

static void reset_bs(void)
{
    place_bs_fleet(s_bs_ship[0]);
    if (s_mode == PlayMode::VsAi || s_mode == PlayMode::Local2P) {
        place_bs_fleet(s_bs_ship[1]);
    } else {
        memset(s_bs_ship[1], 0, 64);
    }
    memset(s_bs_shot, 0, sizeof(s_bs_shot));
    s_bs_hits[0] = 0;
    s_bs_hits[1] = 0;
    s_bs_moves[0] = 0;
    s_bs_moves[1] = 0;
    s_bs_e_sunk_remote = 0;
    s_bs_winner = 0;
    s_turn = 1;
    s_bs_last_x[0] = s_bs_last_x[1] = -1;
    s_bs_last_y[0] = s_bs_last_y[1] = -1;
    s_bs_handoff = false;
    s_bs_wait_pass = false;
    s_bs_wait_ack = false;
}

static void ai_bs_fire(void)
{
    if (s_bs_winner != 0) return;
    int tr = -1, tc = -1;
    static constexpr int dr[4] = {-1, 1, 0, 0};
    static constexpr int dc[4] = {0, 0, -1, 1};
    for (int r = 0; r < kBsN && tr < 0; ++r) {
        for (int c = 0; c < kBsN && tr < 0; ++c) {
            if (s_bs_shot[0][r][c] == 2 && !bs_ship_sunk(s_bs_ship[0], s_bs_shot[0], s_bs_ship[0][r][c])) {
                for (int d = 0; d < 4; ++d) {
                    int nr = r + dr[d], nc = c + dc[d];
                    if (nr >= 0 && nr < kBsN && nc >= 0 && nc < kBsN && s_bs_shot[0][nr][nc] == 0) {
                        tr = nr; tc = nc; break;
                    }
                }
            }
        }
    }
    if (tr < 0) {
        int cand_r[64], cand_c[64], n = 0;
        for (int r = 0; r < kBsN; ++r)
            for (int c = 0; c < kBsN; ++c)
                if (s_bs_shot[0][r][c] == 0 && ((r + c) & 1) == 0) { cand_r[n] = r; cand_c[n] = c; ++n; }
        if (n == 0) {
            for (int r = 0; r < kBsN; ++r)
                for (int c = 0; c < kBsN; ++c)
                    if (s_bs_shot[0][r][c] == 0) { cand_r[n] = r; cand_c[n] = c; ++n; }
        }
        if (n > 0) {
            int idx = (int)(esp_random() % (uint32_t)n);
            tr = cand_r[idx]; tc = cand_c[idx];
        }
    }
    if (tr >= 0 && tr < kBsN && tc >= 0 && tc < kBsN) {
        s_bs_last_x[1] = (int8_t)tc;
        s_bs_last_y[1] = (int8_t)tr;
        if (s_bs_ship[0][tr][tc] != 0) {
            s_bs_shot[0][tr][tc] = 2;
            ++s_bs_hits[1];
            if (s_bs_hits[1] >= kBsTotalCells) s_bs_winner = 2;
        } else {
            s_bs_shot[0][tr][tc] = 1;
        }
    }
}

/* --- Game Logic: Memory Match 4x4 (Solo + 2P Turn-Based + ESP-NOW) --- */
static bool valid_mem_deck(const uint8_t *deck)
{
    if (!deck) return false;
    uint8_t cnt[8] = {};
    for (int i = 0; i < 16; ++i) {
        if (deck[i] >= 8) return false;
        ++cnt[deck[i]];
    }
    for (int v = 0; v < 8; ++v) {
        if (cnt[v] != 2) return false;
    }
    return true;
}

static void reset_mem(const uint8_t *deck_override = nullptr)
{
    if (valid_mem_deck(deck_override)) {
        memcpy(s_mem_val, deck_override, 16);
    } else {
        for (int i = 0; i < 16; ++i) s_mem_val[i] = (uint8_t)(i / 2);
        for (int i = 15; i > 0; --i) {
            int j = (int)(esp_random() % (uint32_t)(i + 1));
            uint8_t tmp = s_mem_val[i];
            s_mem_val[i] = s_mem_val[j];
            s_mem_val[j] = tmp;
        }
    }
    memset(s_mem_state, 0, sizeof(s_mem_state));
    s_mem_p1 = -1;
    s_mem_p2 = -1;
    s_mem_mismatch = false;
    s_mem_moves = 0;
    s_mem_pairs = 0;
    s_mem_scores[0] = 0;
    s_mem_scores[1] = 0;
    s_turn = 1;
}

static bool tap_mem_card(int idx, uint8_t player)
{
    if (idx < 0 || idx >= 16 || s_mem_pairs >= 8) return false;
    if (s_mem_mismatch) {
        if (s_mem_p1 >= 0) s_mem_state[s_mem_p1] = 0;
        if (s_mem_p2 >= 0) s_mem_state[s_mem_p2] = 0;
        s_mem_p1 = -1;
        s_mem_p2 = -1;
        s_mem_mismatch = false;
    }
    if (s_mem_state[idx] != 0) return false;
    s_mem_state[idx] = 1;
    if (s_mem_p1 < 0) {
        s_mem_p1 = (int8_t)idx;
    } else {
        s_mem_p2 = (int8_t)idx;
        ++s_mem_moves;
        if (s_mem_val[s_mem_p1] == s_mem_val[s_mem_p2]) {
            s_mem_state[s_mem_p1] = 2;
            s_mem_state[s_mem_p2] = 2;
            s_mem_p1 = -1;
            s_mem_p2 = -1;
            ++s_mem_pairs;
            if (player >= 1 && player <= 2) ++s_mem_scores[player - 1];
            if (s_mem_pairs >= 8 && s_mode == PlayMode::VsAi && (s_mem_best_moves == 0 || s_mem_moves < s_mem_best_moves)) { s_mem_best_moves = s_mem_moves; games_save_i32("best_mem", s_mem_best_moves); }
            /* Match keeps turn! */
        } else {
            s_mem_mismatch = true;
            if (s_mode != PlayMode::VsAi) s_turn = (player == 1) ? 2 : 1;
        }
    }
    return true;
}

static void init_current_game(bool broadcast_nearby)
{
    s_menu_open = false;
    s_menu_confirm_reset = false;
    s_menu_confirm_mode = false;
    s_preview_x = -1;
    s_preview_y = -1;
    s_undo_wait_ack = false;
    s_undo_prompt_open = false;
    s_pending_move_active = false;
    s_game_toast[0] = '\0';
    switch (s_view) {
        case GameView::ConnectFour:
        case GameView::Gomoku:
            reset_board();
            if (broadcast_nearby && (s_mode == PlayMode::NearbyHost || s_mode == PlayMode::NearbyJoin)) {
                espnow_send(4);
            }
            break;
        case GameView::Game2048:
            reset_2048();
            if (broadcast_nearby && s_mode == PlayMode::NearbyHost && s_peer_connected) {
                espnow_send(4, 0, 0, s_2048_rng);
            }
            break;
        case GameView::Minesweeper:
            reset_ms();
            if (broadcast_nearby && s_mode == PlayMode::NearbyHost && s_peer_connected) {
                espnow_send(4, 0, 0, s_ms_seed);
            }
            break;
        case GameView::Battleship:
            reset_bs();
            if (broadcast_nearby && (s_mode == PlayMode::NearbyHost || s_mode == PlayMode::NearbyJoin)) {
                espnow_send(4);
            }
            break;
        case GameView::Memory:
            reset_mem();
            if (broadcast_nearby && s_mode == PlayMode::NearbyHost && s_peer_connected) {
                espnow_send(6, 0, 0, 0, s_mem_val);
            }
            break;
        default: break;
    }
}

void games_open(void)
{
    games_load_scores();
    s_open = true;
    s_view = GameView::Hub;
    s_notice[0] = '\0';
    navigation_changed();
    note_refresh(true);
}

void games_close(void)
{
    if (!s_open) return;
    espnow_stop();
    s_open = false;
    s_view = GameView::Hub;
    navigation_changed();
    note_refresh(true);
}

bool games_is_open(void) { return s_open; }

/* --- Drawing Helpers --- */

static void draw_mem_symbol(freeink::ui::DisplayTarget *t, int cx, int cy, int sz, uint8_t val)
{
    const Paint black = Paint::solid(Color::Black);
    const Paint white = Paint::solid(Color::White);
    int r = sz / 2;
    switch (val % 8) {
        case 0:
            t->fill(Rect{(int16_t)(cx - r), (int16_t)(cy - r), (int16_t)(r * 2), (int16_t)(r * 2)}, black, (uint8_t)r);
            break;
        case 1:
            t->stroke(Rect{(int16_t)(cx - r), (int16_t)(cy - r), (int16_t)(r * 2), (int16_t)(r * 2)}, black, 3, (uint8_t)r);
            t->fill(Rect{(int16_t)(cx - 5), (int16_t)(cy - 5), 10, 10}, black, 5);
            break;
        case 2:
            t->fill(Rect{(int16_t)(cx - r + 2), (int16_t)(cy - r + 2), (int16_t)(r * 2 - 4), (int16_t)(r * 2 - 4)}, black);
            break;
        case 3:
            t->stroke(Rect{(int16_t)(cx - r), (int16_t)(cy - r), (int16_t)(r * 2), (int16_t)(r * 2)}, black, 3);
            t->stroke(Rect{(int16_t)(cx - r + 7), (int16_t)(cy - r + 7), (int16_t)(r * 2 - 14), (int16_t)(r * 2 - 14)}, black, 2);
            break;
        case 4:
            t->fill(Rect{(int16_t)(cx - 4), (int16_t)(cy - r), 8, (int16_t)(r * 2)}, black);
            t->fill(Rect{(int16_t)(cx - r), (int16_t)(cy - 4), (int16_t)(r * 2), 8}, black);
            break;
        case 5:
            t->fill(Rect{(int16_t)(cx - r), (int16_t)(cy - r + 2), (int16_t)(r * 2), 5}, black);
            t->fill(Rect{(int16_t)(cx - r), (int16_t)(cy - 2), (int16_t)(r * 2), 5}, black);
            t->fill(Rect{(int16_t)(cx - r), (int16_t)(cy + r - 7), (int16_t)(r * 2), 5}, black);
            break;
        case 6:
            t->fill(Rect{(int16_t)(cx - r + 1), (int16_t)(cy - r + 1), (int16_t)(r - 1), (int16_t)(r - 1)}, black);
            t->fill(Rect{(int16_t)cx, (int16_t)cy, (int16_t)(r - 1), (int16_t)(r - 1)}, black);
            t->stroke(Rect{(int16_t)(cx - r + 1), (int16_t)(cy - r + 1), (int16_t)(r * 2 - 2), (int16_t)(r * 2 - 2)}, black, 2);
            break;
        case 7:
            t->fill(Rect{(int16_t)(cx - r), (int16_t)(cy - r), (int16_t)(r * 2), (int16_t)(r * 2)}, black, 4);
            t->fill(Rect{(int16_t)(cx - 5), (int16_t)(cy - 5), 10, 10}, white, 5);
            break;
    }
}

struct HubLayout {
    int hdr_h;
    int mode_y;
    int mode_h;
    int cols;
    int rows;
    int pad_x;
    int gap_x;
    int gap_y;
    int grid_y0;
    int cw;
    int ch;
    int footer_y;
};

static HubLayout compute_hub_layout(int W, int H)
{
    if (W < 64) W = 64;
    if (H < 120) H = 120;
    const bool landscape = (W > H);
    HubLayout lay{};
    lay.hdr_h = landscape ? 40 : 48;
    lay.mode_y = lay.hdr_h + 6;
    lay.mode_h = 42;
    lay.cols = landscape ? 3 : 2;
    lay.rows = 6 / lay.cols;
    lay.pad_x = landscape ? 18 : 14;
    lay.gap_x = landscape ? 14 : 10;
    lay.gap_y = landscape ? 14 : 12;
    lay.grid_y0 = lay.mode_y + lay.mode_h + 12;
    const int footer_h = landscape ? 48 : 56;
    const int raw_cw = (W - lay.pad_x * 2 - lay.gap_x * (lay.cols - 1)) / lay.cols;
    lay.cw = std::max(1, raw_cw);
    const int avail_h = H - lay.grid_y0 - footer_h - lay.gap_y * (lay.rows - 1);
    const int max_ch = landscape ? 158 : 168;
    const int min_ch = landscape ? 84 : 96;
    const int raw_ch = (avail_h > 0) ? (avail_h / lay.rows) : min_ch;
    lay.ch = std::max(1, std::min(max_ch, std::max(min_ch, raw_ch)));
    const int grid_bottom = lay.grid_y0 + lay.rows * lay.ch + (lay.rows - 1) * lay.gap_y;
    lay.footer_y = std::max(grid_bottom + 8, H - footer_h);
    return lay;
}

static Rect hub_card_rect(const HubLayout &lay, int idx)
{
    const int r = idx / lay.cols;
    const int c = idx % lay.cols;
    return Rect{
        (int16_t)(lay.pad_x + c * (lay.cw + lay.gap_x)),
        (int16_t)(lay.grid_y0 + r * (lay.ch + lay.gap_y)),
        (int16_t)lay.cw,
        (int16_t)lay.ch
    };
}

void games_screen(Screen &screen)
{
    (void)screen;
    freeink::ui::DisplayTarget *t = target();
    if (!t) return;

    const Paint black = Paint::solid(Color::Black);
    const Paint white = Paint::solid(Color::White);
    const int hdr_h = (g_w > g_h) ? 40 : 48;
    const int lh20 = line_height(FONT_M20);
    const int lh28 = line_height(FONT_M28);

    t->fill(Rect{0, 0, (int16_t)g_w, (int16_t)g_h}, white);
    if (s_switching_ota2) {
        const int cw = g_w - 80, ch = 132;
        const int cx = 40, cy = (g_h - ch) / 2;
        t->stroke(Rect{(int16_t)cx, (int16_t)cy, (int16_t)cw, (int16_t)ch}, black, 2, 12);
        draw_text_centered(g_w / 2, cy + 32, FONT_M20, "正在切換系統...", Color::Black);
        draw_text_centered(g_w / 2, cy + 76, FONT_M16, "Taurus CrossPlay (ota_1)", Color::Black);
        s_switch_drawn = true;
        return;
    }
    t->fill(Rect{0, (int16_t)(hdr_h - 1), (int16_t)g_w, 1}, black);
    toolbox_kbd::draw_vec_back(t, 16, hdr_h / 2, Color::Black);
    if (s_view != GameView::Hub) draw_text(50, (hdr_h - lh20) / 2, FONT_M20, "選單", Color::Black);

    if (s_view == GameView::Hub) {
        draw_text_centered(g_w / 2, (hdr_h - lh20) / 2, FONT_M20, "益智遊戲中心", Color::Black);
        {
            muse_power_t pw = muse_state_power();
            if (pw.battery_pct >= 0) {
                char pbuf[24];
                if (!pw.usb && pw.battery_pct <= 15) snprintf(pbuf, sizeof(pbuf), "低電 %d%%", pw.battery_pct);
                else snprintf(pbuf, sizeof(pbuf), "%s%d%%", pw.charging ? "+" : "", pw.battery_pct);
                int pw_w = text_width(FONT_M16, pbuf);
                draw_text(g_w - pw_w - 14, (hdr_h - line_height(FONT_M16)) / 2, FONT_M16, pbuf, Color::Black);
            }
        }

        const HubLayout hub = compute_hub_layout(g_w, g_h);
        const int my = hub.mode_y;
        const int mh = hub.mode_h;
        const int mw = g_w / 4;
        for (int i = 0; i < 4; ++i) {
            Rect mr{(int16_t)(i * mw), (int16_t)my, (int16_t)mw, (int16_t)mh};
            bool sel = ((int)s_mode == i);
            if (sel) t->fill(mr, black);
            draw_text_centered(mr.x + mr.width / 2, mr.y + (mh - lh20) / 2, FONT_M20,
                               mode_label((PlayMode)i), sel ? Color::White : Color::Black);
            if (i > 0) t->fill(Rect{mr.x, (int16_t)(my + 8), 1, (int16_t)(mh - 16)}, black);
        }
        t->fill(Rect{0, (int16_t)(my + mh), (int16_t)g_w, 1}, black);

        struct HubItem { const char *title; const char *sub; };
        static constexpr HubItem items[6] = {
            {"1. 四子棋", "7x6 單雙人 / 雙機連線"},
            {"2. 五子棋 9x9", "線上落子 / 雙機連線"},
            {"3. 2048", "單人 / 雙人共盤雙機"},
            {"4. 踩地雷", "9x9 單雙人排雷對決"},
            {"5. 海戰", "8x8 單雙人雙機艦戰"},
            {"6. 記憶翻牌", "4x4 單雙人配對對決"},
        };

        const int title_y_off = (hub.ch >= 120) ? 20 : 14;
        const int sub_y_off = (hub.ch >= 120) ? 64 : 46;
        const int sub_max_lines = (hub.ch >= 120) ? 2 : 1;
        for (int i = 0; i < 6; ++i) {
            Rect card = hub_card_rect(hub, i);
            t->stroke(card, black, 2, 10);
            draw_text(card.x + 14, card.y + title_y_off, FONT_M20, items[i].title, Color::Black);
            if (hub.ch >= 120 && card.width > 28) {
                t->fill(Rect{(int16_t)(card.x + 14), (int16_t)(card.y + title_y_off + lh20 + 10),
                             (int16_t)(card.width - 28), 1}, black);
            }
            if (card.width > 28) {
                draw_wrapped(card.x + 14, card.y + sub_y_off, card.width - 28,
                             FONT_M20, items[i].sub, sub_max_lines, 6, false, Color::Black);
            }
        }

        if (s_notice[0]) {
            draw_wrapped(16, hub.footer_y, g_w - 32, FONT_M20, s_notice, 2, 4, false, Color::Black);
        } else {
            if (g_w < 600) {
                draw_wrapped(16, hub.footer_y + 4, g_w - 32, FONT_M16,
                             "全部 6 款均支援上方「單人 / 雙人 / 開房 / 加入」", 2, 2, false, Color::Black);
            } else {
                draw_text_centered(g_w / 2, hub.footer_y + 10, FONT_M20,
                                   "全部 6 款均支援上方「單人 / 雙人 / 開房 / 加入」", Color::Black);
            }
        }
        return;
    }

    /* --- Active Native Game Header (Top Bar + '...' Overflow Menu, No Bottom Toolbar) --- */
    const char *gtitle = "";
    char right_info[32] = "";
    switch (s_view) {
        case GameView::ConnectFour:
            gtitle = "四子棋";
            snprintf(right_info, sizeof(right_info), "第 %d 手", s_hist_len);
            break;
        case GameView::Gomoku:
            gtitle = "五子棋 9x9";
            snprintf(right_info, sizeof(right_info), "第 %d 手", s_hist_len);
            break;
        case GameView::Game2048:
            gtitle = "2048";
            if (s_mode == PlayMode::VsAi) snprintf(right_info, sizeof(right_info), "%d 分", s_2048_score);
            else snprintf(right_info, sizeof(right_info), "%d:%d", s_2048_scores[0], s_2048_scores[1]);
            break;
        case GameView::Minesweeper: {
            gtitle = "踩地雷";
            if (s_mode == PlayMode::VsAi) {
                int flags = 0;
                for (int r = 0; r < kMsN; ++r)
                    for (int c = 0; c < kMsN; ++c)
                        if (s_ms_state[r][c] == 2) ++flags;
                snprintf(right_info, sizeof(right_info), "雷 %d", kMsMines - flags);
            } else {
                snprintf(right_info, sizeof(right_info), "%d:%d", s_ms_scores[0], s_ms_scores[1]);
            }
            break;
        }
        case GameView::Battleship: {
            gtitle = "海戰 8x8";
            int me_idx = (s_mode == PlayMode::Local2P) ? (s_turn - 1) : 0;
            snprintf(right_info, sizeof(right_info), "%d/%d", s_bs_hits[me_idx], kBsTotalCells);
            break;
        }
        case GameView::Memory:
            gtitle = "記憶翻牌";
            if (s_mode == PlayMode::VsAi) snprintf(right_info, sizeof(right_info), "%d/8 對", s_mem_pairs);
            else snprintf(right_info, sizeof(right_info), "%d:%d", s_mem_scores[0], s_mem_scores[1]);
            break;
        default: break;
    }
    draw_text_centered(g_w / 2, (hdr_h - lh20) / 2, FONT_M20, gtitle, Color::Black);
    draw_text(g_w - 156, (hdr_h - lh20) / 2, FONT_M20, right_info, Color::Black);

    /* Top-right '...' overflow menu button */
    Rect menu_btn{(int16_t)(g_w - 56), 4, 48, (int16_t)(hdr_h - 8)};
    if (s_menu_open) {
        t->fill(menu_btn, black, 6);
        for (int i = -1; i <= 1; ++i)
            t->fill(Rect{(int16_t)(menu_btn.x + menu_btn.width / 2 + i * 10 - 2),
                         (int16_t)(menu_btn.y + menu_btn.height / 2 - 2), 5, 5}, white, 2);
    } else {
        t->stroke(menu_btn, black, 2, 6);
        for (int i = -1; i <= 1; ++i)
            t->fill(Rect{(int16_t)(menu_btn.x + menu_btn.width / 2 + i * 10 - 2),
                         (int16_t)(menu_btn.y + menu_btn.height / 2 - 2), 5, 5}, black, 2);
    }

    const int status_y = hdr_h + 6;
    const int top_y = hdr_h + 36;
    const int avail_w = g_w - 28;
    const int avail_h = g_h - top_y - 12; /* Full bottom space freed! (+64px) */

    const int64_t now_us = esp_timer_get_time();
    const bool has_toast = s_game_toast[0] && (now_us < s_toast_until_us);
    const bool is_nearby = (s_mode == PlayMode::NearbyHost || s_mode == PlayMode::NearbyJoin);

    auto draw_status_or_toast = [&](const char *normal_status) {
        if (has_toast) {
            draw_text_centered(g_w / 2, status_y, FONT_M20, s_game_toast, Color::Black);
        } else {
            draw_text_centered(g_w / 2, status_y, FONT_M20, normal_status, Color::Black);
        }
    };

    if (s_view == GameView::ConnectFour) {
        char status[96] = {};
        if (s_winner == 1) snprintf(status, sizeof(status), "黑棋獲勝！可從右上 ••• 開新局或悔棋");
        else if (s_winner == 2) snprintf(status, sizeof(status), "%s獲勝！可從右上 ••• 開新局", s_mode == PlayMode::VsAi ? "電腦" : "白棋");
        else if (s_winner == 3) snprintf(status, sizeof(status), "平手！點右上 ••• 開新局");
        else if (s_undo_wait_ack) snprintf(status, sizeof(status), "等待對手同意悔棋...");
        else if (s_preview_x >= 0) snprintf(status, sizeof(status), "已預選第 %d 行，再點一次確認落子", s_preview_x + 1);
        else snprintf(status, sizeof(status), "%s | 輪到：%s（點兩次確認落子）", mode_label(s_mode),
                      s_turn == 1 ? "黑棋" : (s_mode == PlayMode::VsAi ? "電腦" : "白棋"));
        draw_status_or_toast(status);

        const int arrow_h = 26;
        int cell = avail_w / kC4Cols;
        if (cell * kC4Rows > (avail_h - arrow_h)) cell = (avail_h - arrow_h) / kC4Rows;
        int bw = cell * kC4Cols, bh = cell * kC4Rows;
        int bx = (g_w - bw) / 2, by = top_y + arrow_h + ((avail_h - arrow_h) - bh) / 2;

        int preview_row = -1;
        if (s_preview_x >= 0 && s_preview_x < kC4Cols) {
            for (int r = kC4Rows - 1; r >= 0; --r) {
                if (s_board[r][s_preview_x] == 0) { preview_row = r; break; }
            }
        }

        for (int c = 0; c < kC4Cols; ++c) {
            if (s_board[0][c] == 0 && s_winner == 0) {
                int ax = bx + c * cell + cell / 2;
                int ay = by - 20;
                if (c == s_preview_x) {
                    t->fill(Rect{(int16_t)(ax - 10), (int16_t)(ay - 2), 20, 4}, black);
                    t->fill(Rect{(int16_t)(ax - 7), (int16_t)(ay + 2), 14, 4}, black);
                    t->fill(Rect{(int16_t)(ax - 4), (int16_t)(ay + 6), 8, 4}, black);
                } else {
                    t->fill(Rect{(int16_t)(ax - 6), (int16_t)ay, 12, 3}, black);
                    t->fill(Rect{(int16_t)(ax - 4), (int16_t)(ay + 3), 8, 3}, black);
                    t->fill(Rect{(int16_t)(ax - 2), (int16_t)(ay + 6), 4, 3}, black);
                }
            }
        }
        t->stroke(Rect{(int16_t)bx, (int16_t)by, (int16_t)bw, (int16_t)bh}, black, 2);
        for (int r = 0; r < kC4Rows; ++r) {
            for (int c = 0; c < kC4Cols; ++c) {
                int cx = bx + c * cell, cy = by + r * cell;
                t->stroke(Rect{(int16_t)cx, (int16_t)cy, (int16_t)cell, (int16_t)cell}, black, 1);
                int pad = cell / 6;
                Rect disc{(int16_t)(cx + pad), (int16_t)(cy + pad), (int16_t)(cell - pad * 2), (int16_t)(cell - pad * 2)};
                if (s_board[r][c] == 1) {
                    t->fill(disc, black, (uint8_t)(disc.width / 2));
                } else if (s_board[r][c] == 2) {
                    t->fill(disc, white, (uint8_t)(disc.width / 2));
                    t->stroke(disc, black, 3, (uint8_t)(disc.width / 2));
                } else if (c == s_preview_x && r == preview_row) {
                    t->stroke(disc, black, 2, (uint8_t)(disc.width / 2));
                    t->fill(Rect{(int16_t)(cx + cell / 2 - 4), (int16_t)(cy + cell / 2 - 4), 8, 8}, black, 4);
                }
                if (is_win_cell(c, r)) {
                    t->fill(Rect{(int16_t)(cx + cell / 2 - 5), (int16_t)(cy + cell / 2 - 5), 10, 10},
                            s_board[r][c] == 1 ? white : black, 5);
                } else if (c == s_last_x && r == s_last_y) {
                    t->fill(Rect{(int16_t)(cx + cell / 2 - 4), (int16_t)(cy + cell / 2 - 4), 8, 8},
                            s_board[r][c] == 1 ? white : black, 4);
                }
            }
        }
    } else if (s_view == GameView::Gomoku) {
        char status[96] = {};
        if (s_winner == 1) snprintf(status, sizeof(status), "黑棋五連獲勝！");
        else if (s_winner == 2) snprintf(status, sizeof(status), "%s五連獲勝！", s_mode == PlayMode::VsAi ? "電腦" : "白棋");
        else if (s_winner == 3) snprintf(status, sizeof(status), "平手！點右上 ••• 開新局");
        else if (s_undo_wait_ack) snprintf(status, sizeof(status), "等待對手同意悔棋...");
        else if (s_preview_x >= 0) snprintf(status, sizeof(status), "已預選 (%d,%d)，再點一次確認落子", s_preview_x + 1, s_preview_y + 1);
        else snprintf(status, sizeof(status), "%s | 輪到：%s（預選準心，再點落子）", mode_label(s_mode),
                      s_turn == 1 ? "黑棋" : (s_mode == PlayMode::VsAi ? "電腦" : "白棋"));
        draw_status_or_toast(status);

        int step = std::min(avail_w, avail_h) / kGmSize;
        int span = step * (kGmSize - 1);
        int gx0 = (g_w - span) / 2;
        int gy0 = top_y + (avail_h - span) / 2;

        for (int i = 0; i < kGmSize; ++i) {
            int thick = (i == 0 || i == kGmSize - 1) ? 2 : 1;
            t->fill(Rect{(int16_t)gx0, (int16_t)(gy0 + i * step), (int16_t)(span + thick), (int16_t)thick}, black);
            t->fill(Rect{(int16_t)(gx0 + i * step), (int16_t)gy0, (int16_t)thick, (int16_t)(span + thick)}, black);
        }
        static constexpr int kStars[5][2] = {{2, 2}, {2, 6}, {4, 4}, {6, 2}, {6, 6}};
        for (int i = 0; i < 5; ++i) {
            int sx = gx0 + kStars[i][0] * step;
            int sy = gy0 + kStars[i][1] * step;
            t->fill(Rect{(int16_t)(sx - 3), (int16_t)(sy - 3), 7, 7}, black, 3);
        }
        int rad = (step * 40) / 100;
        for (int r = 0; r < kGmSize; ++r) {
            for (int c = 0; c < kGmSize; ++c) {
                int cx = gx0 + c * step;
                int cy = gy0 + r * step;
                if (s_board[r][c] == 0) {
                    if (c == s_preview_x && r == s_preview_y) {
                        Rect pr{(int16_t)(cx - rad), (int16_t)(cy - rad), (int16_t)(rad * 2), (int16_t)(rad * 2)};
                        t->stroke(pr, black, 2, (uint8_t)rad);
                        t->fill(Rect{(int16_t)(cx - rad - 3), (int16_t)(cy - 1), (int16_t)(rad * 2 + 6), 2}, black);
                        t->fill(Rect{(int16_t)(cx - 1), (int16_t)(cy - rad - 3), 2, (int16_t)(rad * 2 + 6)}, black);
                    }
                    continue;
                }
                Rect st{(int16_t)(cx - rad), (int16_t)(cy - rad), (int16_t)(rad * 2), (int16_t)(rad * 2)};
                if (s_board[r][c] == 1) {
                    t->fill(st, black, (uint8_t)rad);
                } else {
                    t->fill(st, white, (uint8_t)rad);
                    t->stroke(st, black, 2, (uint8_t)rad);
                }
                if (is_win_cell(c, r)) {
                    t->fill(Rect{(int16_t)(cx - 4), (int16_t)(cy - 4), 8, 8},
                            s_board[r][c] == 1 ? white : black, 4);
                } else if (c == s_last_x && r == s_last_y) {
                    t->fill(Rect{(int16_t)(cx - 3), (int16_t)(cy - 3), 6, 6},
                            s_board[r][c] == 1 ? white : black);
                }
            }
        }
    } else if (s_view == GameView::Game2048) {
        char status[96] = {};
        if (s_2048_over) {
            if (s_mode == PlayMode::VsAi) snprintf(status, sizeof(status), "遊戲結束！最高分 %d", s_2048_best);
            else {
                const char *w = (s_2048_scores[0] > s_2048_scores[1]) ? "玩家一勝！" :
                                (s_2048_scores[1] > s_2048_scores[0] ? "玩家二勝！" : "平手！");
                snprintf(status, sizeof(status), "結束！%s (%d:%d)", w, s_2048_scores[0], s_2048_scores[1]);
            }
        } else if (s_undo_wait_ack) {
            snprintf(status, sizeof(status), "等待對手同意悔棋...");
        } else if (s_mode == PlayMode::VsAi) {
            snprintf(status, sizeof(status), s_2048_won ? "達成 2048！最高分 %d" : "最高分：%d | 滑動或點方向鍵", s_2048_best);
        } else {
            snprintf(status, sizeof(status), "%s | 輪到：玩家%s", mode_label(s_mode), s_turn == 1 ? "一" : "二");
        }
        draw_status_or_toast(status);

        const bool land = (g_w > g_h);
        const int dpad_h_port = 112;
        int cell = land ? (avail_h / 4) : (std::min(avail_w, avail_h - dpad_h_port - 14) / 4);
        int gap = 6;
        int bw = cell * 4;
        int bx = land ? 42 : ((g_w - bw) / 2);
        int by = top_y + (land ? ((avail_h - bw) / 2) : 4);

        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                int v = s_2048[r][c];
                Rect tr{(int16_t)(bx + c * cell + gap / 2), (int16_t)(by + r * cell + gap / 2),
                        (int16_t)(cell - gap), (int16_t)(cell - gap)};
                if (v == 0) {
                    t->stroke(tr, black, 1, 6);
                } else if (v >= 128) {
                    t->fill(tr, black, 6);
                    char buf[12];
                    snprintf(buf, sizeof(buf), "%d", v);
                    FontId f = (v >= 1024) ? FONT_M20 : FONT_M28;
                    int lh = (v >= 1024) ? lh20 : lh28;
                    draw_text_centered(tr.x + tr.width / 2, tr.y + (tr.height - lh) / 2, f, buf, Color::White);
                } else {
                    int thick = (v >= 16) ? 4 : ((v >= 8) ? 3 : 2);
                    t->stroke(tr, black, thick, 6);
                    if (v >= 32) {
                        t->stroke(Rect{(int16_t)(tr.x + 5), (int16_t)(tr.y + 5),
                                       (int16_t)(tr.width - 10), (int16_t)(tr.height - 10)}, black, 1, 4);
                    }
                    char buf[12];
                    snprintf(buf, sizeof(buf), "%d", v);
                    draw_text_centered(tr.x + tr.width / 2, tr.y + (tr.height - lh28) / 2, FONT_M28, buf, Color::Black);
                }
            }
        }

        if (land) {
            /* Landscape: D-pad on the right side (Left Board, Right Keys) */
            const int dw = 84, dh = 54, dgap = 10;
            const int rcx = bx + bw + (g_w - (bx + bw)) / 2;
            const int rcy = by + bw / 2;
            Rect r_up{(int16_t)(rcx - dw / 2), (int16_t)(rcy - dh - dgap / 2 - 20), (int16_t)dw, (int16_t)dh};
            Rect r_down{(int16_t)(rcx - dw / 2), (int16_t)(rcy + dgap / 2 + 20), (int16_t)dw, (int16_t)dh};
            Rect r_left{(int16_t)(rcx - dw - dgap / 2 - 24), (int16_t)(rcy - dh / 2), (int16_t)dw, (int16_t)dh};
            Rect r_right{(int16_t)(rcx + dgap / 2 + 24), (int16_t)(rcy - dh / 2), (int16_t)dw, (int16_t)dh};
            const Rect *drs[4] = {&r_left, &r_right, &r_up, &r_down};
            const char *dlbl[4] = {"←", "→", "↑", "↓"};
            for (int i = 0; i < 4; ++i) {
                t->stroke(*drs[i], black, 2, 8);
                draw_text_centered(drs[i]->x + dw / 2, drs[i]->y + (dh - lh28) / 2, FONT_M28, dlbl[i], Color::Black);
            }
            draw_text_centered(rcx, by + bw - 20, FONT_M16, "可滑動或點按方向", Color::Black);
        } else {
            const int dy0 = by + bw + 14;
            int dw = 104, dh = 46;
            Rect r_up{(int16_t)(g_w / 2 - dw / 2), (int16_t)dy0, (int16_t)dw, (int16_t)dh};
            Rect r_left{(int16_t)(g_w / 2 - dw * 3 / 2 - 12), (int16_t)(dy0 + dh + 8), (int16_t)dw, (int16_t)dh};
            Rect r_down{(int16_t)(g_w / 2 - dw / 2), (int16_t)(dy0 + dh + 8), (int16_t)dw, (int16_t)dh};
            Rect r_right{(int16_t)(g_w / 2 + dw / 2 + 12), (int16_t)(dy0 + dh + 8), (int16_t)dw, (int16_t)dh};
            const Rect *drs[4] = {&r_left, &r_right, &r_up, &r_down};
            const char *dlbl[4] = {"← 左", "右 →", "↑ 上", "↓ 下"};
            for (int i = 0; i < 4; ++i) {
                t->stroke(*drs[i], black, 2, 6);
                draw_text_centered(drs[i]->x + dw / 2, drs[i]->y + (dh - lh20) / 2, FONT_M20, dlbl[i], Color::Black);
            }
        }
    } else if (s_view == GameView::Minesweeper) {
        char status[96] = {};
        if (s_ms_result == 1) snprintf(status, sizeof(status), s_mode == PlayMode::VsAi ? "恭喜排雷成功！點右上 ••• 開新局" : "玩家一獲勝！");
        else if (s_ms_result == 2) snprintf(status, sizeof(status), "玩家二獲勝！");
        else if (s_ms_result == 3) snprintf(status, sizeof(status), s_mode == PlayMode::VsAi ? "踩到地雷了！點右上 ••• 開新局" : "平手！");
        else if (s_mode == PlayMode::VsAi) snprintf(status, sizeof(status), "單點翻開 | 長按插旗");
        else snprintf(status, sizeof(status), "%s | 玩家%s（長按插旗）", mode_label(s_mode), s_turn == 1 ? "一" : "二");

        if (has_toast) {
            draw_text_centered(g_w / 2, status_y, FONT_M20, s_game_toast, Color::Black);
        } else if (s_ms_result != 0) {
            draw_text_centered(g_w / 2, status_y, FONT_M20, status, Color::Black);
        } else {
            draw_text(16, status_y, FONT_M20, status, Color::Black);
            /* Compact Flag Mode Pill on right side of status row */
            Rect fpill{(int16_t)(g_w - 134), (int16_t)(status_y - 3), 120, 30};
            if (s_ms_flag_mode) {
                t->fill(fpill, black, 14);
                draw_text_centered(fpill.x + fpill.width / 2, fpill.y + 4, FONT_M16, "插旗模式:開", Color::White);
            } else {
                t->stroke(fpill, black, 2, 14);
                draw_text_centered(fpill.x + fpill.width / 2, fpill.y + 4, FONT_M16, "插旗模式:關", Color::Black);
            }
        }

        int cell = std::min(avail_w, avail_h) / kMsN;
        int bw = cell * kMsN;
        int bx = (g_w - bw) / 2;
        int by = top_y + (avail_h - bw) / 2;
        t->stroke(Rect{(int16_t)bx, (int16_t)by, (int16_t)bw, (int16_t)bw}, black, 2);

        for (int r = 0; r < kMsN; ++r) {
            for (int c = 0; c < kMsN; ++c) {
                int cx = bx + c * cell, cy = by + r * cell;
                Rect cr{(int16_t)cx, (int16_t)cy, (int16_t)cell, (int16_t)cell};
                uint8_t st = s_ms_state[r][c];
                if (st == 0) {
                    t->stroke(cr, black, 1);
                    t->stroke(Rect{(int16_t)(cx + 4), (int16_t)(cy + 4), (int16_t)(cell - 8), (int16_t)(cell - 8)}, black, 2);
                } else if (st == 2) {
                    t->stroke(cr, black, 1);
                    int fx = cx + cell / 2 - 6, fy = cy + 8;
                    t->fill(Rect{(int16_t)fx, (int16_t)fy, 3, (int16_t)(cell - 16)}, black);
                    t->fill(Rect{(int16_t)(fx + 3), (int16_t)fy, 13, 11}, black);
                } else {
                    t->stroke(cr, black, 1);
                    if (s_ms_mine[r][c]) {
                        if (r == s_ms_boom_y && c == s_ms_boom_x) t->fill(cr, black);
                        int mr = cell / 4;
                        t->fill(Rect{(int16_t)(cx + cell / 2 - mr), (int16_t)(cy + cell / 2 - mr),
                                     (int16_t)(mr * 2), (int16_t)(mr * 2)},
                                (r == s_ms_boom_y && c == s_ms_boom_x) ? white : black, (uint8_t)mr);
                    } else if (s_ms_adj[r][c] > 0) {
                        char num[4];
                        snprintf(num, sizeof(num), "%d", s_ms_adj[r][c]);
                        draw_text_centered(cx + cell / 2, cy + (cell - lh20) / 2, FONT_M20, num, Color::Black);
                    }
                }
            }
        }
    } else if (s_view == GameView::Battleship) {
        if (s_mode == PlayMode::Local2P && s_bs_handoff && s_bs_winner == 0) {
            const int cw = g_w - 60, ch = 180;
            const int cx = 30, cy = (g_h - ch) / 2;
            t->stroke(Rect{(int16_t)cx, (int16_t)cy, (int16_t)cw, (int16_t)ch}, black, 2, 12);
            char msg[48];
            snprintf(msg, sizeof(msg), "請將機器交給「玩家%s」", s_turn == 1 ? "一" : "二");
            draw_text_centered(g_w / 2, cy + 44, FONT_M28, msg, Color::Black);
            draw_text_centered(g_w / 2, cy + 108, FONT_M20, "點擊螢幕任意處顯示我方艦隊", Color::Black);
        } else {
            int me_idx = (s_mode == PlayMode::Local2P) ? (s_turn - 1) : 0;
            int opp_idx = (s_mode == PlayMode::Local2P) ? (1 - me_idx) : 1;

            char status[96] = {};
            if (s_bs_winner != 0) {
                const char *winner_lbl = "玩家一";
                if (s_mode == PlayMode::VsAi) {
                    winner_lbl = (s_bs_winner == 1) ? "你" : "電腦";
                } else if (is_nearby) {
                    const uint8_t my_p = (s_mode == PlayMode::NearbyHost) ? 1 : 2;
                    winner_lbl = (s_bs_winner == my_p) ? "你" : "對手";
                } else {
                    winner_lbl = (s_bs_winner == 1) ? "玩家一" : "玩家二";
                }
                snprintf(status, sizeof(status), "%s獲得勝利！", winner_lbl);
            }
            else if (s_bs_wait_ack) snprintf(status, sizeof(status), "砲火傳送中，等待對方回報...");
            else if (s_mode == PlayMode::Local2P && s_bs_wait_pass) snprintf(status, sizeof(status), "本輪開火完成，請點下方「換手」交給對方");
            else if (!is_my_turn()) snprintf(status, sizeof(status), "%s | 等待對方開火...", mode_label(s_mode));
            else if (s_bs_moves[me_idx] == 0) {
                if (is_nearby || s_mode == PlayMode::VsAi) {
                    snprintf(status, sizeof(status), "點擊敵方海域開火（••• 可重排艦隊）");
                } else {
                    snprintf(status, sizeof(status), "玩家%s：點擊敵方海域開火（••• 可重排艦隊）", (me_idx == 0) ? "一" : "二");
                }
            } else {
                if (is_nearby || s_mode == PlayMode::VsAi) {
                    snprintf(status, sizeof(status), "%s | 輪到你 | 命中 %d/%d", mode_label(s_mode),
                             s_bs_hits[me_idx], kBsTotalCells);
                } else {
                    snprintf(status, sizeof(status), "%s | 輪到玩家%s | 命中 %d/%d", mode_label(s_mode),
                             (me_idx == 0) ? "一" : "二", s_bs_hits[me_idx], kBsTotalCells);
                }
            }
            draw_status_or_toast(status);

            const bool bs_land = (g_w > g_h);
            const int e_cell = bs_land ? 38 : 42;
            const int e_bw = e_cell * kBsN;
            const int e_bx = bs_land ? 40 : (g_w - e_bw) / 2;
            const int e_by = top_y + 24;
            draw_text_centered(e_bx + e_bw / 2, top_y, FONT_M16, "敵方海域（點擊開火）", Color::Black);
            t->stroke(Rect{(int16_t)e_bx, (int16_t)e_by, (int16_t)e_bw, (int16_t)e_bw}, black, 2);
            for (int r = 0; r < kBsN; ++r) {
                for (int c = 0; c < kBsN; ++c) {
                    int cx = e_bx + c * e_cell, cy = e_by + r * e_cell;
                    Rect cr{(int16_t)cx, (int16_t)cy, (int16_t)e_cell, (int16_t)e_cell};
                    t->stroke(cr, black, 1);
                    uint8_t sh = s_bs_shot[opp_idx][r][c];
                    if (sh == 1) {
                        t->fill(Rect{(int16_t)(cx + e_cell / 2 - 4), (int16_t)(cy + e_cell / 2 - 4), 8, 8}, black, 4);
                    } else if (sh == 2) {
                        bool sunk = (s_mode == PlayMode::VsAi || s_mode == PlayMode::Local2P)
                                        ? bs_ship_sunk(s_bs_ship[opp_idx], s_bs_shot[opp_idx], s_bs_ship[opp_idx][r][c])
                                        : (s_bs_ship[1][r][c] == 99);
                        if (sunk) {
                            t->fill(Rect{(int16_t)(cx + 2), (int16_t)(cy + 2), (int16_t)(e_cell - 4), (int16_t)(e_cell - 4)}, black);
                            t->fill(Rect{(int16_t)(cx + e_cell / 2 - 5), (int16_t)(cy + e_cell / 2 - 5), 10, 10}, white, 5);
                        } else {
                            t->fill(Rect{(int16_t)(cx + 6), (int16_t)(cy + e_cell / 2 - 2), (int16_t)(e_cell - 12), 4}, black);
                            t->fill(Rect{(int16_t)(cx + e_cell / 2 - 2), (int16_t)(cy + 6), 4, (int16_t)(e_cell - 12)}, black);
                        }
                    }
                    if (c == s_bs_last_x[me_idx] && r == s_bs_last_y[me_idx]) {
                        t->stroke(Rect{(int16_t)(cx + 2), (int16_t)(cy + 2), (int16_t)(e_cell - 4), (int16_t)(e_cell - 4)}, black, 2);
                    }
                }
            }

            const int p_cell = bs_land ? 24 : 26;
            const int p_bw = p_cell * kBsN;
            const int p_bx = bs_land ? (e_bx + e_bw + 36) : 24;
            const int p_by = bs_land ? e_by : (e_by + e_bw + 36);
            draw_text(p_bx, p_by - 22, FONT_M16, "我方艦隊", Color::Black);
            t->stroke(Rect{(int16_t)p_bx, (int16_t)p_by, (int16_t)p_bw, (int16_t)p_bw}, black, 2);
            for (int r = 0; r < kBsN; ++r) {
                for (int c = 0; c < kBsN; ++c) {
                    int cx = p_bx + c * p_cell, cy = p_by + r * p_cell;
                    t->stroke(Rect{(int16_t)cx, (int16_t)cy, (int16_t)p_cell, (int16_t)p_cell}, black, 1);
                    if (s_bs_ship[me_idx][r][c] != 0) {
                        t->fill(Rect{(int16_t)(cx + 3), (int16_t)(cy + 3), (int16_t)(p_cell - 6), (int16_t)(p_cell - 6)}, black);
                    }
                    if (s_bs_shot[me_idx][r][c] == 1) {
                        t->fill(Rect{(int16_t)(cx + p_cell / 2 - 2), (int16_t)(cy + p_cell / 2 - 2), 4, 4}, black, 2);
                    } else if (s_bs_shot[me_idx][r][c] == 2) {
                        t->fill(Rect{(int16_t)(cx + p_cell / 2 - 4), (int16_t)(cy + p_cell / 2 - 4), 8, 8}, white, 4);
                    }
                }
            }
            int info_x = p_bx + p_bw + 22;
            int info_y = p_by + 6;
            draw_text(info_x, info_y, FONT_M20, "戰況統計", Color::Black);
            char binfo[64];
            snprintf(binfo, sizeof(binfo), "我方受損: %d/%d", s_bs_hits[opp_idx], kBsTotalCells);
            draw_text(info_x, info_y + 34, FONT_M20, binfo, Color::Black);
            int e_sunk = s_bs_e_sunk_remote;
            if (s_mode == PlayMode::VsAi || s_mode == PlayMode::Local2P) {
                e_sunk = 0;
                for (int id = 1; id <= kBsShipCount; ++id)
                    if (bs_ship_sunk(s_bs_ship[opp_idx], s_bs_shot[opp_idx], (uint8_t)id)) ++e_sunk;
            }
            snprintf(binfo, sizeof(binfo), "擊沉敵艦: %d/%d", e_sunk, kBsShipCount);
            draw_text(info_x, info_y + 66, FONT_M20, binfo, Color::Black);
            draw_text(info_x, info_y + 104, FONT_M16, "十字=命中  黑塊=擊沉", Color::Black);
            draw_text(info_x, info_y + 128, FONT_M16, "黑點=落空", Color::Black);

            if (s_mode == PlayMode::Local2P && s_bs_wait_pass) {
                Rect pass_btn{(int16_t)(bs_land ? p_bx : (g_w / 2 - 140)),
                              (int16_t)(bs_land ? (p_by + p_bw + 16) : (g_h - 68)),
                              280, 48};
                t->fill(pass_btn, black, 10);
                draw_text_centered(pass_btn.x + pass_btn.width / 2, pass_btn.y + (pass_btn.height - lh20) / 2,
                                   FONT_M20, "點此換手交給對方", Color::White);
            }
        }
    } else if (s_view == GameView::Memory) {
        char status[96] = {};
        if (s_mem_pairs >= 8) {
            if (s_mode == PlayMode::VsAi) snprintf(status, sizeof(status), "完成！%d 步（最佳 %d 步）", s_mem_moves, s_mem_best_moves ? s_mem_best_moves : s_mem_moves);
            else {
                const char *w = (s_mem_scores[0] > s_mem_scores[1]) ? "玩家一獲勝！" :
                                (s_mem_scores[1] > s_mem_scores[0] ? "玩家二獲勝！" : "平手！");
                snprintf(status, sizeof(status), "完成！%s (%d:%d)", w, s_mem_scores[0], s_mem_scores[1]);
            }
        } else if (s_mem_mismatch) {
            snprintf(status, sizeof(status), s_mode == PlayMode::VsAi ? "未配對！點擊任意卡片繼續" :
                     "未配對！點卡片蓋牌換玩家%s", s_turn == 1 ? "一" : "二");
        } else if (s_mode == PlayMode::VsAi) {
            snprintf(status, sizeof(status), "翻開兩張相同圖案配對 | 步數：%d", s_mem_moves);
        } else {
            snprintf(status, sizeof(status), "%s | 輪到：玩家%s（配對可連翻）",
                     mode_label(s_mode), s_turn == 1 ? "一" : "二");
        }
        draw_status_or_toast(status);

        int cell = std::min(avail_w, avail_h) / 4;
        int gap = 10;
        int bw = cell * 4;
        int bx = (g_w - bw) / 2;
        int by = top_y + (avail_h - bw) / 2;

        for (int i = 0; i < 16; ++i) {
            int r = i / 4, c = i % 4;
            Rect cr{(int16_t)(bx + c * cell + gap / 2), (int16_t)(by + r * cell + gap / 2),
                    (int16_t)(cell - gap), (int16_t)(cell - gap)};
            if (s_mem_state[i] == 0) {
                /* White background + double border + light hatch to minimize E-Ink ghosting */
                t->fill(cr, white, 8);
                t->stroke(cr, black, 2, 8);
                t->stroke(Rect{(int16_t)(cr.x + 6), (int16_t)(cr.y + 6),
                               (int16_t)(cr.width - 12), (int16_t)(cr.height - 12)}, black, 1, 4);
                draw_text_centered(cr.x + cr.width / 2, cr.y + (cr.height - lh28) / 2, FONT_M28, "?", Color::Black);
            } else {
                t->fill(cr, white, 8);
                t->stroke(cr, black, (s_mem_state[i] == 2) ? 4 : 2, 8);
                draw_mem_symbol(t, cr.x + cr.width / 2, cr.y + cr.height / 2 - 12, std::min(cr.width, cr.height) / 2, s_mem_val[i]);
                char lbl[4];
                snprintf(lbl, sizeof(lbl), "%d", s_mem_val[i] + 1);
                draw_text_centered(cr.x + cr.width / 2, cr.y + cr.height - lh20 - 4, FONT_M20, lbl, Color::Black);
            }
        }
    }

    /* --- Modal 1: ESP-NOW Pairing / Reconnecting Card --- */
    if (is_nearby && !s_peer_connected) {
        const int cw = std::min(g_w - 60, 440), ch = 160;
        const int cx = (g_w - cw) / 2, cy = (g_h - ch) / 2;
        t->fill(Rect{(int16_t)cx, (int16_t)cy, (int16_t)cw, (int16_t)ch}, white, 12);
        t->stroke(Rect{(int16_t)cx, (int16_t)cy, (int16_t)cw, (int16_t)ch}, black, 3, 12);
        draw_text_centered(g_w / 2, cy + 28, FONT_M28,
                           s_peer_reconnecting ? "連線中斷，自動重連中..." :
                           (s_mode == PlayMode::NearbyHost ? "等待對手加入..." : "搜尋附近房間中..."),
                           Color::Black);
        draw_text_centered(g_w / 2, cy + 82, FONT_M20, "雙機須進入同一款遊戲，斷線將自動恢復", Color::Black);
        draw_text_centered(g_w / 2, cy + 116, FONT_M16, "點左上「選單」或右上 ••• 可返回", Color::Black);
    }

    /* --- Modal 2: Undo Consent Prompt (Local2P / Nearby) --- */
    if (s_undo_prompt_open) {
        const int cw = std::min(g_w - 60, 400), ch = 160;
        const int cx = (g_w - cw) / 2, cy = (g_h - ch) / 2;
        t->fill(Rect{(int16_t)cx, (int16_t)cy, (int16_t)cw, (int16_t)ch}, white, 12);
        t->stroke(Rect{(int16_t)cx, (int16_t)cy, (int16_t)cw, (int16_t)ch}, black, 3, 12);
        char pmsg[64];
        if (s_mode == PlayMode::Local2P) {
            snprintf(pmsg, sizeof(pmsg), "玩家%s 請求悔棋 (剩 %d 次)",
                     s_undo_req_player == 1 ? "一" : "二", s_undo_left[s_undo_req_player - 1]);
        } else {
            snprintf(pmsg, sizeof(pmsg), "對手請求悔棋，是否同意？");
        }
        draw_text_centered(g_w / 2, cy + 28, FONT_M20, pmsg, Color::Black);
        Rect btn_ok{(int16_t)(cx + 28), (int16_t)(cy + 88), (int16_t)(cw / 2 - 40), 48};
        Rect btn_no{(int16_t)(cx + cw / 2 + 12), (int16_t)(cy + 88), (int16_t)(cw / 2 - 40), 48};
        t->fill(btn_ok, black, 8);
        draw_text_centered(btn_ok.x + btn_ok.width / 2, btn_ok.y + (btn_ok.height - lh20) / 2, FONT_M20, "同意悔棋", Color::White);
        t->stroke(btn_no, black, 2, 8);
        draw_text_centered(btn_no.x + btn_no.width / 2, btn_no.y + (btn_no.height - lh20) / 2, FONT_M20, "拒絕", Color::Black);
    }

    /* --- Modal 3: Top-Right '...' Overflow Popup Menu --- */
    if (s_menu_open) {
        const int mw = 256, item_h = 46;
        const int mx = g_w - mw - 10, my = hdr_h + 4;
        const bool has_undo = (s_view == GameView::ConnectFour || s_view == GameView::Gomoku || s_view == GameView::Game2048);
        int me_idx = (s_mode == PlayMode::Local2P) ? (s_turn - 1) : 0;
        const bool has_rearrange = (s_view == GameView::Battleship && s_bs_moves[me_idx] == 0 && !s_bs_handoff);
        int cnt = 3 + (has_undo ? 1 : 0) + (has_rearrange ? 1 : 0);
        int mh = cnt * item_h + 8;
        t->fill(Rect{(int16_t)mx, (int16_t)my, (int16_t)mw, (int16_t)mh}, white, 10);
        t->stroke(Rect{(int16_t)mx, (int16_t)my, (int16_t)mw, (int16_t)mh}, black, 2, 10);

        int row = 0;
        auto draw_mitem = [&](const char *lbl, bool highlighted, bool enabled) {
            Rect ir{(int16_t)(mx + 6), (int16_t)(my + 4 + row * item_h), (int16_t)(mw - 12), (int16_t)(item_h - 4)};
            if (highlighted) t->fill(ir, black, 6);
            draw_text_centered(ir.x + ir.width / 2, ir.y + (ir.height - lh20) / 2, FONT_M20, lbl,
                               highlighted ? Color::White : Color::Black);
            if (!enabled && !highlighted) {
                t->fill(Rect{(int16_t)(ir.x + 28), (int16_t)(ir.y + ir.height / 2), (int16_t)(ir.width - 56), 1}, black);
            }
            if (row < cnt - 1) {
                t->fill(Rect{(int16_t)(mx + 12), (int16_t)(my + 4 + (row + 1) * item_h - 2), (int16_t)(mw - 24), 1}, black);
            }
            ++row;
        };

        if (has_undo) {
            uint8_t req_p = 1;
            if (s_mode == PlayMode::Local2P && (s_view == GameView::ConnectFour || s_view == GameView::Gomoku) && s_hist_len > 0) {
                req_p = s_hist_p[s_hist_len - 1];
            } else if (s_mode == PlayMode::Local2P) {
                req_p = (s_turn == 1) ? 2 : 1;
            } else if (s_mode == PlayMode::NearbyJoin) {
                req_p = 2;
            }
            char ulbl[48];
            snprintf(ulbl, sizeof(ulbl), "%s (剩 %d 次)", is_nearby ? "請求悔棋" : "悔棋", s_undo_left[req_p - 1]);
            draw_mitem(ulbl, false, can_request_undo(req_p) && !s_undo_wait_ack);
        }
        if (has_rearrange) {
            draw_mitem("重排艦隊", false, true);
        }
        draw_mitem(s_menu_confirm_reset ? "確定開新局？再點一次" : "開新局", s_menu_confirm_reset, true);
        if (is_nearby) {
            draw_mitem("中斷連線回選單", false, true);
        } else {
            const char *mlbl = s_menu_confirm_mode ? "確定切換模式？再點" :
                               (s_mode == PlayMode::VsAi ? "切換為雙人同機" : "切換為單人對電腦");
            draw_mitem(mlbl, s_menu_confirm_mode, true);
        }
        draw_mitem("關閉選單", false, true);
    }
}

bool games_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us)
{
    if (!s_open) return false;
    s_last_activity_us = esp_timer_get_time();
    const int hdr_h_early = (g_w > g_h) ? 40 : 48;
    const bool is_back_area = toolbox_kbd::hit_header_back(x, y, hdr_h_early);
    if (!is_back_area && s_espnow_idle_paused && (s_mode == PlayMode::NearbyHost || s_mode == PlayMode::NearbyJoin)) {
        if (espnow_start()) {
            s_peer_reconnecting = true;
            set_game_toast("正在自動喚醒連線...");
        }
    }

    /* Track Touch-Down coordinates and timestamp for Touch-Up & Long-Press guards */
    if (down && !is_move) {
        s_touch_down_x = x;
        s_touch_down_y = y;
        s_touch_down_us = now_us;
        s_touch_down_valid = true;
    }

    if (s_view == GameView::Game2048 && !is_move && !s_menu_open && !s_undo_prompt_open && !s_undo_wait_ack) {
        if (down) {
            if (y > hdr_h_early) {
                s_swipe_active = true;
                s_swipe_x0 = x;
                s_swipe_y0 = y;
            }
        } else if (s_swipe_active) {
            s_swipe_active = false;
            int dx = x - s_swipe_x0, dy = y - s_swipe_y0;
            if (abs(dx) > 32 || abs(dy) > 32) {
                if (!is_my_turn()) return true;
                int dir = (abs(dx) > abs(dy)) ? (dx > 0 ? 1 : 0) : (dy > 0 ? 3 : 2);
                uint8_t my_p = (s_mode == PlayMode::NearbyJoin) ? 2 : s_turn;
                uint32_t rng_before = s_2048_rng;
                if (move_2048(dir, my_p)) {
                    if (s_mode == PlayMode::NearbyHost || s_mode == PlayMode::NearbyJoin) {
                        espnow_send(3, (uint8_t)dir, 0, rng_before);
                    }
                    note_refresh(false);
                }
                s_touch_down_valid = false;
                return true;
            }
        }
    }

    /* Execute UI & board actions on Touch-Up (release) to prevent swipe/palm mis-touches */
    if (down || is_move || !s_touch_down_valid) return true;
    s_touch_down_valid = false;
    const int16_t dx0 = s_touch_down_x, dy0 = s_touch_down_y;
    const int64_t press_us = now_us - s_touch_down_us;
    auto in_rect = [&](const Rect &r) -> bool {
        return dx0 >= r.x && dx0 < r.x + r.width && dy0 >= r.y && dy0 < r.y + r.height &&
               x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
    };

    const int hdr_h = (g_w > g_h) ? 40 : 48;
    if (y <= hdr_h && dy0 <= hdr_h) {
        if (toolbox_kbd::hit_header_back(x, y, hdr_h) && toolbox_kbd::hit_header_back(dx0, dy0, hdr_h)) {
            s_menu_open = false;
            if (s_view == GameView::Hub) {
                games_close();
            } else {
                espnow_stop();
                s_view = GameView::Hub;
                navigation_changed();
                note_refresh(true);
            }
            return true;
        }
        Rect menu_btn{(int16_t)(g_w - 56), 4, 48, (int16_t)(hdr_h - 8)};
        if (s_view != GameView::Hub && in_rect(menu_btn)) {
            s_menu_open = !s_menu_open;
            s_menu_confirm_reset = false;
            s_menu_confirm_mode = false;
            note_refresh(false);
            return true;
        }
        return true;
    }

    if (s_view == GameView::Hub) {
        const HubLayout hub = compute_hub_layout(g_w, g_h);
        const int my = hub.mode_y, mh = hub.mode_h;
        if (g_w > 0 && y >= my && y <= my + mh && dy0 >= my && dy0 <= my + mh) {
            int idx_down = dx0 * 4 / g_w;
            int idx = x * 4 / g_w;
            if (idx == idx_down && idx >= 0 && idx < 4) {
                s_mode = (PlayMode)idx;
                note_refresh(false);
            }
            return true;
        }

        for (int i = 0; i < 6; ++i) {
            Rect card = hub_card_rect(hub, i);
            if (in_rect(card)) {
                static constexpr GameView kMap[6] = {
                    GameView::ConnectFour, GameView::Gomoku, GameView::Game2048,
                    GameView::Minesweeper, GameView::Battleship, GameView::Memory
                };
                s_view = kMap[i];
                init_current_game(false);
                if (s_mode == PlayMode::NearbyHost || s_mode == PlayMode::NearbyJoin) {
                    if (!espnow_start()) {
                        snprintf(s_notice, sizeof(s_notice), "ESP-NOW 初始化失敗，請確認 Wi-Fi 已啟動");
                        s_view = GameView::Hub;
                    }
                }
                navigation_changed();
                note_refresh(true);
                return true;
            }
        }
        (void)launch_crossplay_ota2;
        return true;
    }

    const bool is_nearby = (s_mode == PlayMode::NearbyHost || s_mode == PlayMode::NearbyJoin);

    /* --- Modal Touch: Top-Right '...' Overflow Menu --- */
    if (s_menu_open) {
        const int mw = 256, item_h = 46;
        const int mx = g_w - mw - 10, my = hdr_h + 4;
        const bool has_undo = (s_view == GameView::ConnectFour || s_view == GameView::Gomoku || s_view == GameView::Game2048);
        int me_idx = (s_mode == PlayMode::Local2P) ? (s_turn - 1) : 0;
        const bool has_rearrange = (s_view == GameView::Battleship && s_bs_moves[me_idx] == 0 && !s_bs_handoff);
        int cnt = 3 + (has_undo ? 1 : 0) + (has_rearrange ? 1 : 0);
        int mh = cnt * item_h + 8;
        Rect mbox{(int16_t)mx, (int16_t)my, (int16_t)mw, (int16_t)mh};
        if (!in_rect(mbox)) {
            s_menu_open = false;
            s_menu_confirm_reset = false;
            s_menu_confirm_mode = false;
            note_refresh(false);
            return true;
        }
        int row = (y - (my + 4)) / item_h;
        int cur = 0;
        if (has_undo && row == cur++) {
            uint8_t req_p = 1;
            if (s_mode == PlayMode::Local2P && (s_view == GameView::ConnectFour || s_view == GameView::Gomoku) && s_hist_len > 0) {
                req_p = s_hist_p[s_hist_len - 1];
            } else if (s_mode == PlayMode::Local2P) {
                req_p = (s_turn == 1) ? 2 : 1;
            } else if (s_mode == PlayMode::NearbyJoin) {
                req_p = 2;
            }
            if (can_request_undo(req_p) && !s_undo_wait_ack) {
                s_menu_open = false;
                if (s_mode == PlayMode::VsAi) {
                    if (execute_undo_step(1)) set_game_toast("已悔棋（剩餘次數已更新）");
                } else if (s_mode == PlayMode::Local2P) {
                    s_undo_req_player = req_p;
                    s_undo_prompt_open = true;
                } else if (is_nearby && s_peer_connected) {
                    s_undo_wait_ack = true;
                    s_undo_req_us = esp_timer_get_time();
                    espnow_send(7);
                }
                note_refresh(false);
            }
            return true;
        }
        if (has_rearrange && row == cur++) {
            place_bs_fleet(s_bs_ship[me_idx]);
            s_menu_open = false;
            note_refresh(false);
            return true;
        }
        if (row == cur++) {
            if (!s_menu_confirm_reset) {
                s_menu_confirm_reset = true;
                s_menu_confirm_mode = false;
                note_refresh(false);
            } else {
                init_current_game(true);
                note_refresh(true);
            }
            return true;
        }
        if (row == cur++) {
            if (is_nearby) {
                s_menu_open = false;
                espnow_stop();
                s_view = GameView::Hub;
                navigation_changed();
                note_refresh(true);
            } else if (!s_menu_confirm_mode && (s_hist_len > 0 || s_2048_hist_len > 0 || s_ms_placed || s_bs_moves[0] > 0 || s_mem_moves > 0)) {
                s_menu_confirm_mode = true;
                s_menu_confirm_reset = false;
                note_refresh(false);
            } else {
                s_mode = (s_mode == PlayMode::VsAi) ? PlayMode::Local2P : PlayMode::VsAi;
                init_current_game(false);
                note_refresh(true);
            }
            return true;
        }
        /* Close menu */
        s_menu_open = false;
        s_menu_confirm_reset = false;
        s_menu_confirm_mode = false;
        note_refresh(false);
        return true;
    }

    /* --- Modal Touch: Undo Consent Prompt --- */
    if (s_undo_prompt_open) {
        const int cw = std::min(g_w - 60, 400), ch = 160;
        const int cx = (g_w - cw) / 2, cy = (g_h - ch) / 2;
        Rect btn_ok{(int16_t)(cx + 28), (int16_t)(cy + 88), (int16_t)(cw / 2 - 40), 48};
        Rect btn_no{(int16_t)(cx + cw / 2 + 12), (int16_t)(cy + 88), (int16_t)(cw / 2 - 40), 48};
        if (in_rect(btn_ok)) {
            s_undo_prompt_open = false;
            if (s_mode == PlayMode::Local2P) {
                if (execute_undo_step(s_undo_req_player)) set_game_toast("已同意悔棋");
            } else if (is_nearby) {
                uint8_t opp = (s_mode == PlayMode::NearbyHost) ? 2 : 1;
                execute_undo_step(opp);
                espnow_send(8, 1);
                set_game_toast("已同意對手悔棋");
            }
            note_refresh(false);
        } else if (in_rect(btn_no)) {
            s_undo_prompt_open = false;
            if (is_nearby) espnow_send(8, 0);
            set_game_toast("已拒絕悔棋請求");
            note_refresh(false);
        }
        return true;
    }

    /* Block board touches while Nearby peer is disconnected */
    if (is_nearby && !s_peer_connected) return true;

    const int status_y = hdr_h + 6;
    const int top_y = hdr_h + 36;
    const int avail_w = g_w - 28;
    const int avail_h = g_h - top_y - 12;

    /* Local2P Battleship handoff screen tap anywhere */
    if (s_view == GameView::Battleship && s_mode == PlayMode::Local2P && s_bs_handoff && s_bs_winner == 0) {
        s_bs_handoff = false;
        note_refresh(true);
        return true;
    }

    /* Active Board Touch */
    if (s_view == GameView::ConnectFour) {
        if (!is_my_turn() || s_winner != 0 || s_undo_wait_ack) return true;
        const int arrow_h = 26;
        int cell = avail_w / kC4Cols;
        if (cell * kC4Rows > (avail_h - arrow_h)) cell = (avail_h - arrow_h) / kC4Rows;
        int bw = cell * kC4Cols, bh = cell * kC4Rows;
        int bx = (g_w - bw) / 2, by = top_y + arrow_h + ((avail_h - arrow_h) - bh) / 2;
        if (x >= bx && x < bx + bw && y >= by - arrow_h && y < by + bh &&
            dx0 >= bx && dx0 < bx + bw && dy0 >= by - arrow_h && dy0 < by + bh) {
            int col = (x - bx) / cell;
            if (s_board[0][col] != 0) return true;
            if (s_preview_x != col) {
                s_preview_x = (int8_t)col;
                note_refresh(false);
                return true;
            }
            s_preview_x = -1;
            uint8_t my_p = (s_mode == PlayMode::NearbyJoin) ? 2 : s_turn;
            if (apply_c4_move(col, my_p)) {
                if (is_nearby) espnow_send(3, (uint8_t)col, 0);
                else if (s_mode == PlayMode::VsAi && s_winner == 0) ai_c4_move();
                note_refresh(false);
            }
        }
    } else if (s_view == GameView::Gomoku) {
        if (!is_my_turn() || s_winner != 0 || s_undo_wait_ack) return true;
        int step = std::min(avail_w, avail_h) / kGmSize;
        int span = step * (kGmSize - 1);
        int gx0 = (g_w - span) / 2;
        int gy0 = top_y + (avail_h - span) / 2;
        int half = step / 2;
        if (x >= gx0 - half && x <= gx0 + span + half && y >= gy0 - half && y <= gy0 + span + half) {
            int col = (x - gx0 + half) / step;
            int row = (y - gy0 + half) / step;
            if (col >= 0 && col < kGmSize && row >= 0 && row < kGmSize && s_board[row][col] == 0) {
                if (s_preview_x != col || s_preview_y != row) {
                    s_preview_x = (int8_t)col;
                    s_preview_y = (int8_t)row;
                    note_refresh(false);
                    return true;
                }
                s_preview_x = -1;
                s_preview_y = -1;
                uint8_t my_p = (s_mode == PlayMode::NearbyJoin) ? 2 : s_turn;
                if (apply_gm_move(col, row, my_p)) {
                    if (is_nearby) espnow_send(3, (uint8_t)col, (uint8_t)row);
                    else if (s_mode == PlayMode::VsAi && s_winner == 0) ai_gm_move();
                    note_refresh(false);
                }
            }
        }
    } else if (s_view == GameView::Game2048) {
        if (!is_my_turn() || s_2048_over || s_undo_wait_ack) return true;
        const bool land = (g_w > g_h);
        const int dpad_h_port = 112;
        int cell = land ? (avail_h / 4) : (std::min(avail_w, avail_h - dpad_h_port - 14) / 4);
        int bw = cell * 4;
        int bx = land ? 42 : ((g_w - bw) / 2);
        int by = top_y + (land ? ((avail_h - bw) / 2) : 4);
        int dir = -1;
        if (land) {
            const int dw = 84, dh = 54, dgap = 10;
            const int rcx = bx + bw + (g_w - (bx + bw)) / 2;
            const int rcy = by + bw / 2;
            Rect r_up{(int16_t)(rcx - dw / 2), (int16_t)(rcy - dh - dgap / 2 - 20), (int16_t)dw, (int16_t)dh};
            Rect r_down{(int16_t)(rcx - dw / 2), (int16_t)(rcy + dgap / 2 + 20), (int16_t)dw, (int16_t)dh};
            Rect r_left{(int16_t)(rcx - dw - dgap / 2 - 24), (int16_t)(rcy - dh / 2), (int16_t)dw, (int16_t)dh};
            Rect r_right{(int16_t)(rcx + dgap / 2 + 24), (int16_t)(rcy - dh / 2), (int16_t)dw, (int16_t)dh};
            if (in_rect(r_left)) dir = 0;
            else if (in_rect(r_right)) dir = 1;
            else if (in_rect(r_up)) dir = 2;
            else if (in_rect(r_down)) dir = 3;
        } else {
            const int dy0_pad = by + bw + 14;
            int dw = 104, dh = 46;
            Rect r_up{(int16_t)(g_w / 2 - dw / 2), (int16_t)dy0_pad, (int16_t)dw, (int16_t)dh};
            Rect r_left{(int16_t)(g_w / 2 - dw * 3 / 2 - 12), (int16_t)(dy0_pad + dh + 8), (int16_t)dw, (int16_t)dh};
            Rect r_down{(int16_t)(g_w / 2 - dw / 2), (int16_t)(dy0_pad + dh + 8), (int16_t)dw, (int16_t)dh};
            Rect r_right{(int16_t)(g_w / 2 + dw / 2 + 12), (int16_t)(dy0_pad + dh + 8), (int16_t)dw, (int16_t)dh};
            if (in_rect(r_left)) dir = 0;
            else if (in_rect(r_right)) dir = 1;
            else if (in_rect(r_up)) dir = 2;
            else if (in_rect(r_down)) dir = 3;
        }
        if (dir >= 0) {
            uint8_t my_p = (s_mode == PlayMode::NearbyJoin) ? 2 : s_turn;
            uint32_t rng_before = s_2048_rng;
            if (move_2048(dir, my_p)) {
                if (is_nearby) espnow_send(3, (uint8_t)dir, 0, rng_before);
                note_refresh(false);
            }
        }
    } else if (s_view == GameView::Minesweeper) {
        if (s_ms_result != 0) return true;
        Rect fpill{(int16_t)(g_w - 134), (int16_t)(status_y - 3), 120, 30};
        if (in_rect(fpill)) {
            s_ms_flag_mode = !s_ms_flag_mode;
            note_refresh(false);
            return true;
        }
        int cell = std::min(avail_w, avail_h) / kMsN;
        int bw = cell * kMsN;
        int bx = (g_w - bw) / 2;
        int by = top_y + (avail_h - bw) / 2;
        if (x >= bx && x < bx + bw && y >= by && y < by + bw &&
            dx0 >= bx && dx0 < bx + bw && dy0 >= by && dy0 < by + bw) {
            int col = (x - bx) / cell, row = (y - by) / cell;
            const bool long_press = (press_us >= 450000LL);
            if ((s_ms_flag_mode || long_press) && s_ms_state[row][col] != 1) {
                tap_ms_cell(row, col, s_turn, true);
                note_refresh(false);
                return true;
            }
            if (!is_my_turn()) return true;
            uint8_t my_p = (s_mode == PlayMode::NearbyJoin) ? 2 : s_turn;
            if (tap_ms_cell(row, col, my_p, false)) {
                if (is_nearby) espnow_send(3, (uint8_t)col, (uint8_t)row, s_ms_seed);
                note_refresh(false);
            }
        }
    } else if (s_view == GameView::Battleship) {
        const bool bs_land = (g_w > g_h);
        const int e_cell = bs_land ? 38 : 42;
        const int e_bw = e_cell * kBsN;
        const int e_bx = bs_land ? 40 : (g_w - e_bw) / 2;
        const int e_by = top_y + 24;
        const int p_cell = bs_land ? 24 : 26;
        const int p_bw = p_cell * kBsN;
        const int p_bx = bs_land ? (e_bx + e_bw + 36) : 24;
        const int p_by = bs_land ? e_by : (e_by + e_bw + 36);
        if (s_mode == PlayMode::Local2P && s_bs_wait_pass && s_bs_winner == 0) {
            Rect pass_btn{(int16_t)(bs_land ? p_bx : (g_w / 2 - 140)),
                          (int16_t)(bs_land ? (p_by + p_bw + 16) : (g_h - 68)),
                          280, 48};
            if (in_rect(pass_btn)) {
                s_bs_wait_pass = false;
                s_turn = (s_turn == 1) ? 2 : 1;
                s_bs_handoff = true;
                note_refresh(true);
            }
            return true;
        }
        if (!is_my_turn() || s_bs_winner != 0 || s_bs_wait_ack || s_bs_wait_pass) return true;
        int me_idx = (s_mode == PlayMode::Local2P) ? (s_turn - 1) : 0;
        int opp_idx = (s_mode == PlayMode::Local2P) ? (1 - me_idx) : 1;
        if (x >= e_bx && x < e_bx + e_bw && y >= e_by && y < e_by + e_bw &&
            dx0 >= e_bx && dx0 < e_bx + e_bw && dy0 >= e_by && dy0 < e_by + e_bw) {
            int col = (x - e_bx) / e_cell, row = (y - e_by) / e_cell;
            if (s_bs_shot[opp_idx][row][col] == 0) {
                ++s_bs_moves[me_idx];
                s_bs_last_x[me_idx] = (int8_t)col;
                s_bs_last_y[me_idx] = (int8_t)row;
                if (is_nearby) {
                    s_bs_wait_ack = true;
                    s_bs_ack_sent_us = esp_timer_get_time();
                    s_bs_ack_col = (uint8_t)col;
                    s_bs_ack_row = (uint8_t)row;
                    s_bs_ack_retries = 0;
                    espnow_send(3, (uint8_t)col, (uint8_t)row);
                } else {
                    if (s_bs_ship[opp_idx][row][col] != 0) {
                        s_bs_shot[opp_idx][row][col] = 2;
                        ++s_bs_hits[me_idx];
                        if (s_bs_hits[me_idx] >= kBsTotalCells) s_bs_winner = (uint8_t)(me_idx + 1);
                    } else {
                        s_bs_shot[opp_idx][row][col] = 1;
                    }
                    if (s_bs_winner == 0) {
                        if (s_mode == PlayMode::VsAi) ai_bs_fire();
                        else s_bs_wait_pass = true;
                    }
                }
                note_refresh(false);
            }
        }
    } else if (s_view == GameView::Memory) {
        if (!is_my_turn() || s_mem_pairs >= 8) return true;
        int cell = std::min(avail_w, avail_h) / 4;
        int bw = cell * 4;
        int bx = (g_w - bw) / 2;
        int by = top_y + (avail_h - bw) / 2;
        if (x >= bx && x < bx + bw && y >= by && y < by + bw &&
            dx0 >= bx && dx0 < bx + bw && dy0 >= by && dy0 < by + bw) {
            int col = (x - bx) / cell, row = (y - by) / cell;
            int idx = row * 4 + col;
            uint8_t my_p = (s_mode == PlayMode::NearbyJoin) ? 2 : s_turn;
            if (tap_mem_card(idx, my_p)) {
                if (is_nearby) espnow_send(3, (uint8_t)idx, 0);
                note_refresh(false);
            }
        }
    }
    return true;
}

bool games_tick(void)
{
    if (s_switching_ota2 && s_switch_drawn && s_switch_target) {
        const esp_partition_t *p = s_switch_target;
        s_switching_ota2 = false;
        s_switch_target = nullptr;
        vTaskDelay(pdMS_TO_TICKS(500));
        /* P0-8: write ESP_OTA_IMG_VALID directly so bootloader never rolls back ota_1 */
        esp_err_t err = write_otadata_direct(p);
        if (err == ESP_OK) {
            esp_restart();
        } else {
            snprintf(s_notice, sizeof(s_notice), "切換 ota_1 失敗 (%s)", esp_err_to_name(err));
            return true;
        }
    }
    if (!s_open) return false;
    static int64_t s_last_lowbat_warn_us = 0;
    const int64_t now_chk = esp_timer_get_time();
    if (s_view != GameView::Hub && (s_last_lowbat_warn_us == 0 || (now_chk - s_last_lowbat_warn_us) >= 30000000LL)) {
        muse_power_t pw = muse_state_power();
        if (!pw.usb && pw.battery_mv > 0 && pw.battery_mv <= 3450) {
            s_last_lowbat_warn_us = now_chk;
            set_game_toast("電量偏低，建議插電或結束對戰");
            return true;
        }
    }
    const int64_t now = esp_timer_get_time();
    bool redraw = false;

    /* Toast expiry check (also runs in single-player modes) */
    if (s_game_toast[0] && now >= s_toast_until_us) {
        s_game_toast[0] = '\0';
        redraw = true;
    }
    if (s_view == GameView::Hub || !s_espnow_active) return redraw;

    /* Undo request timeout (12s) */
    if ((s_undo_wait_ack || (s_undo_prompt_open && (s_mode == PlayMode::NearbyHost || s_mode == PlayMode::NearbyJoin))) &&
        (now - s_undo_req_us) >= 12000000LL) {
        s_undo_wait_ack = false;
        s_undo_prompt_open = false;
        set_game_toast("悔棋請求逾時");
        redraw = true;
    }

    /* Auto-tier TX power (11 dBm battery vs 18 dBm USB/recovery) & 5-min idle radio sleep */
    const muse_power_t link_pw = muse_state_power();
    if (!link_pw.usb && s_last_activity_us > 0 && (now - s_last_activity_us) >= 300000000LL) {
        espnow_stop();
        s_espnow_idle_paused = true;
        set_game_toast("閒置省電中，點擊自動重連");
        return true;
    }
    const bool need_boost = s_peer_reconnecting || s_pending_move_retries >= 2 || s_bs_ack_retries >= 2;
    espnow_apply_tx_power(need_boost);

    /* Host beacon during initial pairing or auto-reconnect */
    if (s_mode == PlayMode::NearbyHost && !s_peer_connected && (now - s_last_beacon_us) >= 1200000LL) {
        s_last_beacon_us = now;
        espnow_send(1);
    }

    /* Unidirectional Host PING (2.5s USB / 6s battery) & 18s disconnect detection -> Auto-Reconnect */
    if (s_peer_connected) {
        const int64_t ping_iv = link_pw.usb ? 2500000LL : 6000000LL;
        if (s_mode == PlayMode::NearbyHost && (now - s_last_ping_us) >= ping_iv) {
            s_last_ping_us = now;
            espnow_send(9);
        }
        if ((now - s_last_rx_us) >= 18000000LL) {
            s_peer_connected = false;
            s_peer_reconnecting = true;
            s_bs_wait_ack = false;
            s_pending_move_active = false;
            s_last_beacon_us = 0;
            redraw = true;
        }
    }

    /* Pending MOVE ACK retry for games 1,2,3,4,6 */
    if (s_pending_move_active && s_peer_connected && (now - s_pending_move_us) >= 1500000LL) {
        if (s_pending_move_retries < 4) {
            ++s_pending_move_retries;
            s_pending_move_us = now;
            espnow_apply_tx_power(s_pending_move_retries >= 2);
            esp_now_send(s_peer_mac, reinterpret_cast<const uint8_t *>(&s_pending_move_pkt), sizeof(s_pending_move_pkt));
        } else {
            s_pending_move_active = false;
        }
    }

    if (s_view == GameView::Battleship && s_bs_wait_ack && s_peer_connected &&
        (now - s_bs_ack_sent_us) >= 2500000LL) {
        if (s_bs_ack_retries < 4) {
            ++s_bs_ack_retries;
            s_bs_ack_sent_us = now;
            espnow_apply_tx_power(s_bs_ack_retries >= 2);
            espnow_send(3, s_bs_ack_col, s_bs_ack_row);
        } else {
            s_bs_wait_ack = false;
            redraw = true;
        }
    }

    while (s_rx_tail.load(std::memory_order_acquire) != s_rx_head.load(std::memory_order_acquire)) {
        uint8_t tail = s_rx_tail.load(std::memory_order_relaxed);
        const MuseGamePkt pkt = s_rx_q[tail];
        uint8_t rx_src[6];
        memcpy(rx_src, s_rx_src_q[tail], 6);
        s_rx_tail.store((uint8_t)((tail + 1u) % kRxQueueCap), std::memory_order_release);
        if (s_peer_connected && memcmp(rx_src, s_peer_mac, 6) != 0) {
            continue;
        }
        if (pkt.msg_type != 9 && pkt.msg_type != 10) {
            muse_state_poke();
            s_last_activity_us = now;
        }
        if (pkt.game_id == (uint8_t)s_view) {
            s_last_rx_us = now;
            if (pkt.msg_type == 1 && s_mode == PlayMode::NearbyJoin && !s_peer_connected) {
                memcpy(s_peer_mac, rx_src, 6);
                esp_now_peer_info_t pi{};
                memcpy(pi.peer_addr, s_peer_mac, 6);
                pi.channel = 0;
                pi.encrypt = false;
                if (!esp_now_is_peer_exist(s_peer_mac)) esp_now_add_peer(&pi);
                bool was_reconn = s_peer_reconnecting;
                s_peer_connected = true;
                s_peer_reconnecting = false;
                s_last_peer_seq = 0;
                s_last_ping_us = now;
                espnow_send(2, was_reconn ? 1 : 0);
                if (was_reconn) set_game_toast("已自動重新連線！");
                redraw = true;
            } else if (pkt.msg_type == 2 && s_mode == PlayMode::NearbyHost && !s_peer_connected) {
                memcpy(s_peer_mac, rx_src, 6);
                esp_now_peer_info_t pi{};
                memcpy(pi.peer_addr, s_peer_mac, 6);
                pi.channel = 0;
                pi.encrypt = false;
                if (!esp_now_is_peer_exist(s_peer_mac)) esp_now_add_peer(&pi);
                bool was_reconn = s_peer_reconnecting || (pkt.x == 1);
                s_peer_connected = true;
                s_peer_reconnecting = false;
                s_last_peer_seq = 0;
                s_last_ping_us = now;
                if (!was_reconn) {
                    /* Host pushes initial synchronized RNG/deck for 2048, Minesweeper, Memory */
                    if (s_view == GameView::Game2048) espnow_send(4, 0, 0, s_2048_rng);
                    else if (s_view == GameView::Minesweeper) espnow_send(4, 0, 0, s_ms_seed);
                    else if (s_view == GameView::Memory) espnow_send(6, 0, 0, 0, s_mem_val);
                } else {
                    set_game_toast("已自動重新連線！");
                }
                redraw = true;
            } else if (pkt.msg_type == 9 && s_peer_connected) {
                espnow_send(10);
            } else if (pkt.msg_type == 10 && s_peer_connected) {
                /* PONG received, s_last_rx_us already updated */
            } else if (pkt.msg_type == 11 && s_peer_connected) {
                if (s_pending_move_active && pkt.seed == s_pending_move_pkt.seq) {
                    s_pending_move_active = false;
                }
            } else if (pkt.msg_type == 3 && s_peer_connected) {
                uint8_t opp = (s_mode == PlayMode::NearbyHost) ? 2 : 1;
                if (s_view != GameView::Battleship) {
                    espnow_send(11, 0, 0, pkt.seq);
                    if (pkt.seq == s_last_peer_seq) continue;
                    s_last_peer_seq = pkt.seq;
                }
                if (s_view == GameView::ConnectFour) {
                    if (opp == s_turn) {
                        apply_c4_move(pkt.x, opp);
                        s_preview_x = -1;
                    }
                } else if (s_view == GameView::Gomoku) {
                    if (opp == s_turn) {
                        apply_gm_move(pkt.x, pkt.y, opp);
                        s_preview_x = -1;
                        s_preview_y = -1;
                    }
                } else if (s_view == GameView::Game2048) {
                    if (opp == s_turn) {
                        if (pkt.seed) s_2048_rng = pkt.seed;
                        move_2048(pkt.x, opp);
                    }
                } else if (s_view == GameView::Minesweeper) {
                    if (opp == s_turn) {
                        if (!s_ms_placed && pkt.seed) s_ms_seed = pkt.seed;
                        tap_ms_cell(pkt.y, pkt.x, opp, false);
                    }
                } else if (s_view == GameView::Battleship) {
                    /* Opponent fired at (pkt.x, pkt.y) on my fleet s_bs_ship[0] */
                    int col = pkt.x, row = pkt.y;
                    if (col >= 0 && col < kBsN && row >= 0 && row < kBsN) {
                        if (s_bs_shot[0][row][col] != 0) {
                            /* Retransmit ACK for an already-processed shot without modifying s_turn */
                            uint8_t hit_id = s_bs_ship[0][row][col];
                            bool sunk = (hit_id != 0) && bs_ship_sunk(s_bs_ship[0], s_bs_shot[0], hit_id);
                            bool all_sunk = (s_bs_hits[1] >= kBsTotalCells);
                            uint32_t ack_flags = (uint32_t)hit_id | (sunk ? 0x100u : 0u) | (all_sunk ? 0x200u : 0u);
                            espnow_send(5, (uint8_t)col, (uint8_t)row, ack_flags);
                        } else if (s_bs_winner == 0 && opp == s_turn) {
                            uint8_t hit_id = s_bs_ship[0][row][col];
                            if (hit_id != 0) {
                                if (s_bs_shot[0][row][col] != 2) ++s_bs_hits[1];
                                s_bs_shot[0][row][col] = 2;
                            } else {
                                s_bs_shot[0][row][col] = 1;
                            }
                            bool sunk = (hit_id != 0) && bs_ship_sunk(s_bs_ship[0], s_bs_shot[0], hit_id);
                            bool all_sunk = (s_bs_hits[1] >= kBsTotalCells);
                            if (all_sunk) s_bs_winner = (s_mode == PlayMode::NearbyHost) ? 2 : 1;
                            else s_turn = (s_mode == PlayMode::NearbyHost) ? 1 : 2;
                            uint32_t ack_flags = (uint32_t)hit_id | (sunk ? 0x100u : 0u) | (all_sunk ? 0x200u : 0u);
                            espnow_send(5, (uint8_t)col, (uint8_t)row, ack_flags);
                        }
                    }
                } else if (s_view == GameView::Memory) {
                    if (opp == s_turn) {
                        tap_mem_card(pkt.x, opp);
                    }
                }
                redraw = true;
            } else if (pkt.msg_type == 4 && s_peer_connected) {
                s_last_peer_seq = 0; /* P0-13: reset seq on new game */
                s_pending_move_active = false;
                s_bs_wait_ack = false;
                s_undo_wait_ack = false;
                s_undo_prompt_open = false;
                if (s_view == GameView::Game2048) reset_2048(pkt.seed);
                else if (s_view == GameView::Minesweeper) reset_ms(pkt.seed);
                else if (s_view == GameView::Battleship) reset_bs();
                else if (s_view == GameView::Memory) reset_mem(pkt.extra);
                else if (s_view == GameView::ConnectFour || s_view == GameView::Gomoku) reset_board();
                set_game_toast("對手已開啟新局");
                redraw = true;
            } else if (pkt.msg_type == 5 && s_peer_connected && s_view == GameView::Battleship) {
                /* BS_ACK from opponent for my shot at (pkt.x, pkt.y) */
                int col = pkt.x, row = pkt.y;
                if (s_bs_wait_ack && s_bs_winner == 0 &&
                    col < kBsN && row < kBsN &&
                    col == (int)s_bs_ack_col && row == (int)s_bs_ack_row) {
                    uint8_t hit_id = (uint8_t)(pkt.seed & 0xFFu);
                    bool sunk = (pkt.seed & 0x100u) != 0;
                    bool all_sunk = (pkt.seed & 0x200u) != 0;
                    s_bs_wait_ack = false;
                    if (hit_id != 0) {
                        if (s_bs_shot[1][row][col] != 2) ++s_bs_hits[0];
                        s_bs_shot[1][row][col] = 2;
                        if (sunk) {
                            s_bs_ship[1][row][col] = 99;
                            ++s_bs_e_sunk_remote;
                        }
                    } else {
                        s_bs_shot[1][row][col] = 1;
                    }
                    if (all_sunk) s_bs_winner = (s_mode == PlayMode::NearbyHost) ? 1 : 2;
                    else s_turn = (s_mode == PlayMode::NearbyHost) ? 2 : 1;
                }
                redraw = true;
            } else if (pkt.msg_type == 6 && s_peer_connected && s_view == GameView::Memory) {
                s_last_peer_seq = 0; /* P0-13: reset seq on shuffle */
                s_pending_move_active = false;
                s_undo_wait_ack = false;
                s_undo_prompt_open = false;
                reset_mem(pkt.extra);
                redraw = true;
            } else if (pkt.msg_type == 7 && s_peer_connected) {
                /* P0-13: validate undo support, history, and opponent quota */
                const bool undo_ok = ((s_view == GameView::ConnectFour || s_view == GameView::Gomoku) && s_hist_len > 0) || (s_view == GameView::Game2048 && s_2048_hist_len > 0);
                const uint8_t opp_idx = (s_mode == PlayMode::NearbyHost) ? 1 : 0;
                if (undo_ok && s_undo_left[opp_idx] > 0) {
                    s_undo_prompt_open = true;
                    s_undo_req_us = now;
                    redraw = true;
                }
            } else if (pkt.msg_type == 8 && s_peer_connected && s_undo_wait_ack) {
                s_undo_wait_ack = false;
                if (pkt.x == 1) {
                    uint8_t my_p = (s_mode == PlayMode::NearbyHost) ? 1 : 2;
                    execute_undo_step(my_p);
                    set_game_toast("對手已同意悔棋");
                } else {
                    set_game_toast("對手拒絕了悔棋請求");
                }
                redraw = true;
            }
        }
    }
    return redraw;
}
}  // namespace muse_eink
