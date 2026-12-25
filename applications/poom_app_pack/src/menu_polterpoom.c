// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Jay Chugstein
// Built for, and on top of, the open-source POOM firmware (github.com/The-POOM/the_poom).
//
// POLTERPOOM - a ghost-hunting toy for POOM.
//
// The idea: kill the power at the breaker, clear the electronics out of the room, calibrate,
// and from then on anything the POOM hears or feels is unexplained.
//
// It opens on the title card and its theme, then SET CLOCK, then a list (UP / DOWN choose,
// A opens, B goes back; B on the list leaves PolterPoom). Nothing calibrates on its own: a tool
// that needs the room learned says so when it's opened, and A starts its calibration.
//   START HUNT   - set POOM down, a 15 s countdown, leave the room. It spends its first 3.5
//                  minutes learning the empty room, then watches alone. A presence engine weighs
//                  every clue (new signals, the Wi-Fi field moving, a breathing rhythm, POOM being
//                  moved, cold or hot spots, knocks, "answers" to its
//                  questions) and sounds a siren when it believes something is there. UP / DOWN
//                  mark a moment, A ends the hunt and opens its results. Every hunt is kept.
//                  Each hunt saves hunt_N.txt, hunt_N.csv and hunt_N.png in /polterpoom/ on the SD.
//   SPIRIT BOX   - a real sweep: steps the Wi-Fi radio across every 2.4 and 5 GHz channel
//                  (forward or reverse); static between stations, a voice fragment when a
//                  transmission breaks through, a word when enough do
//   MOTION TRAP  - a seismograph of every shake; A arms a motion trap. Every motion reading is
//                  checked (104 a second, from the chip's own memory), so a quick bump between
//                  screen updates still counts. Knocks felt through the table or floor (the
//                  motion chip's tap detector) are counted everywhere
//   LAST RESULTS - the last hunt: summary, graph and events (LEFT / RIGHT flip pages)
//   RF METER     - a needle and five lamps for radio signals (not the mains-frequency fields a
//                  K-II reads), plus the motion chip's own temperature
//   DISTANCE     - how far away each unexplained Bluetooth presence is, as the range it's most
//                  likely in (the middle of its last 5 readings, and its own transmit power when
//                  it says it)
//   SIGNALS      - live Bluetooth, Wi-Fi (2.4 + 5 GHz) and Zigbee activity
//   RF SWEEP     - raw radio energy on the 16 Zigbee channels (2405-2480 MHz) against the
//                  calibrated room; a jump of 10 dB is a spike. 384 us of listening per channel
//   WI-FI FIELD  - watches one Wi-Fi signal (CSI) for the bending caused by something moving
//                  through it; needs a Wi-Fi network nearby, and says NO WI-FI HERE without one
//   EVIDENCE     - everything caught since PolterPoom opened; saves itself to case_N.txt
//   SET CLOCK    - the POOM has no clock battery; set the time so the logs show real times
//   CALIBRATE    - three minutes of listening to every radio and keeping still; after that only
//                  NEW signals count anywhere in the app. Each channel's normal level is the
//                  busiest it got more than once, so one burst while it listens can't spoil it
//
// The radios take turns (Bluetooth 8 s, Wi-Fi 6 s, Zigbee 4 s, energy sweep 2 s) because they
// share one antenna; WI-FI FIELD, SPIRIT BOX and RF SWEEP take a radio to themselves while open.
// Each radio is switched fully off (and its memory handed back) before the next one starts, and
// leaving PolterPoom switches them all off and unmounts the SD card if PolterPoom mounted it.
//
// Temperature comes from inside the motion chip, so it settles for 10 minutes, only counts
// while the POOM has lain still for 2 minutes, and alarms on a 2 C change within a minute. The
// chip's own slow warm-up (the trend from before that minute) is taken out first.
//
// The nine LEDs show the strength of what is being picked up, in the colour of the sense
// (radio, temperature, movement, the Wi-Fi field, knocks). They only flash for a definite
// presence (the alarm), about twice a second. Every countdown blinks them once a second and
// beeps each second for its last 10.
//
// Nothing random: every alarm, light and log entry comes from something a sensor picked up.
// When two different senses fire within 8 s, that's logged as CONF and weighs heavily.
//
// It is a toy for fun: it detects radios, motion and temperature, not ghosts.

#include "menu_polterpoom.h"

/* Every on-screen string is written with snprintf into a fixed buffer sized for what fits on the
   128-pixel screen. If a number were ever impossibly large the text is simply cut short, which is
   what we want, so the compiler's "may be truncated" warning is not an error here. */
#pragma GCC diagnostic ignored "-Wformat-truncation"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "Arduboy2.h"
#include "bsp_pong.h"
#include "button_driver.h"
#include "buzzer.h"
#include "esp_attr.h"
#include "esp_gap_ble_api.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "i2c.h"
#include "input_events.h"
#include "poom_ble_scan.h"
#include "poom_imu_stream.h"
#include "poom_led_rainbow.h"
#include "poom_sbus.h"
#include "poom_scanner_core.h"
#include "poom_ui_menu.h"
#include "poom_wifi_csi.h"
#include "poom_wifi_ctrl.h"
#include "poom_wifi_scanner.h"
#include "sd_card.h"
#include "ws2812.h"

#define SPOOK_TAG "polterpoom"
#define POOM_MENU_RESUME_TOPIC "poom/menu/resume"
#define SPOOK_PRINT(tag, fmt, ...) printf("[" tag "] " fmt "\n", ##__VA_ARGS__)

#define SPOOK_STACK (6144U)
#define SPOOK_PRIO (4U)
#define SPOOK_TICK_MS (50U)

#define SPOOK_MAX_DEV (48)          /* presences tracked at once */
/* Bluetooth only listens for part of each radio round, so a presence counts as gone after 20 s */
#define SPOOK_STALE_US (20000000LL)
/* the radio round: one radio at a time (they share the antenna) */
#define SPOOK_PHASE_BLE_US (8000000LL)
#define SPOOK_PHASE_WIFI_US (6000000LL)
#define SPOOK_PHASE_ZB_US (4000000LL)
#define SPOOK_PHASE_ED_US (2000000LL)   /* the radio energy sweep takes its turn too */
#define SPOOK_HUNT_MAX_US (4LL * 3600LL * 1000000LL)   /* a hunt ends by itself after 4 hours */
#define SPOOK_CAL_US (180000000LL)  /* calibration: three minutes of listening and keeping still, long
                                       enough to hear the gear that only wakes now and then (phones
                                       syncing, cameras uploading, smart plugs checking in) */
#define SPOOK_QUICK_CAL_US (60000000LL)   /* the calibration a hand tool starts by itself: one minute */
#define SPOOK_RSSI_FAR (-95)        /* weakest signal counted */
#define SPOOK_RSSI_NEAR (-40)       /* "right next to you" */
#define SPOOK_COUNTDOWN_US (15000000LL)   /* 15 s to set POOM down and leave the room */
#define SPOOK_LOG_MAX (24)          /* evidence entries kept */
#define SPOOK_WORD_SHOW_MS (2600)   /* how long a spirit word stays on screen */
#define SPOOK_WORD_COOLDOWN_MS (3500)
#define SPOOK_LED_BRIGHT (40U)
/* the temperature alarm line. Hunting gear (REM-Pod and Mel-Meter "ATDD") alerts at +/-5 F,
   about 2.8 C; PolterPoom alarms a little earlier, at 2 C either way */
#define SPOOK_TEMP_ALARM_C (2.0f)
#define SPOOK_RIPPLES (4)
#define SPOOK_REC_N (480)
#define SPOOK_REC_BASE_MS (5000U)
#define SPOOK_REC_MARKS (24)
#define SPOOK_FIFO_LAG (10)
#define SPOOK_FIFO_SET (6)
#define SPOOK_FIFO_HZ (208)
#define SPOOK_FIFO_MAX (300)
#define SPOOK_GYRO_DPS (0.070f)
#define SPOOK_FIFO_DT (1.0f / (float)SPOOK_FIFO_HZ)
#define SPOOK_TURN_DEG (5.0f)
#define SPOOK_THUDS (4)
#define SPOOK_ED_N (16)
#define SPOOK_CH_MAX ((int)POOM_SCANNER_CORE_WIFI_CH_COUNT)
#define SPOOK_SB_LVLS (17 * 4)
#define SPOOK_BREATH_N (400)
#define SPOOK_SLIDE_BYTES ((ARDUBOY_WIDTH * ARDUBOY_HEIGHT) / 8)
#define SPOOK_TEMP_HIST (240)

typedef enum
{
    SCR_SWEEP = 0,
    SCR_STAKEOUT,
    SCR_EMF,
    SCR_SPIRIT,
    SCR_RADAR,
    SCR_SIGNALS,
    SCR_DISTURB,
    SCR_RFSWEEP,
    SCR_MOTION,
    SCR_LOG,
    SCR_CLOCK,
    SCR_COUNT
} spook_screen_t;

typedef struct
{
    uint8_t addr[6];
    bool used;
    float rssi_ema;     /* smoothed signal strength */
    float jitter;       /* how much the signal has been jumping about lately */
    int64_t first_us;
    int64_t last_us;
    uint8_t angle;      /* where it sits on the radar, 0..255 (from its address) */
    bool known;         /* it was already there when the room sweep finished */
    bool everyday;      /* a phone, watch, earbuds or tracker: always calibrated out */
    int8_t txp;         /* how strongly it says it transmits (dBm), or SPOOK_TXP_NONE */
    uint32_t fp;        /* what its advertisement looks like (survives address changes) */
    int8_t hist[5];     /* its last 5 readings (dBm), for DISTANCE */
    uint8_t hist_n;     /* how many of them there are */
    uint8_t hist_head;  /* where the next one goes */
} spook_dev_t;
#define SPOOK_TXP_NONE (127)

typedef enum
{
    RADIO_NONE = 0,
    RADIO_BLE,
    RADIO_WIFI,
    RADIO_ZB,
    RADIO_CSI,          /* the disturbance detector owns the Wi-Fi radio */
    RADIO_ED,           /* the Zigbee radio measuring raw energy on channels 11-26 */
} spook_radio_t;

typedef enum
{
    EV_EMF5 = 0,
    EV_WORD,
    EV_COLD,
    EV_ARRIVAL,
    EV_JOLT,
    EV_TRAP,
    EV_VIBE,
    EV_SIGNAL,          /* a signal that was not there when the room was swept */
    EV_DISTURB,         /* the Wi-Fi field was disturbed */
    EV_BREATH,          /* a slow, regular rhythm in the Wi-Fi field */
    EV_PRESENCE,        /* the presence engine crossed its alarm line */
    EV_ANSWER,          /* something "answered" a question */
    EV_CONFIRM,         /* two or more different senses picked something up at the same time */
    EV_KNOCK,           /* the motion chip felt taps while the POOM lay still */
    EV_RFSPIKE,         /* raw radio energy jumped on a channel, well above the calibrated room */
    EV_MARK,            /* you pressed UP / DOWN during a hunt: "I heard / saw something" */
    EV_OBJECT,          /* no longer used; kept so old hunt files still read */
    EV_NOTE,            /* something worth writing down that isn't a detection */
    EV_HUMAN,           /* the signs of a living person lined up: left out of the score */
    EV_TURN,            /* the gyroscope detected a turn or tilt */
    EV_STEPS,           /* four evenly spaced floor thuds */
    EV_COUNT
} spook_ev_type_t;

typedef struct
{
    uint32_t t_ms;      /* time since the hunt began */
    uint8_t type;
    char text[14];
} spook_ev_t;

typedef struct
{
    int64_t t0;
    uint8_t col;
} spook_ripple_t;

typedef struct
{
    uint8_t pres;
    int8_t temp;
    uint8_t rf;
    uint8_t move;
    uint8_t field;
    uint8_t knock;
    uint16_t flags;
} spook_rec_t;

typedef struct
{
    uint32_t prev[SPOOK_CH_MAX];
    float base[SPOOK_CH_MAX];
    float rate[SPOOK_CH_MAX];
    uint16_t top[SPOOK_CH_MAX][2];
    int count;
} spook_chans_t;

typedef struct
{
    char let[12];
    int nlet;
    int pass_steps;
    bool finish;
} spook_sb_dec_t;

typedef struct
{
    TaskHandle_t task;
    bool active;
    bool buttons_subscribed;
    spook_dev_t dev[SPOOK_MAX_DEV];
    spook_dev_t dev_snapshot[SPOOK_MAX_DEV];
    spook_ev_t log[SPOOK_LOG_MAX];
    float sb_lp[2][36];
    float lfb[PIN_NUM_LEDS][3];
    spook_ripple_t ripples[SPOOK_RIPPLES];
    spook_rec_t rec[SPOOK_REC_N];
    spook_ev_t rec_marks[SPOOK_REC_MARKS];
    float fifo_ring[SPOOK_FIFO_LAG][3];
    int16_t fifo_set[SPOOK_FIFO_SET];
    bool fifo_gyro;
    int8_t fifo_burst;
    uint8_t ctrl7_was;
    bool ctrl7_saved;
    uint8_t ctrl2_was;
    uint8_t ctrl8_was;
    bool ctrl28_saved;
    float gy_bias[3];
    float gy_sum[3];
    float gy_lo[3];
    float gy_hi[3];
    int gy_win_n;
    bool gy_ready;
    bool grav_set;
    float gy_ang[3];
    float gy_fast[3];
    float grav[3];
    uint32_t vib_n;
    float vib_mean;
    float vib_floor;
    int64_t thud[SPOOK_THUDS];
    int thud_n;
    bool vib_init;
    int8_t ed_now[SPOOK_ED_N];
    float ed_base[SPOOK_ED_N];
    float ed_peak[SPOOK_ED_N];
    int8_t ed_sec[SPOOK_ED_N];
    int8_t ed_top[SPOOK_ED_N][2];
    spook_chans_t wifi_ch;
    spook_chans_t zb_ch;
    float sb_hist[SPOOK_CH_MAX * SPOOK_SB_LVLS];
    uint8_t breath[SPOOK_BREATH_N];
    uint8_t slide_from[SPOOK_SLIDE_BYTES];
    int16_t temp_hist[SPOOK_TEMP_HIST];

    volatile uint16_t arrivals;
    volatile float ble_kick;
    volatile uint16_t everyday_seen;
    volatile uint16_t everyday_new;
    bool human_active;
    bool learning;
    int64_t self_noise_until_us;
    int cd_shown;
    int hunt_human;
    float temp_dev;
    float temp_thr;
    int temp_state;
    int64_t temp_settle_end_us;
    int64_t handled_us;
    bool tap_ok;
    volatile int64_t button_us;
    int knocks_total;
    volatile float known_jump;
    volatile bool sweeping;
    volatile bool baseline_set;
    volatile int nav_delta;
    volatile int updown_delta;
    volatile bool a_pressed;
    volatile bool back_pressed;
    ws2812_strip_t strip;
    bool strip_ok;
    bool rainbow_was_running;
    int led_shown;
    int log_count;
    int64_t start_us;
    char saved_msg[22];
    int64_t saved_until_us;
    bool sb_lp_ready;
    char hunt_path[48];
    bool hunt_no_sd;
    uint8_t save_err;
    bool save_gap;
    int64_t save_retry_us;
    uint8_t save_seen;
    int hunt_n;
    int hunt_counts[6];
    int hunt_alarms;
    int hunt_answers;
    int hunt_questions;
    int hunt_quiet_hits;
    float hunt_peak;
    uint32_t hunt_peak_ms;
    uint32_t hunt_start_ms;
    uint32_t hunt_len_ms;
    int chirp_class;
    int hunt_agree3;
    float hunt_max_temp;
    float hunt_max_temp_signed;
    int hunt_max_rf_db;
    int hunt_max_act;
    uint32_t hunt_hot_ms;
    int64_t sense_last_us[5];
    float confirm_boost;
    int64_t confirm_ready_us;
    int confirm_count;
    bool rec_on;
    bool clock_known;
    bool date_made_up;
    int64_t clock_at_start_s;
    char case_path[48];
    int64_t case_retry_us;
    int rec_n;
    uint32_t rec_spc;
    uint32_t rec_k;
    spook_rec_t rec_cur;
    bool rec_cur_any;
    int rec_knocks_seen;
    char rec_csv[48];
    int rec_mark_n;
    bool hunt_rebuilt;
    uint32_t frame;
    uint8_t *png_band;
    int png_y0;
    uint32_t png_crc;
    poom_ui_frame_t ui;
    int sb_fails;
    bool sb_gave_up;
    int sb_fail_kb;
    int heap_open_kb;
    int sb_fail_code;
    spook_radio_t radio;
    esp_err_t radio_last_err;
    bool fifo_ok;
    int fifo_ring_n;
    int fifo_ring_head;
    bool ed_have_base;
    int ed_excess;
    bool ed_pending;
    int64_t ed_sec_end_us;
    poom_wifi_csi_t *csi;
    int csi_pick;
    int csi_fail;
    int csi_fail_kb;
    TaskHandle_t csi_worker;
    bool csi_worker_done;
    bool csi_worker_cancel;
    int csi_worker_result;
    int8_t csi_worker_rssi;
    uint8_t csi_worker_channel;
    QueueHandle_t input_queue;
    float *sb_hist_ptr;
    float sb_hist_total;
    int breath_head;
    int breath_count;
    spook_sb_dec_t sb_dec;
    poom_scanner_core_wifi_stats_t wifi_stats;
    poom_scanner_core_ieee802154_stats_t zb_stats;
    poom_scanner_core_wifi_stats_t spirit_wifi_stats;

    float emf_pos;
    float emf_vel;
    int emf_last_lamps;
    uint32_t emf_lamp_flare_frame;
    float spirit_marker;
    char spirit_last_word[14];
    uint32_t spirit_word_frame;
    char spirit_odds_lbl[14];
    int radar_last_n;
    uint32_t radar_ripple_frame;
    int log_last_count;
    uint32_t log_slide_frame;
    uint32_t sweep_result_frame;
    int sweep_shown;
    float signals_shown[3];
    float signals_peak[3];
    char belief_text[32];
    int stakeout_last_count;
    uint32_t stakeout_count_frame;
    float stakeout_shown_belief;
    int64_t spirit_retry_us;
    int64_t button_last_hold_us;
    bool no_motion;
    int8_t radio_warn_kind;
    int64_t radio_warn_until_us;
    uint8_t csi_bssid[6];
    uint8_t csi_channel;
    int8_t csi_rssi;
    bool csi_have;
    bool csi_phone;
    bool csi_recheck;
} spook_session_t;

typedef struct
{
    uint8_t button;
    uint8_t event;
} spook_input_event_t;

static spook_session_t *s_session;

/* These objects must stay in internal RAM.  portMUX_TYPE is used by critical
 * sections, and the energy-detect callback is IRAM code; neither may rely on
 * data allocated in external PSRAM while the flash cache is unavailable. */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile int8_t s_ed_power;
static volatile bool s_ed_done;
static uint32_t s_ed_trace_pass;
/* Kept in internal RAM so the input callback can reject events while the task is
 * tearing down radios/SD and before the PSRAM session is released. */
static volatile bool s_input_enabled;

/* ---- shared state ------------------------------------------------------ */

#define s_active (s_session->active)
#define s_ui (s_session->ui)
#define s_hdr_title (s_session->ui.title)
#define s_hdr_dot (s_session->ui.page)
#define s_hdr_right (s_session->ui.right)
#define s_ctl_ud (s_session->ui.control_ud)
#define s_ctl_a (s_session->ui.control_a)
#define s_ctl_b (s_session->ui.control_b)
#define s_slide_from (s_session->slide_from)
#define s_task (s_session->task)
#define s_buttons_subscribed (s_session->buttons_subscribed)
#define s_dev (s_session->dev)
#define s_dev_snapshot (s_session->dev_snapshot)
#define s_arrivals (s_session->arrivals)
#define s_ble_kick (s_session->ble_kick)
#define s_everyday_seen (s_session->everyday_seen)
#define s_everyday_new (s_session->everyday_new)
/* HUMAN LIKELY: while true, what's picked up is put down to a living person (you, someone else,
   a pet) and left out of the presence engine, the alarm and the encounter score */
#define s_human_active (s_session->human_active)
/* POOM is learning what's normal: CALIBRATE, a hunt's countdown, or a hunt's learning time.
   Nothing it hears then is evidence: no log entries, no presence, no alarm. */
#define s_learning (s_session->learning)
/* POOM's own sounds shake its case a little. While it's making one, and for a quarter second
   after, the motion chip (knocks, shake) is not listened to, so POOM can never detect itself. */
#define s_self_noise_until_us (s_session->self_noise_until_us)
static void spook_tone_(uint32_t freq_hz, uint32_t duration_ms)
{
    buzzer_tone(freq_hz, duration_ms);
    const int64_t until = esp_timer_get_time() + (int64_t)(duration_ms + 250U) * 1000LL;
    s_self_noise_until_us = (until > s_self_noise_until_us) ? until : s_self_noise_until_us;
}
/* Every countdown, anywhere: a short beep each second for its last 10 seconds (a higher one for
   the last 3), and the lights blink once each second the whole way down. */
#define s_cd_shown (s_session->cd_shown)
static void spook_countdown_beep_(int secs_left)
{
    if (secs_left == s_cd_shown)
    {
        return;
    }
    s_cd_shown = secs_left;
    if ((secs_left >= 1) && (secs_left <= 10))
    {
        spook_tone_((secs_left <= 3) ? 1568U : 1175U, 60U);
    }
}
#define s_hunt_human (s_session->hunt_human)
#define s_temp_dev (s_session->temp_dev)
#define s_temp_thr (s_session->temp_thr)

/* The thermometer is inside the motion chip, so it reads the chip, not the air: it lags, and it
   warms with the radios and in your hand. So, like the REM-Pod manual advises, it settles for
   10 minutes first, it only judges while the POOM has been lying still for 2 minutes, and it
   alarms on a quick change (2 C within a minute), not slow drift. */
#define SPOOK_TEMP_SETTLE_US (600000000LL)   /* 10 minutes */
#define SPOOK_TEMP_STILL_US (120000000LL)    /* 2 minutes still after it was handled */
#define SPOOK_TEMP_WINDOW_S (60)             /* "within a minute" */
#define s_temp_hist (s_session->temp_hist)
#define s_temp_state (s_session->temp_state)
#define s_temp_settle_end_us (s_session->temp_settle_end_us)
#define s_handled_us (s_session->handled_us)

/* Knocks: the motion chip's own tap detector, read while the POOM lies on a floor or table. */
#define SPOOK_LSM_ADDR (0x6BU)
#define SPOOK_KNOCK_GAP_US (1500000LL)       /* knocks closer than this are one group ("KNOCK x3") */
#define s_tap_ok (s_session->tap_ok)
#define s_button_us (s_session->button_us)
#define s_knocks_total (s_session->knocks_total)
#define s_known_jump (s_session->known_jump)
#define s_sweeping (s_session->sweeping)
#define s_baseline_set (s_session->baseline_set)
#define s_nav_delta (s_session->nav_delta)
#define s_updown_delta (s_session->updown_delta)
#define s_a_pressed (s_session->a_pressed)
#define s_back_pressed (s_session->back_pressed)
#define s_strip (s_session->strip)
#define s_strip_ok (s_session->strip_ok)
#define s_rainbow_was_running (s_session->rainbow_was_running)
#define s_led_shown (s_session->led_shown)
#define s_log (s_session->log)
#define s_log_count (s_session->log_count)
#define s_start_us (s_session->start_us)
#define s_saved_msg (s_session->saved_msg)
#define s_saved_until_us (s_session->saved_until_us)

/* The spirit box's vocabulary: home, church and cemetery words, the most common American and
   Canadian first names of the last hundred years, short phrases, and (below) the numbers 1 to
   100 and every year from 1026 to 2026. Nothing picks from it at random: letters come from real
   radio readings, and the word shown is the one those letters spell, or the nearest one to
   them. Up to 9 characters each, so a word with its "?" still fits across the screen. */
static const char *const s_words[] = {
    "NOT ALONE", "GET OUT", "HELP ME", "COME HERE", "GO AWAY", "SEE YOU", "OLD HOUSE", "FREE ME", "FIND ME",
    "HEAR ME", "SEE ME", "LEAVE NOW", "GO HOME", "STAY AWAY", "I AM HERE", "WHO ARE U", "LOOK UP",
    "LOOK DOWN", "BEHIND U", "IM COLD", "IM LOST", "I SEE YOU", "GOOD BYE", "GOODBYE", "NOT YET", "TOO LATE",
    "DONT GO", "WAKE UP", "PRAY", "REST", "IN PEACE", "RIP", "LET GO", "MOVE ON", "CROSS", "NO ONE",
    "SOMEONE", "SOMETHING", "NOBODY", "HELLO", "LEAVE", "HELP", "COLD", "HERE", "BEHIND", "NAME", "WHO",
    "DARK", "STAY", "GO", "MINE", "WAIT", "LISTEN", "DOOR", "WATER", "ATTIC", "BASEMENT", "UPSTAIRS", "LOST",
    "HOME", "SORRY", "YES", "NO", "MAYBE", "RUN", "HIDE", "FRIEND", "CANDLE", "MIRROR", "CLOCK", "TIRED",
    "FOLLOW", "ANSWER", "WHY", "OUTSIDE", "SLEEP", "TOUCH", "DANCE", "GHOST", "SPIRIT", "SOUL", "SHADOW",
    "DEMON", "ANGEL", "DEVIL", "HEAVEN", "HELL", "GRAVE", "TOMB", "CRYPT", "COFFIN", "CASKET", "CEMETERY",
    "GRAVEYARD", "FUNERAL", "BURIAL", "BURIED", "BONES", "SKULL", "SKELETON", "CORPSE", "BODY", "BLOOD",
    "DEATH", "DEAD", "DYING", "DIED", "DIE", "KILL", "KILLED", "MURDER", "MURDERED", "HANGED", "DROWNED",
    "BURNED", "FIRE", "SMOKE", "ASH", "ASHES", "DUST", "CHURCH", "CHAPEL", "ALTAR", "PRAYER", "PRAYERS",
    "PRIEST", "BIBLE", "HOLY", "AMEN", "SIN", "SINNER", "EVIL", "WICKED", "CURSE", "CURSED", "HAUNT",
    "HAUNTED", "HAUNTING", "SPOOK", "PHANTOM", "WRAITH", "GHOUL", "BANSHEE", "ENTITY", "PRESENCE", "ENERGY",
    "VISION", "DREAM", "DREAMS", "NIGHTMARE", "SCREAM", "SCREAMED", "WHISPER", "WHISPERS", "VOICE", "VOICES",
    "SOUND", "NOISE", "KNOCK", "KNOCKING", "TAP", "BANG", "FOOTSTEPS", "STEPS", "STAIRS", "HALLWAY", "HALL",
    "ROOM", "BEDROOM", "KITCHEN", "CELLAR", "CLOSET", "WINDOW", "WINDOWS", "WALL", "WALLS", "FLOOR",
    "CEILING", "ROOF", "CHIMNEY", "PORCH", "YARD", "GARDEN", "BARN", "SHED", "FIELD", "WOODS", "FOREST",
    "TREE", "TREES", "RIVER", "LAKE", "POND", "WELL", "BRIDGE", "ROAD", "PATH", "GATE", "FENCE", "HILL",
    "MOUNTAIN", "VALLEY", "CAVE", "TUNNEL", "MOTHER", "FATHER", "MOM", "DAD", "MAMA", "PAPA", "MOMMY",
    "DADDY", "SON", "DAUGHTER", "BROTHER", "SISTER", "BABY", "CHILD", "CHILDREN", "KID", "KIDS", "BOY",
    "GIRL", "MAN", "WOMAN", "LADY", "SIR", "MADAM", "HUSBAND", "WIFE", "UNCLE", "AUNT", "GRANDMA", "GRANDPA",
    "GRANNY", "COUSIN", "NEPHEW", "NIECE", "FAMILY", "FRIENDS", "NEIGHBOR", "STRANGER", "DOCTOR", "NURSE",
    "SOLDIER", "CAPTAIN", "SAILOR", "FARMER", "MINER", "TEACHER", "MAID", "SERVANT", "MASTER", "KING",
    "QUEEN", "PRINCE", "PRINCESS", "LORD", "KNIGHT", "BISHOP", "MONK", "NUN", "WITCH", "WIZARD", "COME",
    "AWAY", "GET", "OUT", "NOW", "STOP", "ME", "HEAR", "SEE", "FIND", "FREE", "LET", "NOT", "ALONE", "WITH",
    "YOU", "ABOVE", "BELOW", "INSIDE", "OVER", "THERE", "RIGHT", "ARE", "WHERE", "AM", "WHAT", "YEAR",
    "HOT", "WARM", "FREEZING", "BURNING", "WET", "DRY", "OLD", "NEW", "YOUNG", "LITTLE", "BIG", "SMALL",
    "TALL", "SHORT", "HEAVY", "LIGHT", "BRIGHT", "BLACK", "WHITE", "RED", "BLUE", "GREEN", "YELLOW", "GRAY",
    "GREY", "BROWN", "PINK", "PURPLE", "GOLD", "SILVER", "ORANGE", "HAPPY", "SAD", "ANGRY", "AFRAID",
    "SCARED", "LONELY", "CRY", "CRYING", "TEARS", "LAUGH", "LAUGHING", "SMILE", "PAIN", "HURT", "SICK", "ILL",
    "FEVER", "WEAK", "STRONG", "BRAVE", "QUIET", "LOUD", "SOFT", "HARD", "SHARP", "GENTLE", "KIND", "MEAN",
    "CRUEL", "FOUND", "TRAPPED", "STUCK", "SAFE", "DANGER", "ONE", "TWO", "THREE", "FOUR", "FIVE", "SIX",
    "SEVEN", "EIGHT", "NINE", "TEN", "ELEVEN", "TWELVE", "TWENTY", "THIRTY", "HUNDRED", "THOUSAND", "FIRST",
    "SECOND", "THIRD", "LAST", "MONDAY", "TUESDAY", "WEDNESDAY", "THURSDAY", "FRIDAY", "SATURDAY", "SUNDAY",
    "JANUARY", "FEBRUARY", "MARCH", "APRIL", "MAY", "JUNE", "JULY", "AUGUST", "SEPTEMBER", "OCTOBER",
    "NOVEMBER", "DECEMBER", "SPRING", "SUMMER", "AUTUMN", "FALL", "WINTER", "MORNING", "NOON", "EVENING",
    "NIGHT", "MIDNIGHT", "TODAY", "TONIGHT", "TOMORROW", "YESTERDAY", "SOON", "LATER", "NEVER", "ALWAYS",
    "FOREVER", "AGAIN", "BEFORE", "AFTER", "THEN", "LONG", "AGO", "YEARS", "MONTH", "WEEK", "DAY", "DAYS",
    "HOUR", "MINUTE", "TIME", "NORTH", "SOUTH", "EAST", "WEST", "LEFT", "UP", "DOWN", "NEAR", "FAR", "CLOSE",
    "ABLE", "ABOUT", "ACCEPT", "ACCIDENT", "ACHE", "ACROSS", "ACT", "ADD", "AGAINST", "AGE", "AGREE", "AIR",
    "ALARM", "ALIVE", "ALL", "ALLOW", "ALMOST", "ALONG", "ALREADY", "ALSO", "AMONG", "ANCHOR", "ANGER",
    "ANIMAL", "ANKLE", "ANOTHER", "ANY", "ANYONE", "APPLE", "APRON", "ARM", "ARMY", "AROUND", "ARRIVE",
    "ARROW", "ART", "ASK", "ASLEEP", "AWAKE", "AWARD", "AXE", "BACK", "BAD", "BAG", "BAKE", "BALL", "BAND",
    "BANK", "BARE", "BARK", "BARREL", "BASKET", "BATH", "BATHE", "BATTLE", "BEACH", "BEAD", "BEAM", "BEAN",
    "BEAR", "BEARD", "BEAST", "BEAT", "BED", "BEE", "BEEF", "BELL", "BELLY", "BELT", "BENCH", "BEND",
    "BESIDE", "BEST", "BETTER", "BETWEEN", "BIRD", "BIRTH", "BITE", "BITTER", "BLADE", "BLAME", "BLANKET",
    "BLEED", "BLIND", "BLOCK", "BLOOM", "BLOW", "BOARD", "BOAT", "BOLD", "BOLT", "BOMB", "BONE", "BOOK",
    "BOOT", "BORDER", "BORN", "BORROW", "BOSS", "BOTH", "BOTTLE", "BOTTOM", "BOW", "BOWL", "BOX", "BRAIN",
    "BRANCH", "BREAD", "BREAK", "BREATH", "BREATHE", "BRICK", "BRIDE", "BRING", "BROKE", "BROKEN", "BROOM",
    "BRUSH", "BUCKET", "BUILD", "BULL", "BULLET", "BUMP", "BUNCH", "BURN", "BURST", "BURY", "BUSH", "BUSY",
    "BUTTER", "BUTTON", "BUY", "CABIN", "CAGE", "CAKE", "CALL", "CALM", "CAMP", "CAN", "CANNON", "CAP",
    "CARD", "CARE", "CAREFUL", "CARRY", "CART", "CASE", "CASTLE", "CAT", "CATCH", "CATTLE", "CAUSE", "CHAIN",
    "CHAIR", "CHALK", "CHANCE", "CHANGE", "CHARGE", "CHASE", "CHEAP", "CHECK", "CHEEK", "CHEESE", "CHEST",
    "CHICKEN", "CHIEF", "CHILL", "CHIN", "CHOKE", "CHOOSE", "CHOP", "CIRCLE", "CITY", "CLAIM", "CLAY",
    "CLEAN", "CLEAR", "CLIMB", "CLOAK", "CLOTH", "CLOUD", "COAL", "COAT", "COIN", "COLLAR", "COLOR", "COMB",
    "COMFORT", "COOK", "COOL", "COPPER", "CORD", "CORN", "CORNER", "COST", "COTTON", "COUGH", "COUNT",
    "COUNTRY", "COURSE", "COVER", "COW", "CRACK", "CRADLE", "CRASH", "CRAWL", "CRAZY", "CREAM", "CREEK",
    "CREEP", "CRIB", "CROW", "CROWD", "CROWN", "CRUSH", "CRUST", "CUP", "CURE", "CURTAIN", "CUT", "DAMP",
    "DARE", "DAWN", "DEAL", "DEAR", "DEBT", "DEEP", "DEER", "DELAY", "DEN", "DESK", "DIG", "DINNER", "DIRT",
    "DIRTY", "DISH", "DITCH", "DIVE", "DOCK", "DOG", "DOLL", "DOLLAR", "DONKEY", "DOUBT", "DOVE", "DRAG",
    "DRAIN", "DRAW", "DRAWER", "DRESS", "DRIFT", "DRINK", "DRIP", "DRIVE", "DROP", "DRUM", "DUCK", "DULL",
    "DUSK", "DUTY", "EAGLE", "EAR", "EARLY", "EARN", "EARTH", "EASE", "EAT", "EDGE", "EGG", "ELBOW", "EMPTY",
    "END", "ENEMY", "ENOUGH", "ENTER", "ESCAPE", "EVEN", "EVER", "EVERY", "EXIT", "EYE", "EYES", "FACE",
    "FAIL", "FAINT", "FAIR", "FAITH", "FAKE", "FALSE", "FAME", "FAN", "FARM", "FAST", "FAT", "FATE", "FAULT",
    "FEAR", "FEAST", "FEATHER", "FEED", "FEEL", "FEET", "FELL", "FELLOW", "FEW", "FIGHT", "FILL", "FINE",
    "FINGER", "FINISH", "FISH", "FIST", "FIT", "FIX", "FLAG", "FLAME", "FLASH", "FLAT", "FLESH", "FLIGHT",
    "FLOAT", "FLOCK", "FLOOD", "FLOUR", "FLOW", "FLOWER", "FLY", "FOG", "FOLD", "FOOD", "FOOL", "FOOT",
    "FORCE", "FORGET", "FORGIVE", "FORK", "FORT", "FORTUNE", "FOX", "FRAME", "FREEZE", "FRESH", "FROG",
    "FRONT", "FROST", "FRUIT", "FULL", "FUN", "FUR", "GAME", "GAS", "GATHER", "GIFT", "GIVE", "GLAD", "GLASS",
    "GLOVE", "GLOW", "GOAT", "GOD", "GONE", "GOOD", "GOOSE", "GRAB", "GRACE", "GRAIN", "GRASS", "GRIEF",
    "GRIN", "GRIP", "GROAN", "GROUND", "GROW", "GROWL", "GUARD", "GUESS", "GUEST", "GUIDE", "GUILT", "GUILTY",
    "GUN", "HAIR", "HALF", "HAMMER", "HAND", "HANG", "HAPPEN", "HARM", "HARVEST", "HAT", "HATE", "HAVE",
    "HAWK", "HEAD", "HEAL", "HEALTH", "HEAP", "HEART", "HEAT", "HEEL", "HEN", "HERD", "HERO", "HIDDEN",
    "HIGH", "HOLD", "HOLE", "HOLLOW", "HONEY", "HOOK", "HOPE", "HORN", "HORSE", "HOSE", "HOST", "HOUSE",
    "HOWL", "HUG", "HUMAN", "HUNGER", "HUNGRY", "HUNT", "HUNTER", "HURRY", "ICE", "IDEA", "INCH", "INK",
    "INN", "IRON", "ISLAND", "ITCH", "JAIL", "JAR", "JAW", "JEWEL", "JOB", "JOIN", "JOKE", "JOURNEY", "JOY",
    "JUDGE", "JUG", "JUICE", "JUMP", "KEEP", "KETTLE", "KEY", "KICK", "KISS", "KITTEN", "KNEE", "KNEEL",
    "KNIFE", "KNOT", "KNOW", "LADDER", "LAMB", "LAMP", "LAND", "LANE", "LANGUAGE", "LANTERN", "LARGE", "LATE",
    "LAW", "LAY", "LEAD", "LEAF", "LEAN", "LEARN", "LEAST", "LEATHER", "LEG", "LEMON", "LEND", "LESSON",
    "LETTER", "LIAR", "LIE", "LIFE", "LIFT", "LILY", "LIMB", "LINE", "LIP", "LIST", "LIVE", "LOAD", "LOAF",
    "LOCK", "LOCKET", "LOG", "LOOK", "LOOSE", "LOSE", "LOSS", "LOVE", "LOW", "LUCK", "LUCKY", "LUNG", "MAD",
    "MAIL", "MAKE", "MARK", "MARKET", "MARRY", "MASK", "MATCH", "MEAL", "MEAT", "MEET", "MELT", "MEND",
    "MESS", "METAL", "MIDDLE", "MILK", "MILL", "MIND", "MISS", "MIST", "MISTAKE", "MOAN", "MONEY", "MOON",
    "MOSS", "MOTH", "MOTION", "MOUSE", "MOUTH", "MOVE", "MUD", "MULE", "MUSIC", "NAIL", "NARROW", "NASTY",
    "NECK", "NEED", "NEEDLE", "NEST", "NET", "NEWS", "NICE", "NONE", "NOSE", "NOTE", "NOTHING", "NOTICE",
    "NUMBER", "OAK", "OATH", "OBEY", "OCEAN", "ODD", "OFFER", "OIL", "OPEN", "ORDER", "OVEN", "OWE", "OWL",
    "OWN", "PACK", "PAGE", "PAID", "PAIL", "PAINT", "PAIR", "PALE", "PAN", "PAPER", "PARENT", "PARK", "PART",
    "PARTY", "PASS", "PAST", "PAW", "PAY", "PEACE", "PEARL", "PEN", "PENCIL", "PEOPLE", "PET", "PIANO",
    "PICK", "PICTURE", "PIE", "PIECE", "PIG", "PILE", "PILLOW", "PIN", "PINE", "PIPE", "PIT", "PITY", "PLACE",
    "PLAIN", "PLAN", "PLANT", "PLATE", "PLAY", "PLEASE", "PLOW", "POCKET", "POEM", "POINT", "POISON", "POLE",
    "POOR", "POT", "POTATO", "POUR", "POWDER", "POWER", "PRESS", "PRICE", "PRIDE", "PRINT", "PRISON", "PRIZE",
    "PROMISE", "PROOF", "PROUD", "PULL", "PUMP", "PUNISH", "PUPIL", "PUSH", "QUARREL", "QUESTION", "QUICK",
    "QUILT", "RABBIT", "RACE", "RAG", "RAIN", "RAISE", "RAT", "RAVEN", "REACH", "READ", "READY", "REASON",
    "REMEMBER", "RENT", "RETURN", "RICH", "RIDE", "RING", "RISE", "RISK", "ROAR", "ROB", "ROCK", "ROPE",
    "ROSE", "ROT", "ROTTEN", "ROUGH", "ROUND", "ROW", "RUB", "RUG", "RUIN", "RULE", "RUSH", "RUST", "SACK",
    "SADDLE", "SAIL", "SALT", "SAME", "SAND", "SAVE", "SAW", "SAY", "SCAR", "SCHOOL", "SCISSORS", "SEA",
    "SEAT", "SECRET", "SEED", "SELL", "SEND", "SENSE", "SEW", "SHADE", "SHAKE", "SHAME", "SHAPE", "SHARE",
    "SHEEP", "SHEET", "SHELF", "SHELL", "SHINE", "SHIP", "SHIRT", "SHOE", "SHOOT", "SHOP", "SHORE", "SHOT",
    "SHOUT", "SHOVEL", "SHOW", "SHUT", "SIDE", "SIGHT", "SIGN", "SILENCE", "SILK", "SING", "SINK", "SIT",
    "SKIN", "SKIRT", "SKY", "SLEEVE", "SLIP", "SLOW", "SMELL", "SNAKE", "SNOW", "SOAP", "SOCK", "SORROW",
    "SOUP", "SOUR", "SPADE", "SPARK", "SPEAK", "SPELL", "SPEND", "SPIDER", "SPILL", "SPIN", "SPOON", "SPOT",
    "SPREAD", "STAB", "STABLE", "STAIN", "STAMP", "STAND", "STAR", "STARE", "START", "STARVE", "STEAL",
    "STEAM", "STEEL", "STICK", "STING", "STINK", "STIR", "STONE", "STOOL", "STORM", "STORY", "STOVE", "STRAW",
    "STREAM", "STREET", "STRING", "SUGAR", "SUIT", "SUN", "SUPPER", "SWALLOW", "SWAMP", "SWEAR", "SWEAT",
    "SWEEP", "SWEET", "SWIM", "SWORD", "TABLE", "TAIL", "TAKE", "TALK", "TEA", "TEACH", "TEAR", "TEETH",
    "TELL", "TENT", "TEST", "THANK", "THIEF", "THIN", "THING", "THINK", "THIRST", "THORN", "THREAD", "THROAT",
    "THRONE", "THROW", "THUMB", "THUNDER", "TICKET", "TIE", "TIGER", "TIGHT", "TIN", "TINY", "TOE", "TONGUE",
    "TOOL", "TOOTH", "TOP", "TORCH", "TOWEL", "TOWER", "TOWN", "TOY", "TRACK", "TRADE", "TRAIN", "TRAP",
    "TRAVEL", "TRAY", "TREAT", "TRICK", "TROUBLE", "TRUCK", "TRUE", "TRUNK", "TRUST", "TRUTH", "TRY", "TUB",
    "TURN", "TWIN", "UGLY", "UMBRELLA", "UNDER", "UNLOCK", "UNTIL", "UPSET", "URGE", "USE", "VASE", "VEIL",
    "VEIN", "VILLAGE", "VINE", "VIOLIN", "VISIT", "VOTE", "WAGON", "WAIST", "WAKE", "WALK", "WANT", "WAR",
    "WASH", "WASTE", "WATCH", "WAVE", "WAX", "WEAPON", "WEAR", "WEATHER", "WEDDING", "WEEP", "WEIGHT",
    "WHEEL", "WHIP", "WHISTLE", "WIDE", "WILD", "WILL", "WIN", "WIND", "WINE", "WING", "WISH", "WOLF", "WOOD",
    "WOOL", "WORD", "WORK", "WORLD", "WORM", "WORRY", "WOUND", "WRAP", "WRECK", "WRIST", "WRITE", "WRONG",
    "YELL", "ANNA", "MARY", "JOHN", "JAMES", "WILLIAM", "GEORGE", "THOMAS", "HENRY", "CHARLES", "EDWARD",
    "ROBERT", "JOSEPH", "SAMUEL", "DANIEL", "PETER", "PAUL", "DAVID", "MICHAEL", "RICHARD", "ARTHUR",
    "ALBERT", "FRANK", "HARRY", "JACK", "JACOB", "ISAAC", "ABRAHAM", "ELIJAH", "WALTER", "FREDERICK", "LEWIS",
    "LOUIS", "OLIVER", "OSCAR", "ERNEST", "HERBERT", "ALFRED", "HUGH", "SIMON", "MARTIN", "LUKE", "MATTHEW",
    "ANDREW", "PHILIP", "STEPHEN", "TIMOTHY", "BENJAMIN", "NATHAN", "CALEB", "ELIAS", "SILAS", "JONAH",
    "NOAH", "ADAM", "ELI", "EVE", "SARAH", "RUTH", "ESTHER", "RACHEL", "REBECCA", "HANNAH", "ABIGAIL",
    "ELIZABETH", "MARGARET", "CATHERINE", "KATHERINE", "ALICE", "EMMA", "EMILY", "CLARA", "ELLA", "ELLEN",
    "VIOLET", "IVY", "HAZEL", "RUBY", "EDITH", "ETHEL", "FLORENCE", "AGNES", "MARTHA", "HELEN", "JANE",
    "SUSAN", "LUCY", "ANNIE", "BESSIE", "BETTY", "DOROTHY", "IRENE", "MABEL", "MINNIE", "NELLIE", "HATTIE",
    "SOPHIA", "OLIVIA", "CHARLOTTE", "AMELIA", "EVELYN", "HARRIET", "BEATRICE", "ELEANOR", "JOSEPHINE",
    "LOUISA", "MATILDA", "VICTORIA", "CORA", "ADA", "IDA", "IRIS", "NORA", "VERA", "MOLLY", "POLLY", "SALLY",
    "DAISY", "FRANCES", "LAURA", "JULIA", "MILDRED", "GERTRUDE", "MYRTLE", "BERTHA", "ELIZA", "THELMA",
    "LILLIAN", "MARIE", "MARIA", "ANNE", "SOFA", "COUCH", "ARMCHAIR", "ROCKER", "RECLINER", "OTTOMAN",
    "CUSHION", "CARPET", "DOORMAT", "CURTAINS", "DRAPES", "BLINDS", "SHUTTER", "SHUTTERS", "LAMPSHADE",
    "BULB", "FIREPLACE", "MANTEL", "HEARTH", "POKER", "FIREWOOD", "FRIDGE", "FREEZER", "ICEBOX", "FAUCET",
    "TEAPOT", "TEACUP", "SAUCER", "MUG", "PLATTER", "LADLE", "SKILLET", "GRIDDLE", "TOASTER", "BLENDER",
    "MIXER", "CUPBOARD", "CABINET", "PANTRY", "COUNTER", "HIGHCHAIR", "BUNK", "MATTRESS", "SHEETS", "DUVET",
    "DRESSER", "WARDROBE", "HANGER", "VANITY", "BATHTUB", "SHOWER", "TOILET", "SPONGE", "BASIN", "WASHROOM",
    "BATHROOM", "LAUNDRY", "WASHER", "DRYER", "HAMPER", "MOP", "VACUUM", "DUSTER", "DUSTPAN", "TRASH",
    "GARBAGE", "BIN", "FURNACE", "BOILER", "RADIATOR", "HEATER", "VENT", "PIPES", "WIRES", "FUSE", "BREAKER",
    "OUTLET", "SWITCH", "DOORBELL", "DOORKNOB", "KNOB", "HANDLE", "HINGE", "LATCH", "KEYHOLE", "DEADBOLT",
    "PEEPHOLE", "MAILBOX", "LETTERBOX", "DECK", "PATIO", "BALCONY", "GARAGE", "DRIVEWAY", "SIDEWALK", "LAWN",
    "HEDGE", "COOP", "KENNEL", "DOGHOUSE", "BIRDHOUSE", "SWING", "SLIDE", "SANDBOX", "TREEHOUSE", "PLAYROOM",
    "NURSERY", "STUDY", "LIBRARY", "OFFICE", "PARLOR", "LOUNGE", "FOYER", "ENTRY", "LANDING", "STAIRWELL",
    "BANISTER", "RAILING", "STEP", "STAIRCASE", "CORRIDOR", "LARDER", "SCULLERY", "MUDROOM", "SUNROOM",
    "LOFT", "GABLE", "EAVES", "GUTTER", "SHINGLE", "SHINGLES", "SKYLIGHT", "SILL", "PANE", "PORTRAIT",
    "PAINTING", "PHOTO", "PHOTOS", "ALBUM", "SCRAPBOOK", "DIARY", "JOURNAL", "LETTERS", "BOOKS", "BOOKCASE",
    "SHELVES", "PENDULUM", "CUCKOO", "RADIO", "RECORD", "RECORDS", "ORGAN", "TV", "TELEPHONE", "PHONE",
    "SEWING", "THIMBLE", "YARN", "KNITTING", "DOLLS", "TEDDY", "TOYS", "BLOCKS", "MARBLES", "ROCKING",
    "PUPPET", "JEWELRY", "NECKLACE", "BROOCH", "EARRING", "GLASSES", "CANE", "CRUTCH", "SLIPPERS", "BOOTS",
    "SHOES", "SCARF", "MITTENS", "GLOVES", "SUITCASE", "CRATE", "BOXES", "JARS", "CANDLES", "MATCHES",
    "CATHEDRAL", "STEEPLE", "BELLS", "BELFRY", "NAVE", "AISLE", "PEW", "PEWS", "PULPIT", "LECTERN", "FONT",
    "BAPTISM", "BAPTIZE", "CRUCIFIX", "ROSARY", "BEADS", "VIGIL", "INCENSE", "HYMN", "HYMNAL", "CHOIR",
    "PSALM", "PSALMS", "GOSPEL", "SCRIPTURE", "VERSE", "SERMON", "PREACHER", "PASTOR", "REVEREND", "MINISTER",
    "DEACON", "ELDER", "SAINT", "SAINTS", "ANGELS", "CHERUB", "SERAPH", "HALO", "PARADISE", "GLORY", "MERCY",
    "BLESSING", "BLESS", "BLESSED", "PRAISE", "WORSHIP", "CONFESS", "SINS", "REPENT", "SOULS", "SACRED",
    "COMMUNION", "WAFER", "CHALICE", "SANCTUARY", "VESTRY", "SACRISTY", "RECTORY", "PARISH", "CONVENT",
    "ABBEY", "MONASTERY", "CLOISTER", "RELIC", "SHRINE", "ICON", "STAINED", "VOW", "VOWS", "CHRISTEN",
    "EASTER", "CHRISTMAS", "ADVENT", "LENT", "SABBATH", "MASS", "VESPERS", "CHANT", "PILGRIM", "CHARITY",
    "JESUS", "CHRIST", "MOSES", "JUDAS", "LUCIFER", "SATAN", "HEATHEN", "GRAVES", "HEADSTONE", "TOMBSTONE",
    "TOMBS", "VAULT", "MAUSOLEUM", "MONUMENT", "MEMORIAL", "MARKER", "PLOT", "DIGGER", "HEARSE", "MORTICIAN",
    "MOURNING", "MOURNER", "MOURNERS", "WIDOW", "WIDOWER", "ORPHAN", "EPITAPH", "URN", "CREMATION", "WREATH",
    "LILIES", "FLOWERS", "BOUQUET", "OBITUARY", "EULOGY", "DIRGE", "REQUIEM", "TOLL", "KNELL", "WEEPING",
    "WILLOW", "YEW", "GATES", "LICHEN", "GRANITE", "MARBLE", "STATUE", "SPECTRE", "SPECTER", "REVENANT",
    "REMAINS", "SOIL", "WORMS", "DECAY", "DECEASED", "DEPARTED", "BELOVED", "FORGOTTEN", "UNMARKED",
    "NAMELESS", "PATRICIA", "LINDA", "BARBARA", "JENNIFER", "LISA", "NANCY", "KAREN", "SANDRA", "DONNA",
    "CAROL", "SHARON", "MICHELLE", "KIMBERLY", "DEBORAH", "JESSICA", "SHIRLEY", "CYNTHIA", "ANGELA",
    "MELISSA", "BRENDA", "AMY", "VIRGINIA", "KATHLEEN", "PAMELA", "DEBRA", "AMANDA", "STEPHANIE", "CAROLYN",
    "CHRISTINE", "JANET", "ANN", "JOYCE", "DIANE", "JULIE", "HEATHER", "TERESA", "DORIS", "GLORIA", "JEAN",
    "CHERYL", "JOAN", "ASHLEY", "JUDITH", "JANICE", "KELLY", "NICOLE", "JUDY", "CHRISTINA", "KATHY",
    "THERESA", "BEVERLY", "DENISE", "TAMMY", "LORI", "MARILYN", "ANDREA", "KATHRYN", "LOUISE", "SARA",
    "WANDA", "BONNIE", "LOIS", "TINA", "PHYLLIS", "NORMA", "PAULA", "DIANA", "ROBIN", "PEGGY", "CRYSTAL",
    "GLADYS", "RITA", "CONNIE", "TRACY", "EDNA", "TIFFANY", "CARMEN", "ROSA", "CINDY", "WENDY", "KIM",
    "SHERRY", "SYLVIA", "SHANNON", "SHEILA", "ELAINE", "MARJORIE", "CARRIE", "MONICA", "PAULINE", "JUANITA",
    "ANITA", "RHONDA", "AMBER", "EVA", "DEBBIE", "LESLIE", "LUCILLE", "JAMIE", "JOANNE", "VALERIE",
    "DANIELLE", "MEGAN", "ALICIA", "SUZANNE", "MICHELE", "GAIL", "DARLENE", "VERONICA", "JILL", "ERIN",
    "GERALDINE", "LAUREN", "CATHY", "JOANN", "LORRAINE", "LYNN", "REGINA", "ERICA", "DOLORES", "BERNICE",
    "AUDREY", "YVONNE", "ANNETTE", "SAMANTHA", "MARION", "DANA", "STACY", "ANA", "RENEE", "VIVIAN", "ROBERTA",
    "HOLLY", "BRITTANY", "MELANIE", "LORETTA", "YOLANDA", "JEANETTE", "LAURIE", "KATIE", "KRISTEN", "VANESSA",
    "ALMA", "SUE", "ELSIE", "BETH", "JEANNE", "VICKI", "CARLA", "TARA", "ROSEMARY", "EILEEN", "TERRI",
    "TONYA", "STACEY", "WILMA", "GINA", "KRISTIN", "JESSIE", "NATALIE", "WILLIE", "CHARLENE", "DELORES",
    "MELINDA", "ARLENE", "MAUREEN", "COLLEEN", "ALLISON", "TAMARA", "GEORGIA", "CONSTANCE", "LILLIE",
    "CLAUDIA", "JACKIE", "MARCIA", "TANYA", "MARLENE", "HEIDI", "GLENDA", "LYDIA", "VIOLA", "COURTNEY",
    "MARIAN", "STELLA", "CAROLINE", "DORA", "JO", "VICKIE", "MATTIE", "TERRY", "MAXINE", "IRMA", "MARSHA",
    "LENA", "CHRISTY", "DEANNA", "PATSY", "HILDA", "GWENDOLYN", "JENNIE", "MARGIE", "NINA", "CASSANDRA",
    "LEAH", "PENNY", "KAY", "PRISCILLA", "NAOMI", "CAROLE", "BRANDY", "OLGA", "BILLIE", "DIANNE", "TRACEY",
    "LEONA", "JENNY", "FELICIA", "SONIA", "MIRIAM", "VELMA", "BECKY", "BOBBIE", "KRISTINA", "TONI", "MISTY",
    "MAE", "SHELLY", "RAMONA", "SHERRI", "ERIKA", "KATRINA", "CLAIRE", "DONALD", "KENNETH", "STEVEN", "BRIAN",
    "RONALD", "ANTHONY", "KEVIN", "JASON", "GARY", "JOSE", "LARRY", "JEFFREY", "SCOTT", "ERIC", "RAYMOND",
    "GREGORY", "JOSHUA", "JERRY", "DENNIS", "PATRICK", "HAROLD", "DOUGLAS", "CARL", "RYAN", "ROGER", "JOE",
    "JUAN", "JONATHAN", "JUSTIN", "GERALD", "KEITH", "RALPH", "LAWRENCE", "NICHOLAS", "ROY", "BRUCE",
    "BRANDON", "FRED", "WAYNE", "BILLY", "STEVE", "JEREMY", "AARON", "RANDY", "HOWARD", "EUGENE", "CARLOS",
    "RUSSELL", "BOBBY", "VICTOR", "PHILLIP", "TODD", "JESSE", "CRAIG", "ALAN", "SHAWN", "CLARENCE", "SEAN",
    "CHRIS", "JOHNNY", "EARL", "JIMMY", "ANTONIO", "DANNY", "BRYAN", "TONY", "LUIS", "MIKE", "STANLEY",
    "LEONARD", "DALE", "MANUEL", "RODNEY", "CURTIS", "NORMAN", "ALLEN", "MARVIN", "VINCENT", "GLENN",
    "JEFFERY", "TRAVIS", "JEFF", "CHAD", "LEE", "MELVIN", "KYLE", "FRANCIS", "BRADLEY", "RAY", "JOEL",
    "EDWIN", "DON", "EDDIE", "RICKY", "TROY", "RANDALL", "BARRY", "ALEXANDER", "BERNARD", "MARIO", "LEROY",
    "FRANCISCO", "MARCUS", "MICHEAL", "THEODORE", "CLIFFORD", "MIGUEL", "JIM", "TOM", "CALVIN", "ALEX", "JON",
    "RONNIE", "BILL", "LLOYD", "TOMMY", "LEON", "DEREK", "WARREN", "DARRELL", "JEROME", "FLOYD", "LEO",
    "ALVIN", "TIM", "WESLEY", "GORDON", "DEAN", "GREG", "JORGE", "DUSTIN", "PEDRO", "DERRICK", "DAN",
    "ZACHARY", "COREY", "HERMAN", "MAURICE", "VERNON", "ROBERTO", "CLYDE", "GLEN", "HECTOR", "SHANE",
    "RICARDO", "SAM", "RICK", "LESTER", "BRENT", "RAMON", "CHARLIE", "TYLER", "GILBERT", "GENE", "MARC",
    "REGINALD", "RUBEN", "BRETT", "NATHANIEL", "RAFAEL", "EDGAR", "MILTON", "RAUL", "BEN", "CHESTER", "CECIL",
    "DUANE", "FRANKLIN", "ANDRE", "ELMER", "BRAD", "GABRIEL", "RON", "MITCHELL", "ROLAND", "ARNOLD", "HARVEY",
    "JARED", "ADRIAN", "KARL", "CORY", "CLAUDE", "ERIK", "DARRYL", "NEIL", "CHRISTIAN", "JAVIER", "FERNANDO",
    "CLINTON", "TED", "MATHEW", "TYRONE", "DARREN", "LONNIE", "LANCE", "CODY", "JULIO", "KURT", "ALLAN",
    "NELSON", "GUY", "CLAYTON", "MAX", "DWAYNE", "DWIGHT", "ARMANDO", "FELIX", "JIMMIE", "EVERETT", "IAN",
    "WALLACE", "KEN", "BOB", "JAIME", "CASEY", "ALFREDO", "ALBERTO", "DAVE", "IVAN", "JOHNNIE", "SIDNEY",
    "BYRON", "JULIAN", "MORRIS", "CLIFTON", "WILLARD", "DARYL", "ROSS", "VIRGIL", "ANDY", "MARSHALL",
    "SALVADOR", "PERRY", "KIRK", "SERGIO", "SETH", "KENT", "TERRANCE", "RENE", "EDUARDO", "TERRENCE",
    "ENRIQUE", "FREDDIE", "WADE", "LIAM", "LUCAS", "MASON", "LOGAN", "ETHAN", "AIDEN", "JACKSON", "LEVI",
    "SEBASTIAN", "MATEO", "OWEN", "CARTER", "WYATT", "GRAYSON", "HUDSON", "LINCOLN", "JAXON", "ASHER", "THEO",
    "AVA", "ISABELLA", "MIA", "HARPER", "AVERY", "SCARLETT", "CHLOE", "ARIA", "MADISON", "LAYLA", "RILEY",
    "ZOEY", "ADDISON", "AUBREY", "BROOKLYN", "ELLIE", "PAISLEY", "AURORA", "SAVANNAH", "BELLA", "SKYLAR",
    "KENNEDY", "MAYA", "KINSLEY", "ALYSSA", "QUINN",
    "MANY", "THIRTEEN", "FOURTEEN", "FIFTEEN", "SIXTEEN", "SEVENTEEN", "EIGHTEEN", "NINETEEN", "FORTY", "FIFTY", "SIXTY", "SEVENTY", "EIGHTY", "NINETY", "ZERO", "HELP US", "SO MANY", "TOO MANY", "PLAY WITH", "MY TOY",
};
#define SPOOK_WORD_COUNT ((int)(sizeof(s_words) / sizeof(s_words[0])))
#define SPOOK_YEAR_FIRST (1026)
#define SPOOK_YEAR_LAST (2026)
#define SPOOK_NUM_LAST (100)
#define SPOOK_VOCAB_COUNT (SPOOK_WORD_COUNT + SPOOK_NUM_LAST + (SPOOK_YEAR_LAST - SPOOK_YEAR_FIRST + 1))

/* entry i of the whole vocabulary: the words, then the numbers 1 to 100, then the years */
static void spook_vocab_(int i, char *out, size_t n)
{
    if (i < SPOOK_WORD_COUNT)
    {
        (void)snprintf(out, n, "%s", s_words[i]);
    }
    else if (i < SPOOK_WORD_COUNT + SPOOK_NUM_LAST)
    {
        (void)snprintf(out, n, "%d", 1 + (i - SPOOK_WORD_COUNT));
    }
    else
    {
        (void)snprintf(out, n, "%d", SPOOK_YEAR_FIRST + (i - SPOOK_WORD_COUNT - SPOOK_NUM_LAST));
    }
}

/* how many letters must change to turn a into b (spaces in b don't count) */
static int spook_edit_dist_(const char *a, const char *b)
{
    char bb[16];
    int lb = 0;
    for (const char *q = b; (*q != '\0') && (lb < 15); ++q)
    {
        if (*q != ' ')
        {
            bb[lb++] = *q;
        }
    }
    const int la = (int)strlen(a);
    if ((la > 15) || (abs(la - lb) > 1))
    {
        return 99;
    }
    int prev[16], cur[16];
    for (int j = 0; j <= lb; ++j)
    {
        prev[j] = j;
    }
    for (int i = 1; i <= la; ++i)
    {
        cur[0] = i;
        for (int j = 1; j <= lb; ++j)
        {
            const int sub = prev[j - 1] + ((a[i - 1] == bb[j - 1]) ? 0 : 1);
            const int del = prev[j] + 1;
            const int ins = cur[j - 1] + 1;
            cur[j] = (sub < del) ? ((sub < ins) ? sub : ins) : ((del < ins) ? del : ins);
        }
        (void)memcpy(prev, cur, sizeof(int) * (size_t)(lb + 1));
    }
    return prev[lb];
}

/* What the received letters spell. 0 = exactly a word, 1 = one letter off a word of five or
   more letters (shown with a "?"; shorter near-misses are too easy for noise to make), 3 = a
   real word of 3 or more letters spelled inside the letters, 2 = no word: the raw letters are
   shown as they came. Ties go to the
   word earliest in the list, so the same letters always give the same answer. */
/* ---- how likely is it that plain radio noise would do this? ----
   The box keeps a running count of the letters it has produced this session (starting even).
   From those, the
   chance that random letters of the same length spell some word in the list (or come within one
   letter of one) is added up over the whole list. Shown as "1 IN 90" next to each word. */
#define s_sb_lp (s_session->sb_lp)
#define s_sb_lp_ready (s_session->sb_lp_ready)

static int spook_sb_char_ix_(char c)
{
    if ((c >= 'A') && (c <= 'Z'))
    {
        return c - 'A';
    }
    if ((c >= '0') && (c <= '9'))
    {
        return 26 + (c - '0');
    }
    return -1;
}

static void spook_sb_lp_seed_(void)
{
    if (s_sb_lp_ready)
    {
        return;
    }
    for (int i = 0; i < 36; ++i)
    {
        s_sb_lp[0][i] = (i < 26) ? 1.0f : 0.0f;   /* only letters, evenly at first */
        s_sb_lp[1][i] = s_sb_lp[0][i];
    }
    s_sb_lp_ready = true;
}

static void spook_sb_lp_add_(int mode, char c)
{
    const int k = spook_sb_char_ix_(c);
    if ((k >= 0) && (mode >= 0) && (mode < 2))
    {
        s_sb_lp[mode][k] += 1.0f;
    }
}

/* chance that noise of len letters gives a result this good (q 0 = exact word, 1 = within one) */
static float spook_sb_chance_(int mode, int len, int q)
{
    float tot = 0.0f;
    for (int i = 0; i < 36; ++i)
    {
        tot += s_sb_lp[mode][i];
    }
    if (tot <= 0.0f)
    {
        return 1.0f;
    }
    float pr[36];
    for (int i = 0; i < 36; ++i)
    {
        pr[i] = s_sb_lp[mode][i] / tot;
    }
    float p = 0.0f;
    char cand[16];
    for (int v = 0; v < SPOOK_VOCAB_COUNT; ++v)
    {
        spook_vocab_(v, cand, sizeof(cand));
        float pc[16];
        int l = 0;
        bool ok = true;
        for (const char *c = cand; (*c != '\0') && (l < 15); ++c)
        {
            if (*c == ' ')
            {
                continue;
            }
            const int k = spook_sb_char_ix_(*c);
            ok = ok && (k >= 0);
            pc[l++] = (k >= 0) ? pr[k] : 0.0f;
        }
        if (!ok || (l != len))
        {
            continue;
        }
        float all = 1.0f;
        for (int j = 0; j < l; ++j)
        {
            all *= pc[j];
        }
        p += all;
        if (q == 1)
        {
            /* any one letter wrong: the rest still has to match */
            for (int j = 0; j < l; ++j)
            {
                p += (pc[j] > 0.0f) ? (all / pc[j]) * (1.0f - pc[j]) : 0.0f;
            }
        }
    }
    return (p > 1.0f) ? 1.0f : p;
}

/* "1 IN 90", "1 IN 24K", "1 IN 3M" (long) or "1/90" (short, for the log) */
static void spook_sb_odds_txt_(float p, bool shortform, char *out, size_t n)
{
    const float in = (p > 0.0f) ? (1.0f / p) : 1e9f;
    char num[12];
    if (in < 1.5f)
    {
        (void)snprintf(num, sizeof(num), "1");
    }
    else if (in < 10000.0f)
    {
        (void)snprintf(num, sizeof(num), "%d", (int)(in + 0.5f));
    }
    else if (in < 1000000.0f)
    {
        (void)snprintf(num, sizeof(num), "%dK", (int)(in / 1000.0f + 0.5f));
    }
    else
    {
        (void)snprintf(num, sizeof(num), "%dM", (int)((in > 9e8f ? 9e8f : in) / 1000000.0f + 0.5f));
    }
    (void)snprintf(out, n, shortform ? "1/%s" : "1 IN %s", num);
}

static int spook_sb_match_(const char *got, char *out, size_t n)
{
    const int len = (int)strlen(got);
    int best = 99;
    char cand[16];
    bool digits = false;
    for (const char *q = got; *q != '\0'; ++q)
    {
        digits = digits || ((*q >= '0') && (*q <= '9'));
    }
    if ((len >= 2) || ((len == 1) && (got[0] >= '1') && (got[0] <= '9')))   /* a single digit is a number */
    {
        for (int i = 0; (i < SPOOK_VOCAB_COUNT) && (best > 0); ++i)
        {
            spook_vocab_(i, cand, sizeof(cand));
            const int d = spook_edit_dist_(got, cand);
            if ((d < best) && ((d == 0) || ((d == 1) && (len >= 5) && !digits)))   /* "?" only for 5+ letters; numbers exact */
            {
                best = d;
                (void)snprintf(out, n, "%s", cand);
            }
        }
    }
    if ((best > 1) && !digits && (len >= 4))
    {
        /* no word as a whole: is there a real word of 3 or more letters inside the letters?
           Longest first, then the earliest. ("QCATZ" holds CAT.) */
        char sub[12];
        for (int k = len - 1; (k >= 3) && (best > 1); --k)
        {
            for (int st = 0; (st + k <= len) && (best > 1); ++st)
            {
                (void)memcpy(sub, got + st, (size_t)k);
                sub[k] = '\0';
                for (int i = 0; (i < SPOOK_WORD_COUNT) && (best > 1); ++i)
                {
                    if (spook_edit_dist_(sub, s_words[i]) == 0)
                    {
                        (void)snprintf(out, n, "%s", s_words[i]);
                        best = 3;
                    }
                }
            }
        }
        if (best == 3)
        {
            return 3;
        }
    }
    if (best > 1)
    {
        (void)snprintf(out, n, "%s", got);
        return 2;
    }
    return best;
}

static void spook_button_cb_(const poom_sbus_msg_t *msg, void *user_ctx);

/* ======================================================================== */
/* Bluetooth LE: every advertisement is a presence                          */
/* ======================================================================== */

static uint8_t spook_angle_from_addr_(const uint8_t addr[6])
{
    uint32_t h = 2166136261U;
    for (int i = 0; i < 6; ++i)
    {
        h = (h ^ addr[i]) * 16777619U;
    }
    return (uint8_t)(h >> 24);
}

/* Reads a Bluetooth advertisement and works out (a) whether it comes from an everyday personal
   device - iPhone, Apple Watch, AirPods, AirTag, Android phones, Samsung and Google gear, Windows
   PCs, fitness bands - and (b) a fingerprint of what the advertisement looks like. Phones and
   watches change their Bluetooth address every few minutes; the fingerprint lets the calibrated
   room recognise them again under a new address instead of calling them new. */
static bool spook_ble_classify_(const uint8_t *adv, size_t len, uint32_t *fp_out, int8_t *txp_out)
{
    bool everyday = false;
    *txp_out = SPOOK_TXP_NONE;
    uint32_t fp = 2166136261U;
    size_t i = 0;
    while (i + 1U < len)
    {
        const uint8_t l = adv[i];
        if ((l == 0U) || (i + 1U + l > len))
        {
            break;
        }
        const uint8_t type = adv[i + 1U];
        const uint8_t *v = &adv[i + 2U];
        const size_t vl = (size_t)l - 1U;
        fp = (fp ^ type) * 16777619U;
        if ((type == 0x0AU) && (vl == 1U))
        {
            /* "TX power level": how strongly it transmits. Only believable values are kept. */
            const int8_t tx = (int8_t)v[0];
            if ((tx >= -30) && (tx <= 20))
            {
                *txp_out = tx;
            }
        }
        else if ((type == 0xFFU) && (vl >= 2U))
        {
            const uint16_t company = (uint16_t)(v[0] | (v[1] << 8));
            fp = (fp ^ company) * 16777619U;
            if (vl >= 3U)
            {
                fp = (fp ^ v[2]) * 16777619U;   /* the message type (e.g. Apple Continuity kind) */
            }
            switch (company)
            {
                case 0x004CU:   /* Apple: iPhone, Apple Watch, AirPods, AirTag, Mac */
                case 0x0006U:   /* Microsoft: Windows PCs, Swift Pair */
                case 0x0075U:   /* Samsung phones, watches, buds */
                case 0x00E0U:   /* Google */
                case 0x0157U:   /* Huami / Amazfit bands */
                case 0x038FU:   /* Xiaomi */
                case 0x0087U:   /* Garmin */
                case 0x009EU:   /* Bose */
                case 0x012DU:   /* Sony */
                case 0x01ABU:   /* Meta (Facebook): Ray-Ban Meta glasses, Quest */
                case 0x058EU:   /* Meta Platforms Technologies: glasses, Quest headsets */
                case 0x0171U:   /* Amazon: Echo, Fire TV, Ring */
                    everyday = true;
                    break;
                default:
                    break;
            }
        }
        else if (((type == 0x02U) || (type == 0x03U) || (type == 0x16U)) && (vl >= 2U))
        {
            for (size_t k = 0; k + 1U < vl; k += 2U)
            {
                const uint16_t uuid = (uint16_t)(v[k] | (v[k + 1U] << 8));
                fp = (fp ^ uuid) * 16777619U;
                switch (uuid)
                {
                    case 0xFE2CU:   /* Google Fast Pair (Android earbuds, phones) */
                    case 0xFD6FU:   /* phone exposure notifications */
                    case 0xFE9FU:   /* Google */
                    case 0xFD5AU:   /* Samsung SmartTag */
                    case 0xFD69U:   /* Samsung */
                    case 0xFEAAU:   /* Eddystone beacons from phones */
                    case 0xFE07U:   /* Sonos */
                    case 0xFEECU:   /* Tile trackers */
                    case 0xFEEDU:   /* Tile trackers */
                    case 0x180DU:   /* heart-rate straps and watches */
                    case 0xFD44U:   /* Apple Find My network tags from other makers (Chipolo, Pebblebee) */
                        everyday = true;
                        break;
                    default:
                        break;
                }
                if (type == 0x16U)
                {
                    break;   /* service data: only the first UUID is a UUID */
                }
            }
        }
        i += 1U + l;
    }
    *fp_out = fp;
    return everyday;
}

static void spook_ble_cb_(const esp_ble_gap_cb_param_t *p)
{
    if ((p == NULL) || (p->scan_rst.search_evt != ESP_GAP_SEARCH_INQ_RES_EVT))
    {
        return;
    }
    const int rssi = p->scan_rst.rssi;
    const int64_t now = esp_timer_get_time();
    size_t adv_len = (size_t)p->scan_rst.adv_data_len + (size_t)p->scan_rst.scan_rsp_len;
    if (adv_len > sizeof(p->scan_rst.ble_adv))
    {
        adv_len = sizeof(p->scan_rst.ble_adv);
    }
    uint32_t fp = 0U;
    int8_t txp = SPOOK_TXP_NONE;
    const bool everyday = spook_ble_classify_(p->scan_rst.ble_adv, adv_len, &fp, &txp);
    const int8_t rssi8 = (int8_t)((rssi < -127) ? -127 : ((rssi > 20) ? 20 : rssi));

    portENTER_CRITICAL(&s_lock);
    int free_slot = -1;
    int oldest = 0;
    for (int i = 0; i < SPOOK_MAX_DEV; ++i)
    {
        spook_dev_t *d = &s_dev[i];
        if (d->used && (memcmp(d->addr, p->scan_rst.bda, 6) == 0))
        {
            const float jump = fabsf((float)rssi - d->rssi_ema);
            d->jitter = d->jitter * 0.8f + jump * 0.2f;
            d->everyday = d->everyday || everyday;
            /* a jump well beyond this device's usual wobble is "activity" (never from a phone or watch:
               they move with their owners all the time) */
            if ((jump > (4.0f + d->jitter * 1.5f)) && !d->everyday)
            {
                if (s_baseline_set && d->known)
                {
                    /* a calibrated-out signal can't add presence, but a big wobble in it means
                       something passed between it and the POOM */
                    if (jump > (6.0f + d->jitter * 2.0f))
                    {
                        s_known_jump += jump - d->jitter;
                    }
                }
                else
                {
                    s_ble_kick += jump - d->jitter;
                }
            }
            d->rssi_ema = d->rssi_ema * 0.7f + (float)rssi * 0.3f;
            d->hist[d->hist_head] = rssi8;
            d->hist_head = (uint8_t)((d->hist_head + 1U) % 5U);
            d->hist_n = (d->hist_n < 5U) ? (uint8_t)(d->hist_n + 1U) : 5U;
            if (txp != SPOOK_TXP_NONE)
            {
                d->txp = txp;
            }
            d->last_us = now;
            portEXIT_CRITICAL(&s_lock);
            return;
        }
        if (!d->used && (free_slot < 0))
        {
            free_slot = i;
        }
        if (d->used && (d->last_us < s_dev[oldest].last_us))
        {
            oldest = i;
        }
    }
    const int slot = (free_slot >= 0) ? free_slot : oldest;
    spook_dev_t *d = &s_dev[slot];
    (void)memcpy(d->addr, p->scan_rst.bda, 6);
    d->used = true;
    d->rssi_ema = (float)rssi;
    d->hist[0] = rssi8;
    d->hist_n = 1U;
    d->hist_head = 1U;
    d->txp = txp;
    d->jitter = 2.0f;
    d->first_us = now;
    d->last_us = now;
    d->angle = spook_angle_from_addr_(p->scan_rst.bda);
    d->everyday = everyday;
    d->fp = fp;
    d->known = s_sweeping;
    if (!d->known && s_baseline_set)
    {
        /* a "new" address that looks exactly like something from the calibrated room is that same
           device having changed its address: still part of the room */
        for (int k = 0; k < SPOOK_MAX_DEV; ++k)
        {
            if ((k != slot) && s_dev[k].used && s_dev[k].known && (s_dev[k].fp == fp))
            {
                d->known = true;
                break;
            }
        }
    }
    if (everyday)
    {
        s_everyday_seen++;
        if (!d->known && s_baseline_set)
        {
            s_everyday_new++;   /* a phone or watch that wasn't here before: someone carried it in */
        }
    }
    else if (!d->known)
    {
        s_arrivals++;
    }
    portEXIT_CRITICAL(&s_lock);
}

/* Copies the live presences out of the callback's table. Returns how many. */
static int spook_snapshot_(spook_dev_t *out, int cap, int64_t now)
{
    int n = 0;
    portENTER_CRITICAL(&s_lock);
    for (int i = 0; (i < SPOOK_MAX_DEV) && (n < cap); ++i)
    {
        if (s_dev[i].used && !s_dev[i].everyday && ((now - s_dev[i].last_us) < SPOOK_STALE_US) &&
            !(s_baseline_set && s_dev[i].known))
        {
            out[n++] = s_dev[i];
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return n;
}

/* ======================================================================== */
/* LEDs: presence strength                                                  */
/* ======================================================================== */

static void spook_leds_begin_(void)
{
    s_rainbow_was_running = poom_led_rainbow_deinit();
    s_strip_ok = (ws2812_init(&s_strip, PIN_NUM_WS2812, PIN_NUM_LEDS, false, (10 * 1000 * 1000)) == ESP_OK);
    if (s_strip_ok)
    {
        ws2812_set_brightness(&s_strip, SPOOK_LED_BRIGHT);
        ws2812_clear(&s_strip);
        (void)ws2812_show(&s_strip);
    }
    s_led_shown = -1;
}

static void spook_leds_end_(void)
{
    if (s_strip_ok)
    {
        ws2812_clear(&s_strip);
        (void)ws2812_show(&s_strip);
        vTaskDelay(pdMS_TO_TICKS(10));
        (void)ws2812_show(&s_strip);
        ws2812_deinit(&s_strip);
        s_strip_ok = false;
    }
    poom_led_rainbow_init();
    if (s_rainbow_was_running)
    {
        (void)poom_led_rainbow_start();
    }
}

/* ======================================================================== */
/* Light shows                                                              */
/* ======================================================================== */
/* Every frame the nine lights are painted from scratch into a small buffer (0..1 per colour),
   then sent out together, so effects can blend: a presence meter that fills smoothly, ripples
   that run out from the middle, a comet for the alarm. Only the alarm flashes (about twice a
   second); every other effect fades, breathes or moves. Brightness follows the reading. */
#define s_lfb (s_session->lfb)
#define s_ripples (s_session->ripples)

/* the sense colours, the same as the graphs: 0 is the green-to-red meter, then
   1 moved orange, 2 field white, 3 cold blue, 4 hot red, 5 radio cyan, 6 knock violet, 7 mark yellow */
static const float s_lcol[8][3] = {{0.0f, 1.0f, 0.2f}, {1.0f, 0.35f, 0.0f}, {1.0f, 1.0f, 1.0f}, {0.0f, 0.15f, 1.0f},
                                   {1.0f, 0.0f, 0.0f}, {0.0f, 0.85f, 1.0f}, {0.65f, 0.0f, 1.0f}, {1.0f, 0.75f, 0.0f}};

static void spook_lights_clear_(void)
{
    (void)memset(s_lfb, 0, sizeof(*s_lfb) * PIN_NUM_LEDS);
}

static void spook_lights_add_(int i, float r, float g, float b, float k)
{
    if ((i < 0) || (i >= PIN_NUM_LEDS) || (k <= 0.0f))
    {
        return;
    }
    s_lfb[i][0] = fminf(1.0f, s_lfb[i][0] + r * k);
    s_lfb[i][1] = fminf(1.0f, s_lfb[i][1] + g * k);
    s_lfb[i][2] = fminf(1.0f, s_lfb[i][2] + b * k);
}

static void spook_lights_add_col_(int i, uint8_t col, float k)
{
    col = (col < 8U) ? col : 2U;
    spook_lights_add_(i, s_lcol[col][0], s_lcol[col][1], s_lcol[col][2], k);
}

/* a soft blob of light centred anywhere along the strip (between LEDs too) */
static void spook_lights_glow_(float pos, float width, float r, float g, float b, float k)
{
    for (int i = 0; i < PIN_NUM_LEDS; ++i)
    {
        const float d = ((float)i - pos) / width;
        spook_lights_add_(i, r, g, b, k * expf(-d * d));
    }
}

/* the meter colour at a position: green at the start, yellow in the middle, red at the end */
static void spook_lights_meter_col_(int i, float *r, float *g)
{
    const float t = (float)i / (float)((PIN_NUM_LEDS > 1) ? (PIN_NUM_LEDS - 1) : 1);
    *r = (t < 0.5f) ? t * 2.0f : 1.0f;
    *g = (t < 0.5f) ? 1.0f : (1.0f - t) * 2.0f;
}

static void spook_lights_ripple_(uint8_t col)
{
    int slot = 0;
    for (int k = 1; k < SPOOK_RIPPLES; ++k)
    {
        slot = (s_ripples[k].t0 < s_ripples[slot].t0) ? k : slot;
    }
    s_ripples[slot].t0 = esp_timer_get_time();
    s_ripples[slot].col = col;
}

/* ripples: a ring of light runs out from the middle and fades */
static void spook_lights_draw_ripples_(int64_t now)
{
    const float c = (float)(PIN_NUM_LEDS - 1) / 2.0f;
    for (int k = 0; k < SPOOK_RIPPLES; ++k)
    {
        if (s_ripples[k].t0 == 0)
        {
            continue;
        }
        const float t = (float)(now - s_ripples[k].t0) / 1300000.0f;
        if (t >= 1.0f)
        {
            s_ripples[k].t0 = 0;
            continue;
        }
        if (t < 0.0f)
        {
            continue;   /* not started yet */
        }
        const float radius = t * (c + 1.5f);
        for (int i = 0; i < PIN_NUM_LEDS; ++i)
        {
            const float d = fabsf((float)i - c) - radius;
            spook_lights_add_col_(i, s_ripples[k].col, fmaxf(0.0f, 1.0f - fabsf(d) / 1.3f) * (1.0f - t));
        }
    }
}

/* the presence meter: fills smoothly (the top light fades in between steps) in the sense's colour */
static void spook_lights_meter_(float strength, uint8_t tint, bool watching, float tsec)
{
    const float lit = strength * (float)PIN_NUM_LEDS;
    const float k = 0.35f + 0.65f * strength;
    for (int i = 0; i < PIN_NUM_LEDS; ++i)
    {
        const float v = fminf(1.0f, fmaxf(0.0f, lit - (float)i)) * k;
        if (v <= 0.0f)
        {
            continue;
        }
        if (tint == 0U)
        {
            float r, g;
            spook_lights_meter_col_(i, &r, &g);
            spook_lights_add_(i, r, g, 0.0f, v);
        }
        else
        {
            spook_lights_add_col_(i, tint, v);
        }
    }
    if (watching && (lit < 1.0f))
    {
        /* on watch and quiet: a slow heartbeat in the middle, so you can see it's working */
        const float ph = fmodf(tsec, 2.4f);
        const float beat = expf(-powf((ph - 0.3f) / 0.12f, 2.0f)) + 0.6f * expf(-powf((ph - 0.65f) / 0.12f, 2.0f));
        spook_lights_glow_((float)(PIN_NUM_LEDS - 1) / 2.0f, 0.8f, 0.0f, 1.0f, 0.25f, 0.12f + 0.25f * beat);
    }
}

/* sends the buffer out. The lights pick their own brightness: soft (about a fifth) for the
   everyday glows, climbing with how strong the reading is, all the way to full for a definite
   presence. intensity is 0..1. */
static void spook_lights_show_(float intensity)
{
    if (!s_strip_ok)
    {
        return;
    }
    intensity = fminf(1.0f, fmaxf(0.0f, intensity));
    const float cap = 50.0f + 205.0f * intensity;
    ws2812_set_brightness(&s_strip, 255U);
    for (int i = 0; i < PIN_NUM_LEDS; ++i)
    {
        uint8_t c8[3];
        for (int ch = 0; ch < 3; ++ch)
        {
            const float v = s_lfb[i][ch];
            c8[ch] = (uint8_t)(cap * v * sqrtf(v) + 0.5f);   /* a gentle curve so dim glows stay smooth */
        }
        ws2812_set_pixel(&s_strip, i, c8[0], c8[1], c8[2], 0);
    }
    (void)ws2812_show(&s_strip);
    s_led_shown = -1;
}

/* the alarm: a red comet swirling round with a white-hot head and a fading orange tail */
static void spook_lights_comet_(float tsec, float r, float g, float b)
{
    const float n = (float)PIN_NUM_LEDS;
    const float head = fmodf(tsec * 5.0f, n);
    for (int i = 0; i < PIN_NUM_LEDS; ++i)
    {
        const float d = fmodf(head - (float)i + n, n);
        if (d < 1.0f)
        {
            spook_lights_add_(i, 1.0f, 0.9f, 0.8f, 1.0f - d * 0.3f);
        }
        else
        {
            const float v = expf(-(d - 1.0f) * 0.55f);
            spook_lights_add_(i, r, g * v, b, 0.25f + 0.75f * v);
        }
    }
}

/* calibrating: a cyan scanner gliding end to end with a soft tail */
static void spook_lights_scanner_(float tsec, float r, float g, float b)
{
    const float n1 = (float)(PIN_NUM_LEDS - 1);
    const float ph = fmodf(tsec / 2.6f, 2.0f);
    const float pos = (ph < 1.0f) ? (0.5f - 0.5f * cosf(ph * (float)M_PI)) * n1 : (0.5f + 0.5f * cosf((ph - 1.0f) * (float)M_PI)) * n1;
    spook_lights_glow_(pos, 0.9f, r, g, b, 0.9f);
    spook_lights_glow_(pos, 2.5f, r, g, b, 0.15f);
}


/* ======================================================================== */
/* Evidence log                                                             */
/* ======================================================================== */

/* ---- A hunt (HUNT: WATCH) keeps its own record, written to the SD card as it happens, so a
   whole night is kept even though the on-screen list only holds the latest entries. ---- */
#define s_hunt_path (s_session->hunt_path)
#define s_hunt_no_sd (s_session->hunt_no_sd)
#define s_save_err (s_session->save_err)
#define s_save_gap (s_session->save_gap)
#define s_save_retry_us (s_session->save_retry_us)
#define s_save_seen (s_session->save_seen)
#define s_hunt_n (s_session->hunt_n)
#define s_hunt_counts (s_session->hunt_counts)
#define s_hunt_alarms (s_session->hunt_alarms)
#define s_hunt_answers (s_session->hunt_answers)
#define s_hunt_questions (s_session->hunt_questions)
#define s_hunt_quiet_hits (s_session->hunt_quiet_hits)
#define s_hunt_peak (s_session->hunt_peak)
#define s_hunt_peak_ms (s_session->hunt_peak_ms)
#define s_hunt_start_ms (s_session->hunt_start_ms)
#define s_hunt_len_ms (s_session->hunt_len_ms)
#define s_chirp_class (s_session->chirp_class)
#define s_hunt_agree3 (s_session->hunt_agree3)
#define s_hunt_max_temp (s_session->hunt_max_temp)
#define s_hunt_max_temp_signed (s_session->hunt_max_temp_signed)
#define s_hunt_max_rf_db (s_session->hunt_max_rf_db)
#define s_hunt_max_act (s_session->hunt_max_act)
#define s_hunt_hot_ms (s_session->hunt_hot_ms)

/* The encounter score, 0..100, built from six different things so nothing counts twice:
     peak presence 35, breadth (how many of the 5 senses fired) 20, agreement 15,
     magnitude (temp swing, radio spike, knocks, field movement) 15, persistence 10, answers 5 */
typedef struct
{
    int total;
    int peak, breadth, agree, magnitude, persist, answers;
    int senses_fired;
} spook_score_t;

static void spook_encounter_score_(spook_score_t *sc);
static const char *spook_verdict_(const spook_score_t *sc);
static const char *spook_score_word_(int total)
{
    return (total >= 75) ? "INTENSE" : ((total >= 50) ? "STRONG" : ((total >= 25) ? "MODERATE" : ((total > 0) ? "FAINT" : "NONE")));
}

static void spook_fmt_entry_(uint32_t t_ms, uint8_t type, const char *text, char *out, size_t len);

/* Corroboration. Investigators trust a reading far more when a second, unrelated instrument
   catches something at the same moment. PolterPoom has four independent senses:
     0 radio  (new Bluetooth / Wi-Fi / Zigbee signals, the RF meter, radio energy spikes)
     1 temperature
     2 touch  (the POOM was moved or the trap tripped)
     3 field  (the Wi-Fi field moving, breathing, someone still)
     4 knocks (taps and tremors felt through the floor or table while the POOM lies still)
   When two or more fire within 8 seconds, it's logged as CONF and the presence engine gets a
   big push (more for three or four). */
#define SPOOK_CONFIRM_WINDOW_US (8000000LL)
#define s_sense_last_us (s_session->sense_last_us)
#define s_confirm_boost (s_session->confirm_boost)
#define s_confirm_ready_us (s_session->confirm_ready_us)
#define s_confirm_count (s_session->confirm_count)

/* Strict radio. A house can hold dozens of Wi-Fi and Bluetooth things, and any of them can burst at
   any moment. So the radio senses (new signals, radio spikes, signal wobbles) and the Wi-Fi field
   (read by the same Wi-Fi radio, so other gear's traffic moves it too) only push the presence
   engine when a sense that isn't radio fired in the same 8 seconds: temperature, POOM being moved
   knocks. Radio is still logged, graphed and counted in the report. */
static bool spook_physical_recent_(int64_t now)
{
    static const int phys[3] = {1, 2, 4};   /* temperature, moved, knocks */
    for (int k = 0; k < 3; ++k)
    {
        const int64_t t = s_sense_last_us[phys[k]];
        if ((t != 0) && ((now - t) <= SPOOK_CONFIRM_WINDOW_US))
        {
            return true;
        }
    }
    return false;
}

static int spook_sense_class_(spook_ev_type_t t)
{
    switch (t)
    {
        case EV_EMF5: case EV_ARRIVAL: case EV_SIGNAL: case EV_RFSPIKE: return 0;
        case EV_COLD: return 1;
        case EV_JOLT: case EV_TRAP: case EV_OBJECT: case EV_TURN: return 2;
        case EV_DISTURB: case EV_BREATH: return 3;
        case EV_KNOCK: case EV_VIBE: return 4;
        default: return -1;
    }
}

static void spook_log_raw_(spook_ev_type_t type, const char *text);
static void spook_log_(spook_ev_type_t type, const char *text)
{
    if (s_learning && (type != EV_MARK) && (type != EV_NOTE))
    {
        return;   /* learning what's normal: what it hears now is the baseline, not evidence */
    }
    spook_log_raw_(type, text);
    const int c = spook_sense_class_(type);
    if (c < 0)
    {
        return;
    }
    const int64_t now = esp_timer_get_time();
    if (s_human_active)
    {
        return;   /* logged, but a living person is the likely cause: not counted, no sense agreement */
    }
    s_sense_last_us[c] = now;
    if (s_hunt_path[0] != '\0')
    {
        s_hunt_counts[c]++;
        s_chirp_class = c;   /* announce it with that sense's own little sound */
    }
    int agreeing = 0;
    for (int k = 0; k < 5; ++k)
    {
        agreeing += ((s_sense_last_us[k] != 0) && ((now - s_sense_last_us[k]) <= SPOOK_CONFIRM_WINDOW_US)) ? 1 : 0;
    }
    if ((agreeing >= 2) && spook_physical_recent_(now) && (now > s_confirm_ready_us))   /* radio and field alone never agree */
    {
        if ((agreeing >= 3) && (s_hunt_path[0] != '\0'))
        {
            s_hunt_agree3++;
        }
        char t[14];
        (void)snprintf(t, sizeof(t), "%d SENSES", agreeing);
        spook_log_raw_(EV_CONFIRM, t);
        s_confirm_boost += (agreeing >= 3) ? 4.0f : 2.0f;
        s_confirm_count++;
        s_confirm_ready_us = now + 12000000LL;
    }
}

static const char *spook_ev_label_(uint8_t type);
static void spook_rec_note_(spook_ev_type_t type, const char *text);
#define s_rec_on (s_session->rec_on)
static void spook_case_append_(void);

/* SD writes are deliberately checked at the close boundary.  A pulled card or a full
 * filesystem must not silently turn a hunt into an apparently complete one. */
static void spook_save_note_(bool ok, int err)
{
    if (ok)
    {
        return;
    }
    s_save_err = (err == ENOSPC) ? 1U : 2U;
    s_save_gap = true;
}

static void spook_save_close_(FILE *file)
{
    bool ok = (ferror(file) == 0);
    int err = errno;
    if (fclose(file) != 0)
    {
        ok = false;
        err = errno;
    }
    spook_save_note_(ok, err);
}

static void spook_log_raw_(spook_ev_type_t type, const char *text)
{
    if (s_rec_on)
    {
        spook_rec_note_(type, text);   /* onto the hunt's graph */
    }
    if (s_hunt_path[0] != '\0')
    {
        /* a hunt is running: this goes straight into its file too */
        errno = 0;
        FILE *hf = fopen(s_hunt_path, "a");
        if (hf != NULL)
        {
            char line[64];
            spook_fmt_entry_((uint32_t)((esp_timer_get_time() - s_start_us) / 1000), (uint8_t)type, text, line, sizeof(line));
            if (fprintf(hf, "%s\n", line) < 0)
            {
                spook_save_note_(false, errno);
            }
            spook_save_close_(hf);
        }
        else
        {
            spook_save_note_(false, errno);
        }
        if (type == EV_CONFIRM)
        {
            s_hunt_counts[5]++;
        }
        if (type == EV_ANSWER)
        {
            s_hunt_answers++;
        }
    }
    if (s_log_count == SPOOK_LOG_MAX)
    {
        (void)memmove(&s_log[0], &s_log[1], sizeof(s_log[0]) * (SPOOK_LOG_MAX - 1));
        s_log_count--;
    }
    spook_ev_t *e = &s_log[s_log_count++];
    e->t_ms = (uint32_t)((esp_timer_get_time() - s_start_us) / 1000);
    e->type = (uint8_t)type;
    (void)snprintf(e->text, sizeof(e->text), "%s", text);
    spook_case_append_();   /* EVIDENCE saves itself: straight onto the SD card */
}

static const char *spook_ev_label_(uint8_t type)
{
    switch (type)
    {
        case EV_EMF5: return "RF5";
        case EV_WORD: return "VOX";
        case EV_COLD: return "TEMP";
        case EV_ARRIVAL: return "NEW";
        case EV_JOLT: return "BUMP";
        case EV_TRAP: return "TRAP";
        case EV_VIBE: return "VIBE";
        case EV_SIGNAL: return "SIG";
        case EV_DISTURB: return "FIELD";
        case EV_BREATH: return "BRTH";
        case EV_PRESENCE: return "!!!";
        case EV_ANSWER: return "ANSR";
        case EV_CONFIRM: return "CONF";
        case EV_KNOCK: return "KNCK";
        case EV_RFSPIKE: return "RFSP";
        case EV_MARK: return "MARK";
        case EV_OBJECT: return "OBJ";
        case EV_NOTE: return "NOTE";
        case EV_HUMAN: return "HUMN";
        case EV_TURN: return "TURN";
        case EV_STEPS: return "STEP";
        default: return "?";
    }
}

/* The POOM has no clock battery, so it only knows the real time if something set it since it was
   switched on (SET CLOCK here, or another POOM tool). When it's known, every entry gets the real
   time of day, so you can line the case file up with your camera footage. */
#define s_clock_known (s_session->clock_known)
#define s_date_made_up (s_session->date_made_up)
#define s_clock_at_start_s (s_session->clock_at_start_s)

static void spook_clock_check_(void)
{
    const time_t t = time(NULL);
    if (t > (time_t)1767225600)   /* after Jan 1 2026: the system clock has been set */
    {
        struct tm lt;
        (void)localtime_r(&t, &lt);
        const int64_t elapsed_s = (esp_timer_get_time() - s_start_us) / 1000000LL;
        s_clock_at_start_s = (int64_t)(lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec) - elapsed_s;
        s_clock_known = true;
    }
}

/* sets the POOM's clock to hh:mm:00 today (the date is kept if it was set, else Jan 1 2027) */
static void spook_clock_set_(int hh, int mm)
{
    time_t t = time(NULL);
    struct tm lt;
    if (t > (time_t)1767225600)
    {
        (void)localtime_r(&t, &lt);
    }
    else
    {
        (void)memset(&lt, 0, sizeof(lt));
        lt.tm_year = 127;   /* 2027 */
        lt.tm_mday = 1;
        s_date_made_up = true;
    }
    lt.tm_hour = hh;
    lt.tm_min = mm;
    lt.tm_sec = 0;
    const struct timeval tv = {.tv_sec = mktime(&lt), .tv_usec = 0};
    (void)settimeofday(&tv, NULL);
    spook_clock_check_();
}

/* time of day for an entry, in seconds since midnight */
static int32_t spook_clock_of_(uint32_t t_ms)
{
    int64_t s = s_clock_at_start_s + (int64_t)(t_ms / 1000U);
    s %= 86400;
    return (int32_t)((s < 0) ? s + 86400 : s);
}

static void spook_fmt_time_(uint32_t t_ms, char *out, size_t len)
{
    if (s_clock_known)
    {
        const int32_t c = spook_clock_of_(t_ms);
        (void)snprintf(out, len, "%02d:%02d", (int)(c / 3600), (int)((c / 60) % 60));
        return;
    }
    const uint32_t s = t_ms / 1000U;
    (void)snprintf(out, len, "%02lu:%02lu", (unsigned long)(s / 60U), (unsigned long)(s % 60U));
}


/* EVIDENCE saves itself: every entry goes straight into /sdcard/polterpoom/case_N.txt as it
   happens, so nothing is lost if the battery runs flat. One case file each time PolterPoom opens,
   made with the first entry (its own numbering, so a case file never takes a hunt's number). */
#define s_case_path (s_session->case_path)
#define s_case_retry_us (s_session->case_retry_us)
static void spook_case_line_(FILE *f, const spook_ev_t *e)
{
    const uint32_t es = e->t_ms / 1000U;
    if (s_clock_known)
    {
        const int32_t c = spook_clock_of_(e->t_ms);
        const int h12 = ((c / 3600) % 12 == 0) ? 12 : (int)((c / 3600) % 12);
        fprintf(f, "%2d:%02d:%02d %s  +%02lu:%02lu  %-5s %s\n", h12, (int)((c / 60) % 60), (int)(c % 60),
                (c >= 43200) ? "PM" : "AM", (unsigned long)(es / 60U), (unsigned long)(es % 60U),
                spook_ev_label_(e->type), e->text);
    }
    else
    {
        fprintf(f, "+%02lu:%02lu  %-5s %s\n", (unsigned long)(es / 60U), (unsigned long)(es % 60U),
                spook_ev_label_(e->type), e->text);
    }
}

static void spook_case_append_(void)
{
    if (s_log_count <= 0)
    {
        return;
    }
    if (s_case_path[0] != '\0')
    {
        errno = 0;
        FILE *f = fopen(s_case_path, "a");
        if (f != NULL)
        {
            spook_case_line_(f, &s_log[s_log_count - 1]);
            spook_save_close_(f);
        }
        else
        {
            spook_save_note_(false, errno);
        }
        return;
    }
    /* the first entry: make the file, and write everything on the list so far */
    const int64_t now = esp_timer_get_time();
    if (now < s_case_retry_us)
    {
        return;
    }
    s_case_retry_us = now + 30000000LL;   /* no card yet: look again in 30 seconds, not every entry */
    sd_card_begin();
    if (!sd_card_is_mounted() && (sd_card_mount() != ESP_OK))
    {
        return;
    }
    (void)sd_card_create_dir("polterpoom");
    char path[48];
    int n = 1;
    for (; n < 1000; ++n)
    {
        (void)snprintf(path, sizeof(path), "/sdcard/polterpoom/case_%d.txt", n);
        FILE *t = fopen(path, "r");
        if (t == NULL)
        {
            break;
        }
        fclose(t);
        if ((n & 31) == 0)
        {
            vTaskDelay(1);
        }
    }
    if (n >= 1000)
    {
        return;
    }
    FILE *f = fopen(path, "w");
    if (f == NULL)
    {
        return;
    }
    fprintf(f, "POLTERPOOM CASE FILE %d\n", n);
    fprintf(f, "Everything on the EVIDENCE list, written as it happened.\n");
    fprintf(f, "Senses: Bluetooth, Wi-Fi and Zigbee traffic, raw radio energy (16 channels),\n"
               "        Wi-Fi field motion, chip temperature, knocks and vibration.\n"
               "        Phones, watches and earbuds are ignored. The RF meter reads radio,\n"
               "        not the mains-frequency fields a K-II reads.\n");
    fprintf(f, "Each line: the time of day (once the clock is set), the time since PolterPoom\n"
               "opened, the type and the reading. Hunts also save their own hunt_N.txt.\n\n");
    for (int i = 0; i < s_log_count; ++i)
    {
        spook_case_line_(f, &s_log[i]);
    }
    spook_save_close_(f);
    if (s_save_err == 0U)
    {
        (void)snprintf(s_case_path, sizeof(s_case_path), "%s", path);
    }
}

/* "9:15:03 PM  +1:02:40  KNCK  KNOCK x3": the time of day (if the clock is set), then how long
   since `origin_ms` (the start of the hunt), then the entry */
static void spook_fmt_entry_(uint32_t t_ms, uint8_t type, const char *text, char *out, size_t len)
{
    const uint32_t es = ((t_ms > s_hunt_start_ms) ? (t_ms - s_hunt_start_ms) : 0U) / 1000U;
    char into[16];
    (void)snprintf(into, sizeof(into), "+%lu:%02lu:%02lu", (unsigned long)(es / 3600U), (unsigned long)((es / 60U) % 60U),
                   (unsigned long)(es % 60U));
    if (s_clock_known)
    {
        const int32_t c = spook_clock_of_(t_ms);
        const int h12 = ((c / 3600) % 12 == 0) ? 12 : (int)((c / 3600) % 12);
        (void)snprintf(out, len, "%2d:%02d:%02d %s  %-9s %-5s %s", h12, (int)((c / 60) % 60), (int)(c % 60),
                       (c >= 43200) ? "PM" : "AM", into, spook_ev_label_(type), text);
    }
    else
    {
        (void)snprintf(out, len, "%-9s %-5s %s", into, spook_ev_label_(type), text);
    }
}


/* ---- The hunt recorder. Like the data loggers investigators leave running (Solus, EDI+), every
   sense is sampled for the whole hunt, not just the moments that crossed a line:
     - every 5 seconds the strongest reading of each sense goes into hunt_N.csv, which opens in
       Excel, Numbers or Google Sheets;
     - the whole hunt is also kept in 480 columns for the graphs. When they fill up, neighbours
       are merged, keeping the biggest reading, so ten minutes and a whole night both fit;
     - at the end it's drawn as a seismograph, one trace per sense, on the POOM (HUNT: GRAPH)
       and into hunt_N.png, a picture that opens on any phone or computer. ---- */
enum
{
    REC_RADIO = 1, REC_TEMP = 2, REC_MOVED = 4, REC_FIELD = 8, REC_KNOCK = 16,
    REC_ALARM = 32, REC_MARK = 64, REC_ANSWER = 128, REC_HUMAN = 256
};
#define s_rec (s_session->rec)
#define s_rec_n (s_session->rec_n)
#define s_rec_spc (s_session->rec_spc)
#define s_rec_k (s_session->rec_k)
#define s_rec_cur (s_session->rec_cur)
#define s_rec_cur_any (s_session->rec_cur_any)
#define s_rec_knocks_seen (s_session->rec_knocks_seen)
#define s_rec_csv (s_session->rec_csv)
#define s_rec_marks (s_session->rec_marks)
#define s_rec_mark_n (s_session->rec_mark_n)

static void spook_rec_max_(spook_rec_t *d, const spook_rec_t *v)
{
    d->pres = (v->pres > d->pres) ? v->pres : d->pres;
    d->temp = (abs(v->temp) > abs(d->temp)) ? v->temp : d->temp;
    d->rf = (v->rf > d->rf) ? v->rf : d->rf;
    d->move = (v->move > d->move) ? v->move : d->move;
    d->field = (v->field > d->field) ? v->field : d->field;
    const int kn = (int)d->knock + (int)v->knock;
    d->knock = (uint8_t)((kn > 255) ? 255 : kn);
    d->flags |= v->flags;
}

/* "9:06:40 PM" (or "9:06 PM"), or "+1:02:40" into the hunt when the clock isn't set */
static void spook_clock12_(uint32_t t_ms, bool secs, char *out, size_t len)
{
    if (s_clock_known)
    {
        const int32_t c = spook_clock_of_(t_ms);
        const int h12 = ((c / 3600) % 12 == 0) ? 12 : (int)((c / 3600) % 12);
        if (secs)
        {
            (void)snprintf(out, len, "%d:%02d:%02d %s", h12, (int)((c / 60) % 60), (int)(c % 60), (c >= 43200) ? "PM" : "AM");
        }
        else
        {
            (void)snprintf(out, len, "%d:%02d %s", h12, (int)((c / 60) % 60), (c >= 43200) ? "PM" : "AM");
        }
        return;
    }
    const uint32_t es = ((t_ms > s_hunt_start_ms) ? (t_ms - s_hunt_start_ms) : 0U) / 1000U;
    if (secs)
    {
        (void)snprintf(out, len, "+%lu:%02lu:%02lu", (unsigned long)(es / 3600U), (unsigned long)((es / 60U) % 60U), (unsigned long)(es % 60U));
    }
    else
    {
        (void)snprintf(out, len, "+%lu:%02lu", (unsigned long)(es / 3600U), (unsigned long)((es / 60U) % 60U));
    }
}

static void spook_rec_reset_(void)
{
    (void)memset(s_rec, 0, sizeof(*s_rec) * SPOOK_REC_N);
    (void)memset(&s_rec_cur, 0, sizeof(s_rec_cur));
    s_rec_n = 0;
    s_rec_spc = 1U;
    s_rec_k = 0U;
    s_rec_cur_any = false;
    s_rec_knocks_seen = s_knocks_total;
    s_rec_csv[0] = '\0';
    s_rec_mark_n = 0;
    s_rec_on = true;
}

/* which moments the graph keeps first when it runs out of room */
static int spook_rec_mark_prio_(spook_ev_type_t type)
{
    if ((type == EV_PRESENCE) || (type == EV_ANSWER) || (type == EV_OBJECT))
    {
        return 2;
    }
    return (type == EV_MARK) ? 1 : 0;
}

static void spook_rec_note_(spook_ev_type_t type, const char *text)
{
    const int c = spook_sense_class_(type);
    uint16_t fl = (c >= 0) ? (uint16_t)(1U << c) : 0U;
    fl |= (type == EV_PRESENCE) ? REC_ALARM : 0U;
    fl |= (type == EV_MARK) ? REC_MARK : 0U;
    fl |= (type == EV_ANSWER) ? REC_ANSWER : 0U;
    s_rec_cur.flags |= fl;
    s_rec_cur_any = true;
    if ((type == EV_PRESENCE) || (type == EV_MARK) || (type == EV_ANSWER) || (type == EV_COLD) || (type == EV_OBJECT) || (type == EV_HUMAN))
    {
        const uint32_t now_ms = (uint32_t)((esp_timer_get_time() - s_start_us) / 1000);
        if (s_rec_mark_n >= SPOOK_REC_MARKS)
        {
            /* full: let go of the least important moment that sits closest to another one, so a
               long night still shows its alarms from start to finish (the .txt keeps them all) */
            int drop = SPOOK_REC_MARKS;   /* the new moment itself */
            int drop_p = spook_rec_mark_prio_(type);
            uint32_t drop_gap = now_ms - s_rec_marks[SPOOK_REC_MARKS - 1].t_ms;
            for (int j = 0; j < SPOOK_REC_MARKS; ++j)
            {
                /* the empty stretch left behind if this one went */
                const uint32_t before = (j > 0) ? s_rec_marks[j - 1].t_ms : ((s_hunt_start_ms < s_rec_marks[0].t_ms) ? s_hunt_start_ms : s_rec_marks[0].t_ms);
                const uint32_t after = (j + 1 < SPOOK_REC_MARKS) ? s_rec_marks[j + 1].t_ms : now_ms;
                const uint32_t gap = after - before;
                const int p = spook_rec_mark_prio_((spook_ev_type_t)s_rec_marks[j].type);
                if ((p < drop_p) || ((p == drop_p) && (gap < drop_gap)))
                {
                    drop = j;
                    drop_p = p;
                    drop_gap = gap;
                }
            }
            if (drop == SPOOK_REC_MARKS)
            {
                return;
            }
            (void)memmove(&s_rec_marks[drop], &s_rec_marks[drop + 1], (size_t)(SPOOK_REC_MARKS - 1 - drop) * sizeof(s_rec_marks[0]));
            s_rec_mark_n = SPOOK_REC_MARKS - 1;
        }
        spook_ev_t *m = &s_rec_marks[s_rec_mark_n++];
        m->t_ms = now_ms;
        m->type = (uint8_t)type;
        (void)snprintf(m->text, sizeof(m->text), "%s", text);
    }
}

/* one finished 5 s sample: into the spreadsheet and onto the graph */
static void spook_rec_close_sample_(void)
{
    if (s_rec_csv[0] != '\0')
    {
        FILE *f = fopen(s_rec_csv, "a");
        if (f != NULL)
        {
            char clk[16];
            spook_clock12_(s_hunt_start_ms + s_rec_k * SPOOK_REC_BASE_MS, true, clk, sizeof(clk));
            const uint32_t es = s_rec_k * (SPOOK_REC_BASE_MS / 1000U);
            fprintf(f, "%s,%lu:%02lu:%02lu,%d,%.1f,%d,%d,%d,%d,", clk, (unsigned long)(es / 3600U), (unsigned long)((es / 60U) % 60U),
                    (unsigned long)(es % 60U), s_rec_cur.pres, (double)s_rec_cur.temp / 10.0, s_rec_cur.rf, s_rec_cur.move,
                    s_rec_cur.field, s_rec_cur.knock);
            static const char *const names[9] = {"RADIO", "TEMP", "MOVED", "FIELD", "KNOCK", "ALARM", "MARK", "ANSWER", "HUMAN_LIKELY"};
            bool first = true;
            for (int b = 0; b < 9; ++b)
            {
                if (s_rec_cur.flags & (1U << b))
                {
                    fprintf(f, "%s%s", first ? "" : " ", names[b]);
                    first = false;
                }
            }
            fprintf(f, "\n");
            fclose(f);
        }
    }
    uint32_t col = s_rec_k / s_rec_spc;
    if (col >= SPOOK_REC_N)
    {
        /* full: merge neighbours, so each column covers twice as long */
        for (int i = 0; i < SPOOK_REC_N / 2; ++i)
        {
            spook_rec_t m = s_rec[2 * i];
            spook_rec_max_(&m, &s_rec[2 * i + 1]);
            s_rec[i] = m;
        }
        (void)memset(&s_rec[SPOOK_REC_N / 2], 0, sizeof(s_rec[0]) * (SPOOK_REC_N / 2));
        s_rec_spc *= 2U;
        col = s_rec_k / s_rec_spc;
    }
    spook_rec_max_(&s_rec[col], &s_rec_cur);
    s_rec_n = (int)col + 1;
    (void)memset(&s_rec_cur, 0, sizeof(s_rec_cur));
    s_rec_cur_any = false;
    s_rec_k++;
}

/* called every tick while a hunt runs, with what each sense reads right now */
static void spook_rec_feed_(uint32_t t_ms, float pres, float temp_c, int rf_db, float move, int field)
{
    if (!s_rec_on)
    {
        return;
    }
    const uint32_t rel = (t_ms > s_hunt_start_ms) ? (t_ms - s_hunt_start_ms) : 0U;
    while (rel >= (s_rec_k + 1U) * SPOOK_REC_BASE_MS)
    {
        spook_rec_close_sample_();
    }
    spook_rec_t v;
    (void)memset(&v, 0, sizeof(v));
    const float p = pres * 100.0f;
    v.pres = (uint8_t)((p < 0.0f) ? 0.0f : ((p > 100.0f) ? 100.0f : p + 0.5f));
    const float t = temp_c * 10.0f;
    v.temp = (int8_t)((t < -127.0f) ? -127.0f : ((t > 127.0f) ? 127.0f : t));
    v.rf = (uint8_t)((rf_db < 0) ? 0 : ((rf_db > 60) ? 60 : rf_db));
    const float m = move * 100.0f;
    v.move = (uint8_t)((m < 0.0f) ? 0.0f : ((m > 100.0f) ? 100.0f : m + 0.5f));
    v.field = (uint8_t)((field < 0) ? 0 : ((field > 100) ? 100 : field));
    const int kn = s_knocks_total - s_rec_knocks_seen;
    s_rec_knocks_seen = s_knocks_total;
    v.knock = (uint8_t)((kn < 0) ? 0 : ((kn > 255) ? 255 : kn));
    v.flags = s_human_active ? REC_HUMAN : 0U;
    spook_rec_max_(&s_rec_cur, &v);
    s_rec_cur_any = true;
}

static void spook_rec_png_(void);
static void spook_hunt_report_(void);
#define s_hunt_rebuilt (s_session->hunt_rebuilt)

/* Starts a hunt's own file: hunt_N.txt, with a header; every entry is added as it happens. */
static void spook_hunt_open_(void)
{
    s_hunt_path[0] = '\0';
    (void)memset(s_hunt_counts, 0, sizeof(s_hunt_counts));
    s_hunt_alarms = 0;
    s_hunt_answers = 0;
    s_hunt_questions = 0;
    s_hunt_quiet_hits = 0;
    s_hunt_agree3 = 0;
    s_hunt_max_temp = 0.0f;
    s_hunt_max_temp_signed = 0.0f;
    s_hunt_max_rf_db = 0;
    s_hunt_max_act = 0;
    s_hunt_hot_ms = 0U;
    s_hunt_peak = 0.0f;
    s_hunt_peak_ms = 0U;
    s_hunt_start_ms = (uint32_t)((esp_timer_get_time() - s_start_us) / 1000);
    s_hunt_len_ms = 0U;
    s_hunt_n = 0;
    s_hunt_human = 0;
    s_human_active = false;
    s_hunt_rebuilt = false;
    s_hunt_no_sd = true;   /* until the file is really open */
    s_save_err = 0U;
    s_save_gap = false;
    s_save_retry_us = 0;
    s_save_seen = 0U;
    spook_rec_reset_();
    sd_card_begin();
    if (!sd_card_is_mounted() && (sd_card_mount() != ESP_OK))
    {
        return;   /* no card: the hunt still runs and the report still shows, but says NOT SAVED */
    }
    (void)sd_card_create_dir("polterpoom");
    char path[48];
    int n = 1;
    for (; n < 1000; ++n)
    {
        (void)snprintf(path, sizeof(path), "/sdcard/polterpoom/hunt_%d.txt", n);
        FILE *t = fopen(path, "r");
        if (t == NULL)
        {
            break;
        }
        fclose(t);
        if ((n & 31) == 0)
        {
            vTaskDelay(1);
        }
    }
    FILE *f = fopen(path, "w");
    if (f == NULL)
    {
        return;
    }
    fprintf(f, "POLTERPOOM HUNT %d\n", n);
    fprintf(f, "Written live while the POOM watched on its own. The report is at the end.\n");
    if (s_clock_known)
    {
        const time_t now_t = time(NULL);
        struct tm lt;
        (void)localtime_r(&now_t, &lt);
        char date[20] = "";
        if (!s_date_made_up)
        {
            (void)strftime(date, sizeof(date), "  (%Y-%m-%d)", &lt);
        }
        const int32_t c = spook_clock_of_(s_hunt_start_ms);
        fprintf(f, "Started  %d:%02d %s%s\n", ((c / 3600) % 12 == 0) ? 12 : (int)((c / 3600) % 12),
                (int)((c / 60) % 60), (c >= 43200) ? "PM" : "AM", date);
    }
    fprintf(f, "The first 3 and a half minutes learn the empty room.\n\n");
    fprintf(f, s_clock_known ? "CLOCK        INTO HUNT TYPE  READING\n" : "INTO HUNT TYPE  READING\n");
    spook_save_close_(f);
    (void)snprintf(s_hunt_path, sizeof(s_hunt_path), "%s", path);
    s_hunt_n = n;
    s_hunt_no_sd = (s_save_err != 0U);
    /* the spreadsheet: one row every 5 seconds */
    (void)snprintf(s_rec_csv, sizeof(s_rec_csv), "/sdcard/polterpoom/hunt_%d.csv", n);
    FILE *c = fopen(s_rec_csv, "w");
    if (c == NULL)
    {
        s_rec_csv[0] = '\0';
        return;
    }
    fprintf(c, "clock,into_hunt,presence_pct,temp_change_c,radio_spike_db,poom_moved,wifi_field,knocks,events\n");
    spook_save_close_(c);
}

/* Ends the hunt: the report goes at the end of its file. */
static void spook_hunt_close_(void)
{
    const uint32_t now_ms = (uint32_t)((esp_timer_get_time() - s_start_us) / 1000);
    s_hunt_len_ms = now_ms - s_hunt_start_ms;
    s_human_active = false;
    if (s_rec_on)
    {
        if (s_rec_cur_any || (s_rec_n == 0))
        {
            spook_rec_close_sample_();   /* the last few seconds */
        }
        s_rec_on = false;
    }
    spook_hunt_report_();
    s_hunt_path[0] = '\0';
}

/* the report at the end of hunt_N.txt, and the graph hunt_N.png */
static void spook_hunt_report_(void)
{
    if (s_hunt_path[0] != '\0')
    {
        FILE *f = fopen(s_hunt_path, "a");
        if (f != NULL)
        {
            const uint32_t ls = s_hunt_len_ms / 1000U;
            spook_score_t sc;
            spook_encounter_score_(&sc);
            fprintf(f, "\nREPORT\n");
            if (s_hunt_rebuilt)
            {
                fprintf(f, "(Rebuilt from this file and hunt_%d.csv the next time PolterPoom opened: the hunt\n"
                           " stopped before END HUNT, most likely a flat battery. Readings are taken every 5\n"
                           " seconds, so the totals can differ slightly from a hunt that ended normally.)\n", s_hunt_n);
            }
            fprintf(f, "%s\n", spook_verdict_(&sc));
            fprintf(f, "Encounter strength %d/100 (%s)\n", sc.total, spook_score_word_(sc.total));
            fprintf(f, "  peak presence %d/35, senses fired %d/20 (%d of 5), agreement %d/15,\n"
                       "  magnitude %d/15, persistence %d/10, answers %d/5\n",
                    sc.peak, sc.breadth, sc.senses_fired, sc.agree, sc.magnitude, sc.persist, sc.answers);
            fprintf(f, "Biggest temp change %+.1f C, biggest radio spike %d dB, field %s\n",
                    (double)s_hunt_max_temp_signed, s_hunt_max_rf_db,
                    (s_hunt_max_act >= 3) ? "walking" : ((s_hunt_max_act == 2) ? "shifting" : ((s_hunt_max_act == 1) ? "someone still" : "calm")));
            fprintf(f, "Watched         %lu:%02lu:%02lu\n", (unsigned long)(ls / 3600U), (unsigned long)((ls / 60U) % 60U),
                    (unsigned long)(ls % 60U));
            char when[16];
            if (s_clock_known)
            {
                const int32_t c = spook_clock_of_(s_hunt_peak_ms);
                (void)snprintf(when, sizeof(when), "%d:%02d %s", ((c / 3600) % 12 == 0) ? 12 : (int)((c / 3600) % 12),
                               (int)((c / 60) % 60), (c >= 43200) ? "PM" : "AM");
            }
            else
            {
                spook_fmt_time_(s_hunt_peak_ms, when, sizeof(when));
            }
            fprintf(f, "Peak presence   %d%%%s%s\n", (int)(s_hunt_peak * 100.0f + 0.5f),
                    (s_hunt_peak > 0.0f) ? " at " : "", (s_hunt_peak > 0.0f) ? when : "");
            fprintf(f, "Alarms          %d\n", s_hunt_alarms);
            fprintf(f, "Senses agreed   %d time(s)\n", s_hunt_counts[5]);
            fprintf(f, "Answers         %d\n", s_hunt_answers);
            fprintf(f, "Questions       %d   Quiet hits %d\n", s_hunt_questions, s_hunt_quiet_hits);
            if (s_save_gap)
            {
                fprintf(f, "SD saving       %s\n", (s_save_err == 1U) ? "FULL" : "INTERRUPTED");
            }
            fprintf(f, "Radio %d   Temp %d   Moved %d   Field %d   Knocks %d\n", s_hunt_counts[0], s_hunt_counts[1],
                    s_hunt_counts[2], s_hunt_counts[3], s_hunt_counts[4]);
            fprintf(f, "Human likely    %d time(s) (a phone or watch arriving, walking, footsteps or breathing\n"
                       "                together: left out of the score)\n", s_hunt_human);
            fprintf(f, "\nThe graph of the whole hunt: hunt_%d.png (a picture: opens on any phone or computer).\n"
                       "Every reading, every 5 seconds: hunt_%d.csv (opens in Excel or Numbers).\n", s_hunt_n, s_hunt_n);
            spook_save_close_(f);
        }
        spook_rec_png_();
    }
}

/* ---- Unfinished hunts ----
   A hunt writes hunt_N.txt and hunt_N.csv as it goes, but the report and the graph only come at
   END HUNT. If the battery dies first, the next time PolterPoom opens it finds every hunt_N.txt
   with no REPORT and rebuilds the rest: the readings from the .csv, the events from the .txt. */

/* "+1:02:40" or "9:06:40" -> seconds; false if it isn't a time */
static bool spook_parse_hms_(const char *t, uint32_t *out)
{
    unsigned h = 0, m = 0, sec = 0;
    if (*t == '+')
    {
        t++;
    }
    if (sscanf(t, "%u:%u:%u", &h, &m, &sec) != 3)
    {
        return false;
    }
    *out = (uint32_t)(h * 3600U + m * 60U + sec);
    return true;
}

static int spook_ev_from_label_(const char *lbl)
{
    for (int k = 0; k < (int)EV_COUNT; ++k)
    {
        if (strcmp(spook_ev_label_((uint8_t)k), lbl) == 0)
        {
            return k;
        }
    }
    return -1;
}

/* rebuild hunt n; true if it was unfinished and is now done */
static bool spook_hunt_rebuild_(int n)
{
    char path[48];
    (void)snprintf(path, sizeof(path), "/sdcard/polterpoom/hunt_%d.txt", n);
    FILE *f = fopen(path, "r");
    if (f == NULL)
    {
        return false;
    }
    /* scratch for reading the files back: taken only while a hunt is rebuilt, then given back */
    typedef struct
    {
        char line[160];
        uint8_t human[1024];   /* which 5 s samples were "human likely" (up to 11 hours) */
        spook_ev_t evs[SPOOK_REC_MARKS * 3];
    } spook_rebuild_scratch_t;
    spook_rebuild_scratch_t *rb = (spook_rebuild_scratch_t *)calloc(1, sizeof(*rb));
    if (rb == NULL)
    {
        fclose(f);
        return false;
    }
    char *const line = rb->line;
    uint8_t *const human = rb->human;
    spook_ev_t *const evs = rb->evs;
    bool finished = false;
    bool clock = false;
    int32_t start_tod = 0;
    uint32_t rebuild_lines = 0U;
    /* first look: is it finished, and when did it start? */
    while (fgets(line, sizeof(rb->line), f) != NULL)
    {
        if (((++rebuild_lines) & 31U) == 0U)
        {
            vTaskDelay(1);
        }
        unsigned h = 0, m = 0;
        char ap[3] = "";
        if (strncmp(line, "REPORT", 6) == 0)
        {
            finished = true;
            break;
        }
        if ((sscanf(line, "Started %u:%u %2s", &h, &m, ap) == 3) && (h >= 1U) && (h <= 12U))
        {
            clock = true;
            start_tod = (int32_t)(((h % 12U) + ((ap[0] == 'P') ? 12U : 0U)) * 3600U + m * 60U);
        }
    }
    if (finished)
    {
        fclose(f);
        free(rb);
        return false;
    }

    /* a clean slate, as if this hunt had just run */
    (void)memset(s_hunt_counts, 0, sizeof(s_hunt_counts));
    s_hunt_alarms = 0;
    s_hunt_answers = 0;
    s_hunt_agree3 = 0;
    s_hunt_max_temp = 0.0f;
    s_hunt_max_temp_signed = 0.0f;
    s_hunt_max_rf_db = 0;
    s_hunt_max_act = 0;
    s_hunt_hot_ms = 0U;
    s_hunt_peak = 0.0f;
    s_hunt_peak_ms = 0U;
    s_hunt_human = 0;
    s_hunt_start_ms = 0U;
    s_hunt_n = n;
    s_hunt_rebuilt = true;
    spook_rec_reset_();
    s_rec_on = false;
    s_rec_csv[0] = '\0';   /* the .csv is read, never added to */
    s_clock_known = clock;
    s_clock_at_start_s = start_tod;
    s_date_made_up = true;   /* the date it ran isn't known now */

    /* the readings, every 5 seconds */
    char csv[48];
    (void)snprintf(csv, sizeof(csv), "/sdcard/polterpoom/hunt_%d.csv", n);
    FILE *c = fopen(csv, "r");
    int knocks = 0;
    uint32_t csv_lines = 0U;
    if (c != NULL)
    {
        while (fgets(line, sizeof(rb->line), c) != NULL)
        {
            if (((++csv_lines) & 31U) == 0U)
            {
                vTaskDelay(1);
            }
            /* clock,into_hunt,presence_pct,temp_change_c,radio_spike_db,poom_moved,wifi_field,knocks,events */
            char *fld[9] = {0};
            int nf = 0;
            line[strcspn(line, "\r\n")] = '\0';
            for (char *q = line; (q != NULL) && (nf < 9); ++nf)
            {
                fld[nf] = q;
                q = strchr(q, ',');
                if (q != NULL)
                {
                    *q++ = '\0';
                }
            }
            uint32_t es = 0U;
            if ((nf < 8) || !spook_parse_hms_(fld[1], &es))
            {
                continue;   /* the heading, or a line cut short when the power went */
            }
            (void)memset(&s_rec_cur, 0, sizeof(s_rec_cur));
            const int pres = atoi(fld[2]);
            const float tc = strtof(fld[3], NULL);
            s_rec_cur.pres = (uint8_t)((pres < 0) ? 0 : ((pres > 100) ? 100 : pres));
            s_rec_cur.temp = (int8_t)((tc * 10.0f < -127.0f) ? -127 : ((tc * 10.0f > 127.0f) ? 127 : (int)(tc * 10.0f)));
            s_rec_cur.rf = (uint8_t)atoi(fld[4]);
            s_rec_cur.move = (uint8_t)atoi(fld[5]);
            s_rec_cur.field = (uint8_t)atoi(fld[6]);
            s_rec_cur.knock = (uint8_t)atoi(fld[7]);
            static const char *const names[9] = {"RADIO", "TEMP", "MOVED", "FIELD", "KNOCK", "ALARM", "MARK", "ANSWER", "HUMAN_LIKELY"};
            for (int b = 0; (b < 9) && (nf > 8); ++b)
            {
                if (strstr(fld[8], names[b]) != NULL)
                {
                    s_rec_cur.flags |= (uint16_t)(1U << b);
                }
            }
            knocks += s_rec_cur.knock;
            const uint32_t si = es / (SPOOK_REC_BASE_MS / 1000U);
            if ((s_rec_cur.flags & REC_HUMAN) && (si < 8U * sizeof(rb->human)))
            {
                human[si / 8U] |= (uint8_t)(1U << (si % 8U));   /* a living person was the likely cause here */
            }
            const uint32_t t_ms = es * 1000U;
            if ((float)s_rec_cur.pres / 100.0f > s_hunt_peak)
            {
                s_hunt_peak = (float)s_rec_cur.pres / 100.0f;
                s_hunt_peak_ms = t_ms;
            }
            s_hunt_hot_ms += (s_rec_cur.pres >= 50U) ? SPOOK_REC_BASE_MS : 0U;
            if (fabsf(tc) > s_hunt_max_temp)
            {
                s_hunt_max_temp = fabsf(tc);
                s_hunt_max_temp_signed = tc;
            }
            s_hunt_max_rf_db = ((int)s_rec_cur.rf > s_hunt_max_rf_db) ? (int)s_rec_cur.rf : s_hunt_max_rf_db;
            s_rec_k = es / (SPOOK_REC_BASE_MS / 1000U);
            spook_rec_close_sample_();   /* onto the graph (s_rec_csv is empty: nothing is written) */
        }
        fclose(c);
    }
    /* the events: counts for the score, and the moments for the graph */
    rewind(f);
    int nev = 0;
    uint32_t event_lines = 0U;
    while (fgets(line, sizeof(rb->line), f) != NULL)
    {
        if (((++event_lines) & 31U) == 0U)
        {
            vTaskDelay(1);
        }
        char a[16] = "", b[16] = "", c[16] = "", d[16] = "", text[40] = "";
        uint32_t es = 0U;
        const char *lbl = NULL;
        const char *rest = NULL;
        line[strcspn(line, "\r\n")] = '\0';
        if (clock && (sscanf(line, "%15s %15s %15s %15s", a, b, c, d) == 4) && ((b[0] == 'A') || (b[0] == 'P')) &&
            spook_parse_hms_(c, &es))
        {
            lbl = d;
            rest = strstr(line, c);
        }
        else if ((line[0] == '+') && (sscanf(line, "%15s %15s", a, b) == 2) && spook_parse_hms_(a, &es))
        {
            lbl = b;
            rest = line;
        }
        if (lbl == NULL)
        {
            continue;
        }
        const int type = spook_ev_from_label_(lbl);
        if (type < 0)
        {
            continue;
        }
        /* the text is whatever follows the label */
        const char *lp = strstr(rest, lbl);
        if (lp != NULL)
        {
            lp += strlen(lbl);
            while (*lp == ' ')
            {
                lp++;
            }
            (void)snprintf(text, sizeof(text), "%s", lp);
        }
        /* while a living person was the likely cause, a live hunt logged but didn't count: same here */
        const uint32_t si = es / (SPOOK_REC_BASE_MS / 1000U);
        const bool was_human = (si < 8U * 1024U) && ((human[si / 8U] >> (si % 8U)) & 1U) && (type != EV_HUMAN);
        const int cls = spook_sense_class_((spook_ev_type_t)type);
        if ((cls >= 0) && !was_human)
        {
            s_hunt_counts[cls]++;
        }
        switch (was_human ? -1 : type)
        {
            case EV_CONFIRM:
                s_hunt_counts[5]++;
                s_hunt_agree3 += (text[0] >= '3') ? 1 : 0;
                break;
            case EV_ANSWER: s_hunt_answers++; break;
            case EV_PRESENCE: s_hunt_alarms++; break;
            case EV_HUMAN: s_hunt_human++; break;
            case EV_DISTURB:
            {
                const int act = (strncmp(text, "WALK", 4) == 0) ? 3 : ((strncmp(text, "SHIFT", 5) == 0) ? 2 : 1);
                s_hunt_max_act = (act > s_hunt_max_act) ? act : s_hunt_max_act;
                break;
            }
            default: break;
        }
        if (((type == EV_PRESENCE) || (type == EV_MARK) || (type == EV_ANSWER) || (type == EV_COLD) ||
             (type == EV_OBJECT) || (type == EV_HUMAN)) && (nev < (int)(sizeof(rb->evs) / sizeof(rb->evs[0]))))
        {
            evs[nev].t_ms = es * 1000U;
            evs[nev].type = (uint8_t)type;
            (void)snprintf(evs[nev].text, sizeof(evs[nev].text), "%s", text);
            nev++;
        }
    }
    fclose(f);
    /* the graph keeps the most important moments if there are too many: alarms and answers, then
       your marks, then the rest, in time order */
    s_rec_mark_n = 0;
    for (int prio = 2; prio >= 0; --prio)
    {
        for (int i = 0; (i < nev) && (s_rec_mark_n < SPOOK_REC_MARKS); ++i)
        {
            if (spook_rec_mark_prio_((spook_ev_type_t)evs[i].type) == prio)
            {
                s_rec_marks[s_rec_mark_n++] = evs[i];
            }
        }
    }
    for (int i = 1; i < s_rec_mark_n; ++i)
    {
        for (int j = i; (j > 0) && (s_rec_marks[j - 1].t_ms > s_rec_marks[j].t_ms); --j)
        {
            const spook_ev_t t = s_rec_marks[j];
            s_rec_marks[j] = s_rec_marks[j - 1];
            s_rec_marks[j - 1] = t;
        }
    }
    free(rb);   /* the files are read: the scratch goes back before the report and its picture */

    s_hunt_len_ms = s_rec_k * SPOOK_REC_BASE_MS;
    const int saved_knocks = s_knocks_total;
    s_knocks_total = knocks;   /* the graph's "IN ALL" */
    (void)snprintf(s_hunt_path, sizeof(s_hunt_path), "%s", path);
    spook_hunt_report_();
    s_hunt_path[0] = '\0';
    s_knocks_total = saved_knocks;
    return true;
}

/* looks for unfinished hunts and finishes them; returns how many (and the last one's number) */
static int spook_hunt_recover_(int *last)
{
    if (!sd_card_is_mounted())
    {
        return 0;
    }
    const bool clock_known = s_clock_known;
    const int64_t clock_at = s_clock_at_start_s;
    const bool made_up = s_date_made_up;
    int fixed = 0;
    int missing = 0;
    for (int n = 1; (n < 1000) && (missing < 15); ++n)
    {
        char path[48];
        (void)snprintf(path, sizeof(path), "/sdcard/polterpoom/hunt_%d.txt", n);
        FILE *t = fopen(path, "r");
        if (t == NULL)
        {
            missing++;
            continue;
        }
        fclose(t);
        missing = 0;
        if (spook_hunt_rebuild_(n))
        {
            fixed++;
            *last = n;
        }
    }
    /* back to this session's own clock */
    s_clock_known = clock_known;
    s_clock_at_start_s = clock_at;
    s_date_made_up = made_up;
    s_hunt_rebuilt = false;
    return fixed;
}

/* ======================================================================== */
/* Drawing                                                                  */
/* ======================================================================== */

/* ======================================================================== */
/* Animation helpers                                                        */
/* ======================================================================== */

#define s_frame (s_session->frame)

/* 2x2 ordered dither: level 0 = nothing, 4 = solid. Gives grey shades on a 1-bit screen. */
static bool spook_dither_(int16_t x, int16_t y, int level)
{
    static const uint8_t order[4] = {0, 2, 3, 1};
    return level > (int)order[((y & 1) << 1) | (x & 1)];
}

/* a line drawn in a dithered shade (used for fading trails) */
static void spook_line_d_(int16_t x0, int16_t y0, int16_t x1, int16_t y1, int level)
{
    int dx = abs(x1 - x0), sx = (x0 < x1) ? 1 : -1, dy = -abs(y1 - y0), sy = (y0 < y1) ? 1 : -1, e = dx + dy;
    for (;;)
    {
        if (spook_dither_(x0, y0, level))
        {
            poom_arduboy_draw_pixel(x0, y0, WHITE);
        }
        if ((x0 == x1) && (y0 == y1))
        {
            break;
        }
        const int e2 = 2 * e;
        if (e2 >= dy)
        {
            e += dy;
            x0 = (int16_t)(x0 + sx);
        }
        if (e2 <= dx)
        {
            e += dx;
            y0 = (int16_t)(y0 + sy);
        }
    }
}

/* a progress bar with diagonal stripes that crawl along it ("working on it") */
static void spook_busy_bar_(int16_t x, int16_t y, int16_t w, int16_t h, float frac)
{
    frac = (frac < 0.0f) ? 0.0f : ((frac > 1.0f) ? 1.0f : frac);
    poom_arduboy_draw_rect(x, y, w, h, WHITE);
    const int16_t fill = (int16_t)((float)(w - 4) * frac);
    for (int16_t i = 0; i < fill; ++i)
    {
        for (int16_t j = 0; j < h - 4; ++j)
        {
            if (((i + j + (int16_t)(s_frame / 2U)) & 3) < 2)
            {
                poom_arduboy_draw_pixel((int16_t)(x + 2 + i), (int16_t)(y + 2 + j), WHITE);
            }
        }
    }
}

/* ease a shown value toward its target so numbers and bars glide instead of jumping */
static float spook_ease_(float shown, float target, float rate)
{
    return shown + (target - shown) * rate;
}

static void spook_text_(int16_t x, int16_t y, const char *t)
{
    poom_arduboy_set_text_size(1);
    poom_arduboy_set_cursor(x, y);
    (void)poom_arduboy_print(t);
}

/* The compact UI font and key icons are shared by all applications. Keep these
   wrappers during migration so the rest of PolterPoom remains readable. */
typedef poom_ui_glyph_t spook_hglyph_t;

static const spook_hglyph_t *spook_hglyph_(char c)
{
    return poom_ui_glyph_get(c);
}

/* ---- hunt_N.png: the whole hunt as a colour seismograph picture, saved next to the log.
   A PNG opens anywhere a JPEG does (phone photos, any computer, any browser) and keeps thin lines
   and lettering sharp. It's drawn a strip of 16 rows at a time, so it needs only ~10 KB of memory,
   and written uncompressed (about 450 KB), so no compression library is needed. The colours are
   the same as the POOM's lights. ---- */
#define SPOOK_PNG_W (1200)
#define SPOOK_PNG_H (790)
#define SPOOK_PNG_BAND (16)
#define SPOOK_PNG_ROW (1 + SPOOK_PNG_W / 2)   /* filter byte + 4-bit pixels */
enum
{
    PC_BG = 0, PC_GRID, PC_DIM, PC_MID, PC_WHITE, PC_RED, PC_BLUE, PC_CYAN,
    PC_ORANGE, PC_VIOLET, PC_YELLOW, PC_GREEN, PC_LIME, PC_AMBER, PC_DASH, PC_FIELD
};
static const uint8_t s_png_pal[16][3] = {
    {11, 13, 16}, {28, 33, 40}, {93, 102, 112}, {154, 163, 173}, {242, 242, 242}, {255, 77, 77},
    {90, 150, 255}, {56, 214, 255}, {255, 140, 40}, {190, 110, 255}, {255, 210, 63}, {80, 225, 110},
    {225, 225, 80}, {255, 179, 71}, {44, 51, 60}, {235, 240, 255}};
#define SPOOK_PNG_BAND_BYTES (SPOOK_PNG_BAND * SPOOK_PNG_ROW)
/* the strip being drawn: borrowed only while the picture is written, so the memory is free
   for the Wi-Fi radio the rest of the time */
#define s_png_band (s_session->png_band)
#define s_png_y0 (s_session->png_y0)
#define s_png_crc (s_session->png_crc)

static void spook_png_px_(int x, int y, uint8_t c)
{
    const int r = y - s_png_y0;
    if ((s_png_band == NULL) || (x < 0) || (x >= SPOOK_PNG_W) || (r < 0) || (r >= SPOOK_PNG_BAND))
    {
        return;
    }
    uint8_t *b = &s_png_band[r * SPOOK_PNG_ROW + 1 + x / 2];
    *b = (x & 1) ? (uint8_t)((*b & 0xF0U) | c) : (uint8_t)((*b & 0x0FU) | (uint8_t)(c << 4));
}

static void spook_png_rect_(int x, int y, int w, int h, uint8_t c)
{
    const int ya = (y > s_png_y0) ? y : s_png_y0;
    const int yb = ((y + h) < (s_png_y0 + SPOOK_PNG_BAND)) ? (y + h) : (s_png_y0 + SPOOK_PNG_BAND);
    for (int yy = ya; yy < yb; ++yy)
    {
        for (int xx = x; xx < x + w; ++xx)
        {
            spook_png_px_(xx, yy, c);
        }
    }
}

static void spook_png_line_(int x0, int y0, int x1, int y1, uint8_t c)
{
    const int lo = (y0 < y1) ? y0 : y1, hi = (y0 < y1) ? y1 : y0;
    if ((hi + 1 < s_png_y0) || (lo - 1 >= s_png_y0 + SPOOK_PNG_BAND))
    {
        return;   /* not in this strip */
    }
    const int dx = abs(x1 - x0), dy = -abs(y1 - y0);
    const int sx = (x0 < x1) ? 1 : -1, sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;
    for (;;)
    {
        spook_png_px_(x0, y0, c);
        spook_png_px_(x0, y0 + 1, c);   /* two pixels thick */
        if ((x0 == x1) && (y0 == y1))
        {
            break;
        }
        const int e2 = 2 * err;
        if (e2 >= dy)
        {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx)
        {
            err += dx;
            y0 += sy;
        }
    }
}

/* the POOM's own small font, blown up: chunky pixel lettering */
static int spook_png_text_w_(const char *t, int sc)
{
    int w = 0;
    for (; *t != '\0'; ++t)
    {
        const spook_hglyph_t *g = spook_hglyph_((char)toupper((unsigned char)*t));
        w += ((g != NULL) ? g->width : 2) * sc + sc;
    }
    return (w > 0) ? w - sc : 0;
}

static void spook_png_text_(int x, int y, const char *t, int sc, uint8_t c)
{
    if ((y + 5 * sc < s_png_y0) || (y >= s_png_y0 + SPOOK_PNG_BAND))
    {
        return;
    }
    for (; *t != '\0'; ++t)
    {
        const spook_hglyph_t *g = spook_hglyph_((char)toupper((unsigned char)*t));
        if (g != NULL)
        {
            for (int r = 0; r < 5; ++r)
            {
                for (int k = 0; k < g->width; ++k)
                {
                    if (g->rows[r] & (1U << k))
                    {
                        spook_png_rect_(x + k * sc, y + r * sc, sc, sc, c);
                    }
                }
            }
        }
        x += ((g != NULL) ? g->width : 2) * sc + sc;
    }
}

static uint32_t spook_png_crc_(uint32_t crc, const uint8_t *d, size_t n)
{
    crc = ~crc;
    for (size_t i = 0; i < n; ++i)
    {
        crc ^= d[i];
        for (int k = 0; k < 8; ++k)
        {
            crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
        }
    }
    return ~crc;
}

static void spook_png_put_(FILE *f, const uint8_t *d, size_t n)
{
    (void)fwrite(d, 1, n, f);
    s_png_crc = spook_png_crc_(s_png_crc, d, n);
}

static void spook_png_be32_(uint8_t *o, uint32_t v)
{
    o[0] = (uint8_t)(v >> 24);
    o[1] = (uint8_t)(v >> 16);
    o[2] = (uint8_t)(v >> 8);
    o[3] = (uint8_t)v;
}

static void spook_png_chunk_begin_(FILE *f, const char *type, uint32_t len)
{
    uint8_t h[4];
    spook_png_be32_(h, len);
    (void)fwrite(h, 1, 4, f);
    s_png_crc = 0U;
    spook_png_put_(f, (const uint8_t *)type, 4);
}

static void spook_png_chunk_end_(FILE *f)
{
    uint8_t h[4];
    spook_png_be32_(h, s_png_crc);
    (void)fwrite(h, 1, 4, f);
}

/* what the picture shows, worked out once before the strips are drawn */
typedef struct
{
    char title[32], sub[64], verdict[24], strength[48], peak[6][24], foot[2][110];
    uint8_t vcol;
    int pk_t, n;
    float lane_max[6];
    float span_ms;
    int tick_min;
} spook_png_info_t;

enum { PNG_TOP = 178, PNG_LH = 86, PNG_X0 = 210, PNG_X1 = 1165 };

static uint8_t spook_png_mark_col_(uint8_t type)
{
    return (type == EV_PRESENCE) ? PC_RED : ((type == EV_MARK) ? PC_YELLOW : ((type == EV_ANSWER) ? PC_VIOLET : ((type == EV_OBJECT) ? PC_ORANGE : ((type == EV_HUMAN) ? PC_WHITE : PC_BLUE))));
}

static void spook_png_mark_label_(const spook_ev_t *m, char *out, size_t len)
{
    char clk[16];
    spook_clock12_(m->t_ms, false, clk, sizeof(clk));
    const char *what = (m->type == EV_PRESENCE) ? "ALARM " : ((m->type == EV_MARK) ? "YOU MARKED" : ((m->type == EV_ANSWER) ? "ANSWERED " : ""));
    (void)snprintf(out, len, "%s%s %s", what, (m->type == EV_MARK) ? "" : m->text, clk);
}

static void spook_png_scene_(const spook_png_info_t *in)
{
    const int bottom = PNG_TOP + 6 * PNG_LH;
    /* heading */
    spook_png_text_(30, 26, in->title, 5, PC_WHITE);
    spook_png_text_(30, 70, in->sub, 3, PC_MID);
    spook_png_text_(SPOOK_PNG_W - 30 - spook_png_text_w_(in->verdict, 5), 26, in->verdict, 5, in->vcol);
    spook_png_text_(SPOOK_PNG_W - 30 - spook_png_text_w_(in->strength, 3), 70, in->strength, 3, in->vcol);

    static const char *const lane_name[6] = {"PRESENCE", "TEMPERATURE", "RADIO", "POOM MOVED", "WI-FI FIELD", "KNOCKS"};
    static const uint8_t lane_col[6] = {PC_GREEN, PC_RED, PC_CYAN, PC_ORANGE, PC_FIELD, PC_VIOLET};
    const int n = (in->n > 0) ? in->n : 1;
    const float dx = (float)(PNG_X1 - PNG_X0) / (float)n;
    /* HUMAN LIKELY: diagonal stripes behind every trace, so you can see what to set aside */
    for (int i = 0; i < in->n; ++i)
    {
        if ((s_rec[i].flags & REC_HUMAN) == 0U)
        {
            continue;
        }
        const int xa = PNG_X0 + (int)((float)i * dx), xb = PNG_X0 + (int)((float)(i + 1) * dx);
        const int ya = (s_png_y0 > PNG_TOP) ? s_png_y0 : PNG_TOP;
        const int yb = ((s_png_y0 + SPOOK_PNG_BAND) < (PNG_TOP + 6 * PNG_LH)) ? (s_png_y0 + SPOOK_PNG_BAND) : (PNG_TOP + 6 * PNG_LH);
        for (int y = ya; y < yb; ++y)
        {
            for (int x = xa; x < xb; ++x)
            {
                if (((x + y) % 10) < 2)
                {
                    spook_png_px_(x, y, PC_DIM);
                }
            }
        }
    }
    const float half = (float)PNG_LH / 2.0f - 10.0f;
    for (int L = 0; L < 6; ++L)
    {
        const int top = PNG_TOP + L * PNG_LH;
        const int cy = top + PNG_LH / 2;
        spook_png_rect_(30, top, SPOOK_PNG_W - 60, 1, PC_GRID);
        for (int x = PNG_X0; x < PNG_X1; x += 6)
        {
            spook_png_rect_(x, cy, 2, 1, PC_DASH);
        }
        if ((top + PNG_LH < s_png_y0) || (top > s_png_y0 + SPOOK_PNG_BAND))
        {
            continue;   /* nothing of this lane in this strip */
        }
        spook_png_text_(30, cy - 18, lane_name[L], 3, (L == 1) ? PC_RED : lane_col[L]);
        spook_png_text_(30, cy + 6, in->peak[L], 2, PC_DIM);
        if (L == 1)
        {
            spook_png_text_(30, cy + 20, "UP WARM", 2, PC_RED);
            spook_png_text_(30 + spook_png_text_w_("UP WARM  ", 2), cy + 20, "DOWN COLD", 2, PC_BLUE);
        }
        for (int i = 0; i < in->n; ++i)
        {
            const spook_rec_t *r = &s_rec[i];
            const int xa = PNG_X0 + (int)((float)i * dx);
            if (L == 1)
            {
                /* temperature: bars up for warmer (red), down for colder (blue) */
                const int h = (int)((float)r->temp / in->lane_max[1] * half);
                if (h != 0)
                {
                    const int w = (dx > 2.0f) ? (int)(dx * 0.7f) : 1;
                    spook_png_rect_(xa, (h > 0) ? cy - h : cy, (w < 1) ? 1 : w, abs(h) + 1, (h > 0) ? PC_RED : PC_BLUE);
                }
                continue;
            }
            const float v = (L == 0) ? (float)r->pres : ((L == 2) ? (float)r->rf : ((L == 3) ? (float)r->move :
                            ((L == 4) ? (float)r->field : (float)r->knock)));
            float amp = v / in->lane_max[L] * half;
            amp = (amp < 1.0f) ? 1.0f : amp;   /* a quiet trace still trembles, like a seismograph */
            uint8_t c = lane_col[L];
            if (L == 0)
            {
                /* presence climbs green -> yellow -> orange -> red, like the lights */
                c = (v < 33.0f) ? PC_GREEN : ((v < 60.0f) ? PC_LIME : ((v < 80.0f) ? PC_ORANGE : PC_RED));
            }
            const int x1 = PNG_X0 + (int)(((float)i + 0.25f) * dx), x2 = PNG_X0 + (int)(((float)i + 0.75f) * dx);
            const int x3 = PNG_X0 + (int)(((float)i + 1.25f) * dx);
            spook_png_line_(x1, cy - (int)amp, x2, cy + (int)amp, c);
            if (i + 1 < in->n)
            {
                const spook_rec_t *q = &s_rec[i + 1];
                const float v2 = (L == 0) ? (float)q->pres : ((L == 2) ? (float)q->rf : ((L == 3) ? (float)q->move :
                                 ((L == 4) ? (float)q->field : (float)q->knock)));
                float amp2 = v2 / in->lane_max[L] * half;
                amp2 = (amp2 < 1.0f) ? 1.0f : amp2;
                spook_png_line_(x2, cy + (int)amp, x3, cy - (int)amp2, c);
            }
        }
    }
    spook_png_rect_(30, bottom, SPOOK_PNG_W - 60, 1, PC_GRID);

    /* the moments that mattered, right across every trace; labels close together stack into rows */
    int row_end[4] = {-1000, -1000, -1000, -1000};
    for (int i = 0; i < s_rec_mark_n; ++i)
    {
        const spook_ev_t *m = &s_rec_marks[i];
        const uint32_t rel = (m->t_ms > s_hunt_start_ms) ? (m->t_ms - s_hunt_start_ms) : 0U;
        const int x = PNG_X0 + (int)((float)rel / in->span_ms * (float)(PNG_X1 - PNG_X0));
        const uint8_t c = spook_png_mark_col_(m->type);
        char label[48];
        spook_png_mark_label_(m, label, sizeof(label));
        const int lw = spook_png_text_w_(label, 2);
        int lx = x - lw / 2;
        lx = (lx < PNG_X0 - 30) ? PNG_X0 - 30 : ((lx + lw > SPOOK_PNG_W - 20) ? SPOOK_PNG_W - 20 - lw : lx);
        int row = -1;
        for (int r = 0; r < 4; ++r)
        {
            if (row_end[r] < lx - 10)
            {
                row = r;
                break;
            }
        }
        if (row >= 0)   /* no room in any row: the line still shows, the .txt has the words */
        {
            row_end[row] = lx + lw;
            spook_png_text_(lx, PNG_TOP - 70 + row * 16, label, 2, c);
        }
        for (int y = PNG_TOP - 4; y < bottom; y += 10)
        {
            spook_png_rect_(x, y, 2, 6, c);   /* dashed */
        }
    }

    /* clock times along the bottom */
    for (int mnt = 0; (float)mnt * 60000.0f <= in->span_ms; mnt += in->tick_min)
    {
        const int x = PNG_X0 + (int)((float)mnt * 60000.0f / in->span_ms * (float)(PNG_X1 - PNG_X0));
        char clk[16];
        spook_clock12_(s_hunt_start_ms + (uint32_t)mnt * 60000U, false, clk, sizeof(clk));
        spook_png_rect_(x, bottom, 2, 9, PC_DIM);
        spook_png_text_(x - spook_png_text_w_(clk, 2) / 2, bottom + 16, clk, 2, PC_MID);
    }
    spook_png_text_(30, SPOOK_PNG_H - 48, in->foot[0], 2, PC_DIM);
    spook_png_text_(30, SPOOK_PNG_H - 28, in->foot[1], 2, PC_DIM);
}

static void spook_rec_png_(void)
{
    if (s_hunt_n <= 0)
    {
        return;
    }
    spook_png_info_t *const in = (spook_png_info_t *)calloc(1, sizeof(*in));   /* only while it's drawn */
    if (in == NULL)
    {
        return;   /* no memory for the picture: the report and the readings are still saved */
    }
    spook_score_t sc;
    spook_encounter_score_(&sc);
    const bool detected = (sc.total >= 50) || (s_hunt_alarms > 0);
    in->vcol = detected ? PC_RED : ((sc.total >= 25) ? PC_AMBER : PC_MID);
    (void)snprintf(in->title, sizeof(in->title), s_hunt_rebuilt ? "POLTERPOOM  HUNT %d  (REBUILT)" : "POLTERPOOM  HUNT %d", s_hunt_n);
    (void)snprintf(in->verdict, sizeof(in->verdict), "%s", spook_verdict_(&sc));
    (void)snprintf(in->strength, sizeof(in->strength), "ENCOUNTER STRENGTH %d/100 %s", sc.total, spook_score_word_(sc.total));
    char a[16], b[16], date[16] = "";
    spook_clock12_(s_hunt_start_ms, false, a, sizeof(a));
    spook_clock12_(s_hunt_start_ms + s_hunt_len_ms, false, b, sizeof(b));
    if (s_clock_known && !s_date_made_up)
    {
        const time_t now_t = time(NULL);
        struct tm lt;
        (void)localtime_r(&now_t, &lt);
        (void)strftime(date, sizeof(date), "%Y-%m-%d  ", &lt);
    }
    const uint32_t ls = s_hunt_len_ms / 1000U;
    (void)snprintf(in->sub, sizeof(in->sub), "%s%s TO %s   WATCHED %lu:%02lu:%02lu", date, a, b, (unsigned long)(ls / 3600U),
                   (unsigned long)((ls / 60U) % 60U), (unsigned long)(ls % 60U));
    int pk_p = 0, pk_t = 0, pk_r = 0, pk_m = 0, pk_f = 0, pk_k = 0;
    for (int i = 0; i < s_rec_n; ++i)
    {
        pk_p = (s_rec[i].pres > pk_p) ? s_rec[i].pres : pk_p;
        pk_t = (abs(s_rec[i].temp) > abs(pk_t)) ? s_rec[i].temp : pk_t;
        pk_r = (s_rec[i].rf > pk_r) ? s_rec[i].rf : pk_r;
        pk_m = (s_rec[i].move > pk_m) ? s_rec[i].move : pk_m;
        pk_f = (s_rec[i].field > pk_f) ? s_rec[i].field : pk_f;
        pk_k = (s_rec[i].knock > pk_k) ? s_rec[i].knock : pk_k;
    }
    in->n = s_rec_n;
    in->lane_max[0] = 100.0f;
    in->lane_max[1] = (abs(pk_t) > 25) ? (float)abs(pk_t) : 25.0f;   /* at least 2.5 C full scale */
    in->lane_max[2] = (pk_r > 30) ? (float)pk_r : 30.0f;
    in->lane_max[3] = 100.0f;
    in->lane_max[4] = 100.0f;
    in->lane_max[5] = (pk_k > 4) ? (float)pk_k : 4.0f;
    (void)snprintf(in->peak[0], sizeof(in->peak[0]), "PEAK %d%%", pk_p);
    (void)snprintf(in->peak[1], sizeof(in->peak[1]), "BIGGEST %+.1fC", (double)pk_t / 10.0);
    (void)snprintf(in->peak[2], sizeof(in->peak[2]), "PEAK %d DB", pk_r);
    (void)snprintf(in->peak[3], sizeof(in->peak[3]), "PEAK %d", pk_m);
    (void)snprintf(in->peak[4], sizeof(in->peak[4]), "PEAK %d", pk_f);
    (void)snprintf(in->peak[5], sizeof(in->peak[5]), "%d IN ALL", s_knocks_total);
    (void)snprintf(in->foot[0], sizeof(in->foot[0]), "TALLER MEANS STRONGER. STRIPES: HUMAN LIKELY, LEFT OUT OF THE SCORE. THE FIRST MINUTES LEARN THE PLACE.");
    (void)snprintf(in->foot[1], sizeof(in->foot[1]), "EVERY READING: HUNT_%d.CSV     EVERY EVENT: HUNT_%d.TXT", s_hunt_n, s_hunt_n);
    in->span_ms = (float)((s_rec_n > 0) ? s_rec_n : 1) * (float)s_rec_spc * (float)SPOOK_REC_BASE_MS;
    static const int step_min[8] = {1, 2, 5, 10, 15, 30, 60, 120};
    in->tick_min = 120;
    for (int i = 0; i < 8; ++i)
    {
        if ((in->span_ms / (60000.0f * (float)step_min[i])) <= 10.0f)
        {
            in->tick_min = step_min[i];
            break;
        }
    }

    char path[48];
    (void)snprintf(path, sizeof(path), "/sdcard/polterpoom/hunt_%d.png", s_hunt_n);
    s_png_band = (uint8_t *)malloc(SPOOK_PNG_BAND_BYTES);
    if (s_png_band == NULL)
    {
        free(in);
        return;   /* no memory for the picture: the report and the readings are still saved */
    }
    FILE *f = fopen(path, "wb");
    if (f == NULL)
    {
        free(s_png_band);
        s_png_band = NULL;
        free(in);
        return;
    }
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    (void)fwrite(sig, 1, 8, f);
    uint8_t ihdr[13];
    spook_png_be32_(&ihdr[0], SPOOK_PNG_W);
    spook_png_be32_(&ihdr[4], SPOOK_PNG_H);
    ihdr[8] = 4U;    /* 4 bits a pixel */
    ihdr[9] = 3U;    /* with a palette */
    ihdr[10] = 0U;
    ihdr[11] = 0U;
    ihdr[12] = 0U;
    spook_png_chunk_begin_(f, "IHDR", 13U);
    spook_png_put_(f, ihdr, 13);
    spook_png_chunk_end_(f);
    spook_png_chunk_begin_(f, "PLTE", 48U);
    spook_png_put_(f, &s_png_pal[0][0], 48);
    spook_png_chunk_end_(f);

    /* the picture, a strip at a time: each strip is one IDAT chunk holding one stored
       (uncompressed) deflate block; the zlib header goes first, its checksum last */
    uint32_t ad_a = 1U, ad_b = 0U;
    for (s_png_y0 = 0; s_png_y0 < SPOOK_PNG_H; s_png_y0 += SPOOK_PNG_BAND)
    {
        const int rows = ((SPOOK_PNG_H - s_png_y0) < SPOOK_PNG_BAND) ? (SPOOK_PNG_H - s_png_y0) : SPOOK_PNG_BAND;
        (void)memset(s_png_band, 0, SPOOK_PNG_BAND_BYTES);   /* filter 0, background colour 0 */
        spook_png_scene_(in);
        const uint32_t raw = (uint32_t)(rows * SPOOK_PNG_ROW);
        for (uint32_t i = 0; i < raw; ++i)
        {
            ad_a = (ad_a + s_png_band[i]) % 65521U;
            ad_b = (ad_b + ad_a) % 65521U;
        }
        const bool first = (s_png_y0 == 0), last = (s_png_y0 + rows >= SPOOK_PNG_H);
        spook_png_chunk_begin_(f, "IDAT", raw + 5U + (first ? 2U : 0U) + (last ? 4U : 0U));
        if (first)
        {
            static const uint8_t zh[2] = {0x78, 0x01};
            spook_png_put_(f, zh, 2);
        }
        const uint8_t bh[5] = {last ? 1U : 0U, (uint8_t)(raw & 0xFFU), (uint8_t)(raw >> 8), (uint8_t)(~raw & 0xFFU), (uint8_t)((~raw >> 8) & 0xFFU)};
        spook_png_put_(f, bh, 5);
        spook_png_put_(f, s_png_band, raw);
        if (last)
        {
            uint8_t ad[4];
            spook_png_be32_(ad, (ad_b << 16) | ad_a);
            spook_png_put_(f, ad, 4);
        }
        spook_png_chunk_end_(f);
        /* PNG generation is intentionally done in the app task, but must not
         * monopolise the scheduler while the SD card receives each band. */
        vTaskDelay(1);
    }
    spook_png_chunk_begin_(f, "IEND", 0U);
    spook_png_chunk_end_(f);
    fclose(f);
    free(s_png_band);
    s_png_band = NULL;
    free(in);
}

static int16_t spook_htext_width_(const char *t)
{
    return poom_ui_text_width(t);
}

static void spook_htext_(int16_t x, int16_t y, const char *t, uint8_t color)
{
    poom_ui_text_draw(x, y, t, color);
}

/* The header is a 7-pixel white bar (it was 10). Screens are drawn as before and then lifted
   3 pixels into the space it gave back; the footer is drawn after that, so screens can use
   rows down to 57 (shown at 54) and every screen gets 3 more rows. */
#define SPOOK_HDR_H (7)
#define SPOOK_LIFT (3)

static void spook_header_(const char *title)
{
    poom_ui_frame_header(&s_ui, title);
}

static void spook_page_dot_(int screen)
{
    (void)screen;
    poom_ui_frame_page(&s_ui, 0, 1);
}


static void spook_header_finish_(void)
{
    poom_ui_frame_finish(&s_ui);
}

/* The control bar: each button drawn as a little white key with its name on it, then what it does
   on this screen. Same order everywhere: UP/DOWN, then A, then B. Leave one out with NULL. */
static void spook_controls_(const char *ud, const char *a, const char *b)
{
    poom_ui_frame_controls(&s_ui, ud, a, b);
}

/* ======================================================================== */
/* Poom the ghost: a little version of the splash ghost that keeps you company */
/* ======================================================================== */
typedef enum
{
    GHOST_CALM = 0,     /* bobbing, glancing about */
    GHOST_SLEEPY,       /* eyes shut, z's drifting up: nothing happening */
    GHOST_SPOOKED,      /* big eyes, "O" mouth, shaking: something's here */
    GHOST_HAPPY,        /* ^ ^ eyes: done, saved, all good */
    GHOST_LISTEN,       /* eyes slide side to side: calibrating */
} spook_mood_t;

static void spook_fill_circle_(int16_t cx, int16_t cy, int16_t r, uint8_t color)
{
    for (int16_t dy = (int16_t)-r; dy <= r; ++dy)
    {
        const int16_t dx = (int16_t)sqrtf((float)(r * r - dy * dy) + 0.4f);
        poom_arduboy_draw_fast_hline((int16_t)(cx - dx), (int16_t)(cy + dy), (int16_t)(dx * 2 + 1), color);
    }
}

static void spook_ghost_px_(int16_t x, int16_t y, uint8_t c)
{
    if ((x >= 2) && (x <= 125) && (y >= 2) && (y <= 61))
    {
        poom_arduboy_draw_pixel(x, y, c);   /* never within a pixel of the border */
    }
}

static void spook_ghost_rect_(int16_t x, int16_t y, int16_t w, int16_t h, uint8_t c)
{
    for (int16_t j = 0; j < h; ++j)
    {
        for (int16_t i = 0; i < w; ++i)
        {
            spook_ghost_px_((int16_t)(x + i), (int16_t)(y + j), c);
        }
    }
}

/* Poom: a classic sheet ghost. A round dome head, a hem that ripples as it floats, and little
   arms that wave. 15 wide (19 with arms), 18 tall. Centred on gx; gy is the top of its head. */
static void spook_ghost_(int16_t gx, int16_t gy, spook_mood_t mood, uint32_t f)
{
    const bool spooked = (mood == GHOST_SPOOKED);
    if (spooked)
    {
        gx = (int16_t)(gx + (int16_t)((f % 3U) - 1U));   /* trembling */
    }
    else
    {
        const uint32_t b = (f / 10U) % 4U;               /* a slow float up and down */
        gy = (int16_t)(gy + (((b == 1U) || (b == 2U)) ? 1 : 0));
    }
    const int16_t x0 = (int16_t)(gx - 8);

    /* the sheet: dome, then straight sides */
    static const uint8_t half[15] = {3, 5, 6, 6, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7};
    for (int16_t y = 0; y < 15; ++y)
    {
        spook_ghost_rect_((int16_t)(gx - half[y]), (int16_t)(gy + y), (int16_t)(half[y] * 2 + 1), 1, WHITE);
    }
    /* the hem ripples: points that travel along the bottom (faster when spooked, slow asleep) */
    const uint32_t hem_div = spooked ? 2U : ((mood == GHOST_SLEEPY) ? 9U : 4U);
    const int16_t ph = (int16_t)((f / hem_div) % 4U);
    for (int16_t c = 0; c < 15; ++c)
    {
        const int16_t k = (int16_t)((c + ph) % 4);
        spook_ghost_px_((int16_t)(x0 + 1 + c), (int16_t)(gy + 15), WHITE);
        if (k != 3)
        {
            spook_ghost_px_((int16_t)(x0 + 1 + c), (int16_t)(gy + 16), WHITE);
        }
        if (k < 2)
        {
            spook_ghost_px_((int16_t)(x0 + 1 + c), (int16_t)(gy + 17), WHITE);
        }
    }
    /* the arms: they take turns waving; they flap when spooked, rest when asleep */
    const uint32_t arm_div = spooked ? 3U : 8U;
    const bool left_up = (mood != GHOST_SLEEPY) && (((f / arm_div) % 2U) == 0U);
    const bool right_up = (mood == GHOST_HAPPY || spooked) ? left_up : ((mood != GHOST_SLEEPY) && !left_up);
    for (int16_t side = 0; side < 2; ++side)
    {
        const bool up = (side == 0) ? left_up : right_up;
        const int16_t ax = (side == 0) ? x0 : (int16_t)(x0 + 16);
        const int16_t out = (side == 0) ? -1 : 1;
        const int16_t ay = up ? 8 : 10;
        spook_ghost_px_(ax, (int16_t)(gy + ay), WHITE);
        spook_ghost_px_(ax, (int16_t)(gy + ay + 1), WHITE);
        spook_ghost_px_((int16_t)(ax + out), (int16_t)(gy + (up ? ay - 1 : ay + 1)), WHITE);
        spook_ghost_px_((int16_t)(ax + out), (int16_t)(gy + (up ? ay : ay + 2)), WHITE);
    }

    /* the face, cut out of the sheet */
    int16_t look = 0;
    if (mood == GHOST_LISTEN)
    {
        const uint32_t p = (f / 8U) % 4U;
        look = (int16_t)((p == 0U) ? -1 : ((p == 2U) ? 1 : 0));
    }
    else if (mood == GHOST_CALM)
    {
        const uint32_t p = (f / 12U) % 10U;
        look = (int16_t)((p == 3U) ? -1 : ((p == 7U) ? 1 : 0));
    }
    const bool blink = (mood == GHOST_CALM) && (((f / 6U) % 25U) == 0U);
    switch (mood)
    {
        case GHOST_SLEEPY:
        {
            /* closed eyes, a small mouth, and z's drifting up beside it */
            for (int16_t e = 0; e < 2; ++e)
            {
                const int16_t ex = (int16_t)(x0 + ((e == 0) ? 3 : 10));
                spook_ghost_px_(ex, (int16_t)(gy + 7), BLACK);
                spook_ghost_rect_((int16_t)(ex + 1), (int16_t)(gy + 8), 2, 1, BLACK);
                spook_ghost_px_((int16_t)(ex + 3), (int16_t)(gy + 7), BLACK);
            }
            spook_ghost_rect_((int16_t)(x0 + 7), (int16_t)(gy + 12), 3, 1, BLACK);
            const int16_t rise = (int16_t)((f / 6U) % 6U);
            const int16_t zx = (int16_t)(gx + 11 + rise / 2), zy = (int16_t)(gy + 6 - rise);
            if ((zx + 4 <= 125) && (zy >= 2))
            {
                poom_arduboy_draw_tiny_text(zx, zy, "Z", WHITE);
            }
            if ((rise >= 3) && (gx + 15 + 4 <= 125) && (gy - 2 >= 2))
            {
                poom_arduboy_draw_tiny_text((int16_t)(gx + 15), (int16_t)(gy - 2), "Z", WHITE);
            }
            break;
        }
        case GHOST_SPOOKED:
        {
            /* huge round eyes with tiny pupils, and a gasping mouth */
            for (int16_t e = 0; e < 2; ++e)
            {
                const int16_t ex = (int16_t)(x0 + ((e == 0) ? 3 : 10));
                spook_ghost_rect_((int16_t)(ex + 1), (int16_t)(gy + 4), 2, 1, BLACK);
                spook_ghost_rect_(ex, (int16_t)(gy + 5), 4, 4, BLACK);
                spook_ghost_rect_((int16_t)(ex + 1), (int16_t)(gy + 9), 2, 1, BLACK);
                spook_ghost_px_((int16_t)(ex + ((e == 0) ? 2 : 1)), (int16_t)(gy + 6), WHITE);
            }
            spook_ghost_px_((int16_t)(x0 + 8), (int16_t)(gy + 11), BLACK);
            spook_ghost_rect_((int16_t)(x0 + 7), (int16_t)(gy + 12), 3, 2, BLACK);
            spook_ghost_px_((int16_t)(x0 + 8), (int16_t)(gy + 14), BLACK);
            spook_ghost_px_((int16_t)(x0 + 8), (int16_t)(gy + 12), BLACK);
            break;
        }
        case GHOST_HAPPY:
        {
            /* smiling eyes and a big open grin */
            for (int16_t e = 0; e < 2; ++e)
            {
                const int16_t ex = (int16_t)(x0 + ((e == 0) ? 4 : 10));
                spook_ghost_px_((int16_t)(ex + 1), (int16_t)(gy + 6), BLACK);
                spook_ghost_px_(ex, (int16_t)(gy + 7), BLACK);
                spook_ghost_px_((int16_t)(ex + 2), (int16_t)(gy + 7), BLACK);
                spook_ghost_px_(ex, (int16_t)(gy + 8), BLACK);
                spook_ghost_px_((int16_t)(ex + 2), (int16_t)(gy + 8), BLACK);
            }
            spook_ghost_rect_((int16_t)(x0 + 6), (int16_t)(gy + 11), 5, 1, BLACK);
            spook_ghost_rect_((int16_t)(x0 + 7), (int16_t)(gy + 12), 3, 1, BLACK);
            break;
        }
        default:
        {
            /* big oval eyes with a glint, looking about; a soft smile (a flat line when listening) */
            for (int16_t e = 0; e < 2; ++e)
            {
                const int16_t ex = (int16_t)(x0 + ((e == 0) ? 4 : 10) + look);
                if (blink)
                {
                    spook_ghost_rect_(ex, (int16_t)(gy + 8), 3, 1, BLACK);
                    continue;
                }
                spook_ghost_px_((int16_t)(ex + 1), (int16_t)(gy + 5), BLACK);
                spook_ghost_rect_(ex, (int16_t)(gy + 6), 3, 3, BLACK);
                spook_ghost_px_((int16_t)(ex + 1), (int16_t)(gy + 9), BLACK);
                spook_ghost_px_((int16_t)(ex + 1), (int16_t)(gy + 6), WHITE);
            }
            if (mood == GHOST_LISTEN)
            {
                spook_ghost_rect_((int16_t)(x0 + 7), (int16_t)(gy + 12), 3, 1, BLACK);
            }
            else
            {
                spook_ghost_px_((int16_t)(x0 + 6), (int16_t)(gy + 11), BLACK);
                spook_ghost_rect_((int16_t)(x0 + 7), (int16_t)(gy + 12), 3, 1, BLACK);
                spook_ghost_px_((int16_t)(x0 + 10), (int16_t)(gy + 11), BLACK);
            }
            break;
        }
    }
}


/* EMF: a half-dial with a needle that has weight, five numbered lamps, the temperature */
static void spook_range_txt_(float lo, float hi, char *out, size_t n);
static void spook_draw_emf_(float emf, int lamps, float temp_c, bool temp_ok, int presences, float near_lo, float near_hi)
{
#define pos (s_session->emf_pos)
#define vel (s_session->emf_vel)
#define last_lamps (s_session->emf_last_lamps)
#define lamp_flare_frame (s_session->emf_lamp_flare_frame)
    const int16_t cx = 40, cy = 48, r = 33;

    /* the needle: a spring pulling it to the reading, with damping, so it swings and settles */
    float target = (emf < 0.0f) ? 0.0f : ((emf > 5.0f) ? 1.0f : emf / 5.0f);
    if (lamps >= 4)
    {
        target += 0.012f * sinf((float)s_frame * 1.9f);   /* it trembles when it's pinned high */
    }
    vel += (target - pos) * 0.22f - vel * 0.32f;
    pos += vel;
    pos = (pos < -0.02f) ? -0.02f : ((pos > 1.02f) ? 1.02f : pos);

    /* dial ticks, and the danger zone shaded in at the top end */
    for (int k = 0; k <= 20; ++k)
    {
        const float a = (float)M_PI * (1.0f - (float)k / 20.0f);
        const int16_t len = (k % 4 == 0) ? 5 : 2;
        poom_arduboy_draw_line((int16_t)(cx + cosf(a) * r), (int16_t)(cy - sinf(a) * r),
                               (int16_t)(cx + cosf(a) * (r - len)), (int16_t)(cy - sinf(a) * (r - len)), WHITE);
    }
    for (int k = 0; k <= 12; ++k)
    {
        const float a = (float)M_PI * (1.0f - (0.8f + 0.2f * (float)k / 12.0f));
        spook_line_d_((int16_t)(cx + cosf(a) * (r + 1)), (int16_t)(cy - sinf(a) * (r + 1)),
                      (int16_t)(cx + cosf(a) * (r + 4)), (int16_t)(cy - sinf(a) * (r + 4)), 2);
    }
    /* the needle: two pixels thick, with a fading shadow where it just was */
    const float a = (float)M_PI * (1.0f - pos);
    const float a_old = (float)M_PI * (1.0f - (pos - vel * 2.0f));
    spook_line_d_(cx, cy, (int16_t)(cx + cosf(a_old) * (r - 7)), (int16_t)(cy - sinf(a_old) * (r - 7)), 1);
    poom_arduboy_draw_line(cx, cy, (int16_t)(cx + cosf(a) * (r - 6)), (int16_t)(cy - sinf(a) * (r - 6)), WHITE);
    poom_arduboy_draw_line((int16_t)(cx + 1), cy, (int16_t)(cx + 1 + cosf(a) * (r - 7)), (int16_t)(cy - sinf(a) * (r - 7)), WHITE);
    poom_arduboy_fill_rect(cx - 2, cy - 2, 5, 5, WHITE);
    poom_arduboy_draw_fast_hline(4, cy + 3, 74, WHITE);

    /* five lamps on the right; a lamp that has just come on flares for a moment */
    if (lamps > last_lamps)
    {
        lamp_flare_frame = s_frame;
    }
    last_lamps = lamps;
    for (int i = 0; i < 5; ++i)
    {
        const int16_t y = (int16_t)(46 - i * 8);
        char num[2] = {(char)('1' + i), 0};
        if (i < lamps)
        {
            poom_arduboy_fill_rect(84, y, 9, 7, WHITE);
            poom_arduboy_draw_tiny_text(87, (int16_t)(y + 1), num, BLACK);
            if ((i == lamps - 1) && ((s_frame - lamp_flare_frame) < 6U))
            {
                poom_arduboy_draw_rect(82, (int16_t)(y - 2), 13, 11, WHITE);   /* the flare */
            }
        }
        else
        {
            poom_arduboy_draw_rect(84, y, 9, 7, WHITE);
            poom_arduboy_draw_tiny_text(87, (int16_t)(y + 1), num, WHITE);
        }
    }

    char buf[16];
    if (temp_ok)
    {
        (void)snprintf(buf, sizeof(buf), "%.1fC", (double)temp_c);
    }
    else
    {
        (void)snprintf(buf, sizeof(buf), "--.-C");
    }
    spook_text_(96, 14, "CHIP");
    spook_text_(96, 23, buf);
    if (temp_ok && (s_temp_state == 0))
    {
        const int mins = (int)((s_temp_settle_end_us - esp_timer_get_time()) / 60000000LL) + 1;
        (void)snprintf(buf, sizeof(buf), "WARM %dM", mins);
        poom_arduboy_draw_tiny_text(97, 32, buf, WHITE);
    }
    else if (temp_ok && (s_temp_state == 1))
    {
        poom_arduboy_draw_tiny_text(97, 32, "HELD", WHITE);
    }
    else if (temp_ok)
    {
        /* the swing from the room's normal; an arrow when it's big enough to count */
        (void)snprintf(buf, sizeof(buf), "%+.1f", (double)s_temp_dev);
        poom_arduboy_draw_tiny_text(97, 32, buf, WHITE);
        if (fabsf(s_temp_dev) > s_temp_thr)
        {
            if (s_temp_dev < 0.0f)
            {
                poom_arduboy_fill_triangle(122, 36, 119, 32, 125, 32, WHITE);
            }
            else
            {
                poom_arduboy_fill_triangle(122, 32, 119, 36, 125, 36, WHITE);
            }
        }
    }
    /* the closest unexplained presence, in metres */
    if ((presences > 0) && (near_lo > 0.0f))
    {
        spook_range_txt_(near_lo, near_hi, buf, sizeof(buf));
    }
    else
    {
        (void)snprintf(buf, sizeof(buf), "-");
    }
    spook_text_(96, 39, "NEAR");
    spook_text_(96, 47, buf);
}

#undef pos
#undef vel
#undef last_lamps
#undef lamp_flare_frame

static void spook_text_c_(int16_t y, const char *t);

/* Spirit box state shared with the drawing code */
#define SPOOK_SB_TRACE (58)
static const uint16_t s_sweep_ms[] = {50, 100, 150, 200, 250, 300, 350};
#define SPOOK_SB_SPEEDS ((int)(sizeof(s_sweep_ms) / sizeof(s_sweep_ms[0])))

/* the real radio frequency of a Wi-Fi channel, in MHz */
static int spook_channel_mhz_(uint8_t ch)
{
    if (ch == 14U)
    {
        return 2484;
    }
    return (ch <= 13U) ? (2407 + 5 * (int)ch) : (5000 + 5 * (int)ch);
}

/* the spirit box's radio start: how many tries failed in a row, and whether it stopped trying */
#define SPOOK_SB_MAX_TRIES (5)
#define s_sb_fails (s_session->sb_fails)
#define s_sb_gave_up (s_session->sb_gave_up)
#define s_sb_fail_kb (s_session->sb_fail_kb)
#define s_heap_open_kb (s_session->heap_open_kb)
#define s_sb_fail_code (s_session->sb_fail_code)

/* SPIRIT: sweeps the real radio channels one step at a time. The marker glides along the dial,
   the trace scrolls, and a word "tunes in": its letters scramble, then settle one by one. */
static void spook_draw_spirit_(uint8_t ch, int idx, int count, int speed_ms, int dir, const uint8_t *trace,
                               int trace_head, const char *word, bool radio_ok, const char *letters, const char *odds)
{
#define marker (s_session->spirit_marker)
#define last_word (s_session->spirit_last_word)
#define word_frame (s_session->spirit_word_frame)
#define odds_lbl (s_session->spirit_odds_lbl)
    char buf[16];
    if (!radio_ok)
    {
        if (s_sb_gave_up)
        {
            char kb[24];
            char kb0[24];
            (void)snprintf(kb, sizeof(kb), "CODE %X: %dK FREE,", (unsigned)s_sb_fail_code & 0xFFFU, s_sb_fail_kb);
            (void)snprintf(kb0, sizeof(kb0), "%dK WHEN IT OPENED.", s_heap_open_kb);
            spook_text_c_(12, "THE RADIO WOULDN'T");
            spook_text_c_(22, "START THIS TIME.");
            spook_text_c_(31, kb);
            spook_text_c_(40, kb0);
            return;
        }
        spook_text_c_(26, "RADIO STARTING...");
        spook_busy_bar_(14, 38, 100, 7, 1.0f);
        return;
    }
    (void)snprintf(buf, sizeof(buf), "%d", spook_channel_mhz_(ch));
    poom_arduboy_set_text_size(2);
    poom_arduboy_set_cursor(3, 12);
    (void)poom_arduboy_print(buf);
    poom_arduboy_set_text_size(1);
    spook_text_(53, 19, "MHZ");
    (void)snprintf(buf, sizeof(buf), "%dMS", speed_ms);
    spook_text_((int16_t)(119 - (int16_t)strlen(buf) * 6), 12, buf);
    spook_text_(dir == 2 ? 101 : 107, 21, dir == 0 ? "FWD" : (dir == 1 ? "REV" : "MUTE"));
    /* while a word shows, the header says how often noise would do as well */
    if ((word != NULL) && (word[0] != '\0') && (odds != NULL) && (odds[0] != '\0'))
    {
        (void)snprintf(odds_lbl, sizeof(odds_lbl), "%s", odds);
        s_hdr_right = odds_lbl;
    }

    /* the dial: one tick per channel; the marker glides to where the sweep is */
    poom_arduboy_draw_fast_hline(4, 31, 120, WHITE);
    const int n = (count > 1) ? count : 2;
    for (int k = 0; k < n; ++k)
    {
        poom_arduboy_draw_pixel((int16_t)(4 + k * 119 / (n - 1)), 32, WHITE);
    }
    const float target = (float)(4 + idx * 119 / (n - 1));
    marker = (fabsf(target - marker) > 60.0f) ? target : spook_ease_(marker, target, 0.45f);   /* wrap = jump */
    const int16_t mx = (int16_t)(marker + 0.5f);
    poom_arduboy_fill_triangle(mx, 30, (int16_t)(mx - 2), 27, (int16_t)(mx + 2), 27, WHITE);

    if ((word != NULL) && (word[0] != '\0'))
    {
        if (strcmp(word, last_word) != 0)
        {
            (void)snprintf(last_word, sizeof(last_word), "%s", word);
            word_frame = s_frame;
        }
        const uint32_t age = s_frame - word_frame;
        const int len = (int)strlen(word);
        const int16_t w = (int16_t)(len * 12);
        const int16_t x0 = (int16_t)((ARDUBOY_WIDTH - w) / 2);
        const int16_t jit = (age < 8U) ? (int16_t)((s_frame & 1U) ? 1 : -1) : 0;   /* shaky while it tunes in */
        poom_arduboy_set_text_size(2);
        for (int i = 0; i < len; ++i)
        {
            char c[2] = {word[i], 0};
            if ((word[i] != ' ') && (age < (uint32_t)(2 + i * 2)))
            {
                c[0] = (char)('A' + (int)((s_frame * 7U + (uint32_t)i * 13U) % 26U));   /* still scrambled */
            }
            poom_arduboy_set_cursor((int16_t)(x0 + i * 12), (int16_t)(36 + jit));
            (void)poom_arduboy_print(c);
        }
        poom_arduboy_set_text_size(1);
    }
    else if ((letters != NULL) && (letters[0] != '\0'))
    {
        /* letters coming in: shown as they arrive, each with its break-through */
        last_word[0] = '\0';
        const int n = (int)strlen(letters);
        poom_arduboy_set_text_size(2);
        poom_arduboy_set_cursor(4, 36);
        (void)poom_arduboy_print(letters);
        poom_arduboy_set_text_size(1);
        const int16_t x = (int16_t)(4 + n * 12);
        if ((s_frame & 8U) && (x < 116))
        {
            poom_arduboy_draw_fast_hline(x, 50, 10, WHITE);   /* a blinking cursor: waiting for the next */
        }
    }
    else
    {
        last_word[0] = '\0';
        /* the "audio": one bar per sweep step, newest on the right, mirrored like a waveform */
        for (int k = 0; k < SPOOK_SB_TRACE; ++k)
        {
            const int v = trace[(trace_head + k) % SPOOK_SB_TRACE];
            const int16_t x = (int16_t)(6 + k * 2);
            if (v > 2)
            {
                poom_arduboy_draw_fast_vline(x, (int16_t)(44 - v / 2), (int16_t)(v + 1), WHITE);
            }
            else
            {
                /* static between stations: a shimmer of single pixels */
                const int16_t yy = (int16_t)(44 + (int16_t)((s_frame * 3U + (uint32_t)k * 5U) % 5U) - 2);
                poom_arduboy_draw_pixel(x, yy, WHITE);
            }
        }
    }
}

/* Distance from signal strength (log-distance path loss): about -59 dBm at 1 m for a phone-class
   transmitter, falling off with exponent 2.5 indoors. Rough: walls and bodies throw it off. */
/* metres from a signal strength, given what that device reads at 1 m */
static float spook_m_from_(float at1m, float rssi)
{
    float d = powf(10.0f, (at1m - rssi) / 25.0f);
    return (d < 0.3f) ? 0.3f : ((d > 20.0f) ? 20.0f : d);
}

/* A presence's last readings (dBm), lowest first. Returns how many. */
static int spook_dev_sorted_(const spook_dev_t *d, int8_t *v)
{
    const int n = (d->hist_n > 5U) ? 5 : (int)d->hist_n;
    (void)memcpy(v, d->hist, (size_t)n);
    for (int i = 1; i < n; ++i)
    {
        const int8_t x = v[i];
        int j = i - 1;
        while ((j >= 0) && (v[j] > x))
        {
            v[j + 1] = v[j];
            j--;
        }
        v[j + 1] = x;
    }
    return n;
}

/* A presence's signal strength for DISTANCE: the middle one of its last 5 readings, so one odd
   reading (a reflection, a body in the way for a moment) can't throw it. */
static float spook_dev_rssi_(const spook_dev_t *d)
{
    int8_t v[5];
    const int n = spook_dev_sorted_(d, v);
    if (n <= 0)
    {
        return d->rssi_ema;
    }
    return ((n & 1) != 0) ? (float)v[n / 2] : ((float)v[n / 2 - 1] + (float)v[n / 2]) * 0.5f;
}

/* How far away a presence is, and the range it's most likely in. Many Bluetooth devices say how
   strongly they transmit; those that say they're quiet are taken to be a little closer and loud
   ones a little further (half of what they say counts, as their antennas and cases differ). The
   rest are taken as a typical device, -59 dBm at 1 m. The range widens with how much its
   readings disagree (leaving out the highest and lowest), and is never narrower than 3 dB. */
static float spook_dev_m_(const spook_dev_t *d, float *lo, float *hi)
{
    const float at1m = (d->txp != SPOOK_TXP_NONE) ? (-59.0f + (float)d->txp * 0.5f) : -59.0f;
    const float r = spook_dev_rssi_(d);
    int8_t v[5];
    const int n = spook_dev_sorted_(d, v);
    float u = 3.0f;
    if (n >= 4)
    {
        u = (float)(v[n - 2] - v[1]);
    }
    else if (n >= 2)
    {
        u = (float)(v[n - 1] - v[0]);
    }
    u = (u < 3.0f) ? 3.0f : u;
    *lo = spook_m_from_(at1m, r + u);
    *hi = spook_m_from_(at1m, r - u);
    return spook_m_from_(at1m, r);
}

/* a range in whole metres that fits in 5 characters: "<1M", "1-3M", "4M", "6-14M", "10+M" */
static void spook_range_txt_(float lo, float hi, char *out, size_t n)
{
    const int a = (int)(lo + 0.5f);
    const int b = (int)(hi + 0.5f);
    if ((a >= 1) && (a >= b))
    {
        (void)snprintf(out, n, "%dM", a);
    }
    else if (b <= 1)
    {
        (void)snprintf(out, n, "<1M");
    }
    else if (a <= 0)
    {
        (void)snprintf(out, n, "<%dM", b);
    }
    else if (a >= 10)
    {
        (void)snprintf(out, n, "%d+M", a);
    }
    else
    {
        (void)snprintf(out, n, "%d-%dM", a, b);
    }
}

/* where a distance sits on the range scale (0.3 m .. 20 m, log) */
static int16_t spook_range_x_(float m)
{
    const float k = log10f(m / 0.3f) / log10f(20.0f / 0.3f);
    return (int16_t)(12 + k * 112.0f);
}

/* DISTANCE (the range scope), made honest: the POOM has one antenna, so it can tell how FAR a signal is but not which
   way. This is a range scope: the POOM at the left, each unexplained presence on its own lane at
   its estimated distance, and a sonar ping travelling out from the POOM. A blip lights up as the
   ping reaches it. */
static void spook_draw_radar_(const spook_dev_t *devs, int n, float sweep, float near_lo, float near_hi)
{
#define last_n (s_session->radar_last_n)
#define ripple_frame (s_session->radar_ripple_frame)
    char buf[28];
    if (n > last_n)
    {
        ripple_frame = s_frame;
    }
    last_n = n;

    /* the POOM */
    poom_arduboy_draw_rect(3, 27, 6, 9, WHITE);
    poom_arduboy_fill_rect(5, 29, 2, 2, WHITE);
    /* range lines at 1 m, 3 m, 10 m */
    static const float marks[3] = {1.0f, 3.0f, 10.0f};
    static const char *const mlab[3] = {"1M", "3M", "10M"};
    for (int k = 0; k < 3; ++k)
    {
        const int16_t x = spook_range_x_(marks[k]);
        for (int16_t y = 21; y < 44; y = (int16_t)(y + 3))
        {
            poom_arduboy_draw_pixel(x, y, WHITE);
        }
        spook_text_((int16_t)(x - (int16_t)strlen(mlab[k]) * 3 + 1), 46, mlab[k]);
    }
    poom_arduboy_draw_fast_hline(10, 44, 116, WHITE);

    /* the ping: one trip out to 20 m every ~1.6 s, with a fading wake */
    const float phase = fmodf(sweep / (2.0f * (float)M_PI) * 2.0f, 1.0f);
    const int16_t px = (int16_t)(10 + phase * 116.0f);
    for (int k = 0; k < 3; ++k)
    {
        const int16_t wx = (int16_t)(px - k * 3);
        if (wx > 10)
        {
            spook_line_d_(wx, 21, wx, 43, 4 - k);
        }
    }
    /* a new arrival: a ring pulses out of the POOM */
    const uint32_t rf = s_frame - ripple_frame;
    if (rf < 10U)
    {
        poom_arduboy_draw_circle(6, 31, (uint8_t)(4 + rf * 2U), WHITE);
    }

    /* the nearest five, nearest on the top lane */
    int order[5];
    float om[5], olo[5], ohi[5];
    int shown = 0;
    for (int i = 0; i < n; ++i)
    {
        float lo, hi;
        const float m = spook_dev_m_(&devs[i], &lo, &hi);
        int at = shown;
        while ((at > 0) && (m < om[at - 1]))
        {
            if (at < 5)
            {
                order[at] = order[at - 1];
                om[at] = om[at - 1];
                olo[at] = olo[at - 1];
                ohi[at] = ohi[at - 1];
            }
            at--;
        }
        if (at < 5)
        {
            order[at] = i;
            om[at] = m;
            olo[at] = lo;
            ohi[at] = hi;
            shown = (shown < 5) ? shown + 1 : 5;
        }
    }
    for (int l = 0; l < shown; ++l)
    {
        const int16_t x = spook_range_x_(om[l]);
        const int16_t y = (int16_t)(22 + l * 5);
        /* the line through it is the range it's most likely in */
        const int16_t x0 = spook_range_x_(olo[l]);
        const int16_t x1 = spook_range_x_(ohi[l]);
        if (x1 > x0)
        {
            poom_arduboy_draw_fast_hline(x0, y, (int16_t)(x1 - x0 + 1), WHITE);
        }
        const int16_t since = (int16_t)(px - x);
        if ((since >= 0) && (since < 14))
        {
            poom_arduboy_fill_rect((int16_t)(x - 1), (int16_t)(y - 1), 3, 3, WHITE);   /* the ping just hit it */
            poom_arduboy_draw_rect((int16_t)(x - 2), (int16_t)(y - 2), 5, 5, WHITE);
        }
        else
        {
            poom_arduboy_fill_rect((int16_t)(x - 1), (int16_t)(y - 1), 3, 3, WHITE);
        }
    }
    if (n == 0)
    {
        spook_text_(4, 12, "NOTHING NEW");
    }
    else
    {
        (void)snprintf(buf, sizeof(buf), "%d FOUND", n);
        spook_text_(4, 12, buf);
        char rng[12];
        spook_range_txt_(near_lo, near_hi, rng, sizeof(rng));
        (void)snprintf(buf, sizeof(buf), "NEAR %s", rng);
        spook_text_((int16_t)(125 - (int16_t)strlen(buf) * 6), 12, buf);
    }
}

#undef marker
#undef last_word
#undef word_frame
#undef odds_lbl

/* SET CLOCK: the time of day in big digits; UP / DOWN change the hour or minute, A picks which */
static void spook_draw_clock_(int hh, int mm, int field, bool setup)
{
    char buf[12];
    const int h12 = (hh % 12 == 0) ? 12 : hh % 12;
    (void)snprintf(buf, sizeof(buf), "%2d:%02d", h12, mm);
    poom_arduboy_set_text_size(3);
    poom_arduboy_set_cursor(10, 17);
    (void)poom_arduboy_print(buf);
    poom_arduboy_set_text_size(1);
    spook_text_(104, 31, (hh >= 12) ? "PM" : "AM");
    /* a steady bar under the part you're changing; LEFT / RIGHT move it */
    if (field == 0)
    {
        poom_arduboy_fill_rect(10, 41, 34, 2, WHITE);
    }
    else
    {
        poom_arduboy_fill_rect(64, 41, 34, 2, WHITE);
    }
    /* in words, so nobody has to guess: arrows change it, A finishes */
    spook_htext_((int16_t)((128 - spook_htext_width_("LEFT/RIGHT: HOUR OR MINUTES")) / 2), 47, "LEFT/RIGHT: HOUR OR MINUTES", WHITE);
    (void)setup;
}

/* MOTION TRAP: a seismograph with a pen at the right edge, a grid scrolling with the paper,
   and an "armed" ring that breathes while it waits */
static void spook_draw_motion_(const uint8_t *trace, int head, int len, bool armed, int64_t arm_at_us,
                               bool tripped, int64_t now)
{
    const int16_t top = 12, mid = 24, half = 10;
    poom_arduboy_draw_rect(2, top, 124, half * 2 + 3, WHITE);
    /* the paper's grid scrolls left with the trace */
    for (int16_t gx = (int16_t)(4 + (16 - (head % 16))); gx < 124; gx = (int16_t)(gx + 16))
    {
        for (int16_t gy = (int16_t)(top + 2); gy < top + half * 2 + 2; gy = (int16_t)(gy + 3))
        {
            poom_arduboy_draw_pixel(gx, gy, WHITE);
        }
    }
    int last_h = 0;
    for (int i = 0; i < len; ++i)
    {
        const int idx = (head + i) % len;
        const int16_t h = (int16_t)((trace[idx] > half) ? half : trace[idx]);
        const int16_t x = (int16_t)(4 + i);
        if (h > 0)
        {
            poom_arduboy_draw_fast_vline(x, (int16_t)(mid - h), (int16_t)(h * 2 + 1), WHITE);
        }
        else
        {
            poom_arduboy_draw_pixel(x, mid, WHITE);
        }
        last_h = h;
    }
    /* the pen, riding the newest reading */
    poom_arduboy_fill_triangle(125, (int16_t)(mid - last_h), 121, (int16_t)(mid - last_h - 3), 121, (int16_t)(mid - last_h + 3), WHITE);

    const char *state;
    if (tripped)
    {
        state = "TRAP TRIPPED!";
    }
    else if (armed && (now < arm_at_us))
    {
        state = "ARMING... LET GO";
    }
    else if (armed)
    {
        state = "ARMED. WAITING";
    }
    else
    {
        state = "SET IT DOWN + ARM";
    }
    if (s_knocks_total > 0)
    {
        char kb[12];
        (void)snprintf(kb, sizeof(kb), "KNOCKS %d", s_knocks_total);
        poom_arduboy_draw_tiny_text((int16_t)(124 - poom_arduboy_tiny_text_width(kb)), 37, kb, WHITE);
    }
    const int16_t w = (int16_t)(strlen(state) * 6 - 1);
    int16_t x0 = (int16_t)((ARDUBOY_WIDTH - w) / 2);
    if (armed && !tripped)
    {
        /* a small ring beside the words that slowly grows and shrinks: it's listening */
        const uint8_t rr = (uint8_t)(2.0f + 1.5f * (1.0f + sinf((float)s_frame * 0.25f)));
        x0 = (int16_t)(x0 + 5);
        poom_arduboy_draw_circle((int16_t)(x0 - 8), 49, rr, WHITE);
    }
    if (tripped)
    {
        x0 = (int16_t)(x0 + ((s_frame & 2U) ? 1 : -1));   /* the words shake */
    }
    poom_arduboy_set_text_size(1);
    poom_arduboy_set_cursor(x0, 46);   /* a clear gap under the knock count */
    (void)poom_arduboy_print(state);
    if (tripped)
    {
        /* black words on a steady white bar */
        poom_arduboy_fill_rect((int16_t)(x0 - 2), 45, (int16_t)(w + 4), 9, INVERT);
    }
}

#undef last_n
#undef ripple_frame

/* LOG: the evidence, newest first. A new entry slides in from the right; UP / DOWN scroll. */
static void spook_draw_log_(int scroll)
{
#define last_count (s_session->log_last_count)
#define slide_frame (s_session->log_slide_frame)
    if (s_log_count == 0)
    {
        spook_ghost_(64, 12, GHOST_SLEEPY, s_frame);
        spook_text_(19, 35, "NO EVIDENCE YET");
        /* three dots that walk along: still listening */
        char dots[4] = {' ', ' ', ' ', 0};
        for (int i = 0; i < (int)((s_frame / 8U) % 4U); ++i)
        {
            dots[i] = '.';
        }
        spook_text_(28, 45, "KEEP HUNTING");
        spook_text_(100, 45, dots);
        return;
    }
    if (s_log_count != last_count)
    {
        slide_frame = s_frame;
        last_count = s_log_count;
    }
    for (int row = 0; row < 5; ++row)
    {
        const int idx = s_log_count - 1 - scroll - row;
        if (idx < 0)
        {
            break;
        }
        char t[8];
        char line[32];
        spook_fmt_time_(s_log[idx].t_ms, t, sizeof(t));
        (void)snprintf(line, sizeof(line), "%s %-4s %s", t, spook_ev_label_(s_log[idx].type), s_log[idx].text);
        line[20] = '\0';   /* 20 characters fit, with a 3 px gap before the scroll bar */
        int16_t x = 3;
        if ((row == 0) && (scroll == 0))
        {
            const uint32_t f = s_frame - slide_frame;
            x = (f < 6U) ? (int16_t)(3 + (int16_t)((6U - f) * (6U - f) * 3U)) : 3;   /* eases in */
        }
        spook_text_(x, (int16_t)(12 + row * 8), line);
    }
    if (s_log_count > 5)
    {
        /* a little scroll bar on the right edge */
        const int16_t bar_h = (int16_t)(40 * 5 / s_log_count);
        const int16_t bar_y = (int16_t)(12 + (40 - bar_h) * scroll / ((s_log_count - 5) > 0 ? (s_log_count - 5) : 1));
        poom_arduboy_draw_fast_vline(125, bar_y, bar_h, WHITE);
    }
}

#undef last_count
#undef slide_frame

/* ======================================================================== */
/* Radios: one at a time, taking turns                                      */
/* ======================================================================== */

#define s_radio (s_session->radio)


/* ======================================================================== */
/* Knock detector: the LSM6DS3TR-C's built-in tap detection                  */
/* ======================================================================== */
static bool spook_lsm_write_(uint8_t reg, uint8_t val)
{
    i2c_lock();
    i2c_start();
    uint8_t ok = i2c_tx_dev(SPOOK_LSM_ADDR, &reg, 1, false, true);
    if (ok == 0U)
    {
        ok = i2c_tx_dev(SPOOK_LSM_ADDR, &val, 1, true, true);
    }
    i2c_unlock();
    return ok == 0U;
}

static bool spook_lsm_read_(uint8_t reg, uint8_t *val)
{
    i2c_lock();
    i2c_start();
    uint8_t ok = i2c_tx_dev(SPOOK_LSM_ADDR, &reg, 1, false, true);
    if (ok == 0U)
    {
        ok = i2c_rx_dev(SPOOK_LSM_ADDR, val, 1);
    }
    i2c_unlock();
    return ok == 0U;
}

static bool spook_lsm_read_n_(uint8_t reg, uint8_t *buf, uint16_t n)
{
    i2c_lock();
    i2c_start();
    uint8_t ok = i2c_tx_dev(SPOOK_LSM_ADDR, &reg, 1, false, true);
    if (ok == 0U)
    {
        ok = i2c_rx_dev(SPOOK_LSM_ADDR, buf, n);
    }
    i2c_unlock();
    return ok == 0U;
}

/* Every motion reading, not one per tick: the motion chip keeps its own readings in its FIFO,
   and each tick PolterPoom takes all the new ones.  The FIFO state lives in the PSRAM session. */
#define s_fifo_ok (s_session->fifo_ok)
#define s_fifo_ring (s_session->fifo_ring)
#define s_fifo_ring_n (s_session->fifo_ring_n)
#define s_fifo_ring_head (s_session->fifo_ring_head)
#define s_fifo_set (s_session->fifo_set)
#define s_fifo_gyro (s_session->fifo_gyro)
#define s_fifo_burst (s_session->fifo_burst)
#define s_ctrl7_was (s_session->ctrl7_was)
#define s_ctrl7_saved (s_session->ctrl7_saved)
#define s_ctrl2_was (s_session->ctrl2_was)
#define s_ctrl8_was (s_session->ctrl8_was)
#define s_ctrl28_saved (s_session->ctrl28_saved)
#define s_gy_bias (s_session->gy_bias)
#define s_gy_sum (s_session->gy_sum)
#define s_gy_lo (s_session->gy_lo)
#define s_gy_hi (s_session->gy_hi)
#define s_gy_win_n (s_session->gy_win_n)
#define s_gy_ready (s_session->gy_ready)
#define s_grav_set (s_session->grav_set)
#define s_gy_ang (s_session->gy_ang)
#define s_gy_fast (s_session->gy_fast)
#define s_grav (s_session->grav)
#define s_vib_n (s_session->vib_n)
#define s_vib_mean (s_session->vib_mean)
#define s_vib_floor (s_session->vib_floor)
#define s_thud (s_session->thud)
#define s_thud_n (s_session->thud_n)
#define s_vib_init (s_session->vib_init)

typedef struct
{
    float da_max;
    float jolt_max;
    float spin_max;
    float turned;
    bool yaw;
    bool steps;
} spook_motion_t;

static void spook_motion_reset_(void)
{
    (void)memset(s_fifo_set, 0, sizeof(s_fifo_set));
    (void)memset(s_gy_bias, 0, sizeof(s_gy_bias));
    (void)memset(s_gy_sum, 0, sizeof(s_gy_sum));
    (void)memset(s_gy_lo, 0, sizeof(s_gy_lo));
    (void)memset(s_gy_hi, 0, sizeof(s_gy_hi));
    (void)memset(s_gy_ang, 0, sizeof(s_gy_ang));
    (void)memset(s_gy_fast, 0, sizeof(s_gy_fast));
    (void)memset(s_grav, 0, sizeof(s_grav));
    (void)memset(s_thud, 0, sizeof(s_thud));
    s_fifo_gyro = false;
    s_fifo_burst = 0;
    s_gy_win_n = 0;
    s_gy_ready = false;
    s_grav_set = false;
    s_vib_n = 0U;
    s_vib_mean = 0.0f;
    s_vib_floor = 0.0f;
    s_thud_n = 0;
    s_vib_init = false;
}

static void spook_motion_sample_(const int16_t *set, spook_motion_t *m)
{
    const float a[3] = {
        (float)set[3] * 0.061f,
        (float)set[4] * 0.061f,
        (float)set[5] * 0.061f,
    };
    const float g[3] = {
        (float)set[0] * SPOOK_GYRO_DPS,
        (float)set[1] * SPOOK_GYRO_DPS,
        (float)set[2] * SPOOK_GYRO_DPS,
    };
    const float amag = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    const float jolt = fabsf(amag - 1000.0f);
    m->jolt_max = (jolt > m->jolt_max) ? jolt : m->jolt_max;

    if (s_fifo_ring_n == SPOOK_FIFO_LAG)
    {
        const float *old = s_fifo_ring[s_fifo_ring_head];
        const float da = fabsf(a[0] - old[0]) + fabsf(a[1] - old[1]) + fabsf(a[2] - old[2]);
        m->da_max = (da > m->da_max) ? da : m->da_max;
    }
    for (int k = 0; k < 3; ++k)
    {
        s_fifo_ring[s_fifo_ring_head][k] = a[k];
    }
    s_fifo_ring_head = (s_fifo_ring_head + 1) % SPOOK_FIFO_LAG;
    s_fifo_ring_n = (s_fifo_ring_n < SPOOK_FIFO_LAG) ? s_fifo_ring_n + 1 : SPOOK_FIFO_LAG;

    if (!s_gy_ready)
    {
        for (int k = 0; k < 3; ++k)
        {
            s_gy_sum[k] += g[k];
            if (s_gy_win_n == 0 || g[k] < s_gy_lo[k]) s_gy_lo[k] = g[k];
            if (s_gy_win_n == 0 || g[k] > s_gy_hi[k]) s_gy_hi[k] = g[k];
        }
        s_gy_win_n++;
        if (s_gy_win_n >= 104)
        {
            for (int k = 0; k < 3; ++k) s_gy_bias[k] = s_gy_sum[k] / (float)s_gy_win_n;
            s_gy_ready = true;
        }
    }
    else
    {
        for (int k = 0; k < 3; ++k)
        {
            const float dps = g[k] - s_gy_bias[k];
            s_gy_ang[k] += dps * SPOOK_FIFO_DT;
            s_gy_fast[k] = s_gy_fast[k] * 0.92f + dps * 0.08f;
        }
        const float turn = fabsf(s_gy_ang[0]) + fabsf(s_gy_ang[1]) + fabsf(s_gy_ang[2]);
        if (turn >= SPOOK_TURN_DEG)
        {
            m->turned = turn;
            m->yaw = fabsf(s_gy_ang[2]) >= fabsf(s_gy_ang[0]) && fabsf(s_gy_ang[2]) >= fabsf(s_gy_ang[1]);
        }
    }

    if (!s_grav_set)
    {
        for (int k = 0; k < 3; ++k) s_grav[k] = a[k];
        s_grav_set = true;
    }
    else
    {
        for (int k = 0; k < 3; ++k) s_grav[k] = s_grav[k] * 0.98f + a[k] * 0.02f;
    }

    /* A short, regular sequence of thuds is a useful human-presence hint. */
    if ((jolt > 180.0f) && (s_thud_n < SPOOK_THUDS))
    {
        const int64_t now = esp_timer_get_time();
        if ((s_thud_n == 0) || ((now - (int64_t)s_thud[s_thud_n - 1]) >= 180000LL &&
                               (now - (int64_t)s_thud[s_thud_n - 1]) <= 1400000LL))
        {
            s_thud[s_thud_n++] = now;
        }
        else if (s_thud_n > 0)
        {
            s_thud_n = 0;
        }
    }
    if (s_thud_n >= SPOOK_THUDS)
    {
        m->steps = true;
        s_thud_n = 0;
    }
}

static bool spook_fifo_setup_(void)
{
    uint8_t c3 = 0U, c5 = 0U, c7 = 0U, c2 = 0U, c8 = 0U;
    if (!spook_lsm_read_(0x16U, &c7) || !spook_lsm_read_(0x11U, &c2) || !spook_lsm_read_(0x17U, &c8))
    {
        return false;
    }
    s_ctrl7_was = c7;
    s_ctrl2_was = c2;
    s_ctrl8_was = c8;
    s_ctrl7_saved = true;
    s_ctrl28_saved = true;
    const bool ok = spook_lsm_write_(0x0AU, 0x00U) &&   /* bypass, which empties it */
                    spook_lsm_write_(0x06U, 0x00U) &&   /* FIFO_CTRL1 / 2: no threshold */
                    spook_lsm_write_(0x07U, 0x00U) &&
                    spook_lsm_write_(0x11U, (uint8_t)((c2 & 0x0FU) | 0x50U)) && /* gyro: 208 Hz */
                    spook_lsm_write_(0x17U, (uint8_t)((c8 & 0x1FU) | 0xC0U)) && /* XL: FIFO-safe filter */
                    spook_lsm_write_(0x08U, 0x11U) &&   /* FIFO_CTRL3: gyro + accelerometer, no decimation */
                    spook_lsm_write_(0x09U, 0x00U) &&   /* FIFO_CTRL4: nothing else */
                    spook_lsm_write_(0x0AU, 0x2EU) &&   /* FIFO_CTRL5: 208 readings a second, continuous */
                    spook_lsm_write_(0x16U, (uint8_t)(c7 & 0xBFU)) && /* no gyro high-pass in FIFO */
                    spook_lsm_read_(0x08U, &c3) && spook_lsm_read_(0x0AU, &c5) && spook_lsm_read_(0x16U, &c7);
    s_fifo_ring_n = 0;
    s_fifo_ring_head = 0;
    s_fifo_burst = 0;
    s_fifo_gyro = ok && (c3 == 0x11U) && (c5 == 0x2EU) && ((c7 & 0x40U) == 0U);
    if (s_fifo_gyro)
    {
        spook_motion_reset_();
        s_fifo_gyro = true;
        return true;
    }
    (void)spook_lsm_write_(0x0AU, 0x00U);
    (void)spook_lsm_write_(0x11U, c2);
    (void)spook_lsm_write_(0x17U, c8);
    (void)spook_lsm_write_(0x16U, s_ctrl7_was);
    s_ctrl7_saved = false;
    s_ctrl28_saved = false;
    return false;
}

static void spook_fifo_end_(void)
{
    if (s_fifo_ok || s_ctrl7_saved || s_ctrl28_saved)
    {
        (void)spook_lsm_write_(0x0AU, 0x00U);   /* back to bypass */
        if (s_ctrl7_saved) (void)spook_lsm_write_(0x16U, s_ctrl7_was);
        if (s_ctrl28_saved)
        {
            (void)spook_lsm_write_(0x11U, s_ctrl2_was);
            (void)spook_lsm_write_(0x17U, s_ctrl8_was);
        }
        s_fifo_ok = false;
        s_ctrl7_saved = false;
        s_ctrl28_saved = false;
    }
}

/* Takes every new reading. Returns how many; *da_max is the biggest change over 50 ms (mg, summed
   over the 3 axes) and *jolt_max the biggest pull away from 1 g. */
static int spook_fifo_poll_(float *da_max, float *jolt_max, spook_motion_t *motion)
{
    *da_max = 0.0f;
    *jolt_max = 0.0f;
    (void)memset(motion, 0, sizeof(*motion));
    uint8_t st[2] = {0U, 0U}, pt[2] = {0U, 0U};
    if (!s_fifo_ok || !spook_lsm_read_n_(0x3AU, st, 2U))         /* FIFO_STATUS1 / 2 */
    {
        return 0;
    }
    if ((st[1] & 0x10U) != 0U)                                    /* empty */
    {
        return 0;
    }
    int words = (int)st[0] | ((int)(st[1] & 0x07U) << 8);
    if (words > SPOOK_FIFO_MAX * SPOOK_FIFO_SET)
    {
        (void)spook_lsm_write_(0x0AU, 0x00U);
        (void)spook_lsm_write_(0x0AU, 0x2EU);
        s_fifo_ring_n = 0;
        s_fifo_ring_head = 0;
        return 0;
    }
    if (!spook_lsm_read_n_(0x3CU, pt, 2U))                       /* FIFO_STATUS3 / 4: which axis is next */
    {
        return 0;
    }
    int axis = ((int)pt[0] | ((int)(pt[1] & 0x03U) << 8)) % SPOOK_FIFO_SET;
    int set_axis = axis;
    int got = 0;
    for (int w = 0; w < words; ++w)
    {
        uint8_t b[2];
        if (!spook_lsm_read_n_(0x3EU, b, 2U))                     /* FIFO_DATA_OUT_L / H */
        {
            break;
        }
        s_fifo_set[set_axis] = (int16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
        set_axis = (set_axis + 1) % SPOOK_FIFO_SET;
        if (set_axis == 0)
        {
            spook_motion_sample_(s_fifo_set, motion);
            *da_max = (motion->da_max > *da_max) ? motion->da_max : *da_max;
            *jolt_max = (motion->jolt_max > *jolt_max) ? motion->jolt_max : *jolt_max;
            got++;
        }
        axis = (axis + 1) % SPOOK_FIFO_SET;
    }
    motion->spin_max = s_gy_fast[0] + s_gy_fast[1] + s_gy_fast[2];
    return got;
}

/* Turns on single-tap detection on all three axes, latched so a tap between two of our reads
   isn't lost. The accelerometer runs at 416 Hz, which tap detection needs. Threshold 2 is
   2 x 62.5 mg: a knock on the table the POOM lies on, not a footstep in the next room. */
static bool spook_tap_setup_(void)
{
    uint8_t ctrl1 = 0U, wake = 0U;
    if (!spook_lsm_read_(0x10U, &ctrl1) || !spook_lsm_read_(0x5BU, &wake))      /* CTRL1_XL, WAKE_UP_THS */
    {
        return false;
    }
    return spook_lsm_write_(0x10U, (uint8_t)((ctrl1 & 0x0FU) | 0x60U)) &&       /* 416 Hz, keep scale + filter */
           spook_lsm_write_(0x58U, 0x8FU) &&                                    /* TAP_CFG: enable, x/y/z, latched */
           spook_lsm_write_(0x59U, 0x02U) &&                                    /* TAP_THS_6D: threshold 2 */
           spook_lsm_write_(0x5AU, 0x06U) &&                                    /* INT_DUR2: quiet 1, shock 2 */
           spook_lsm_write_(0x5BU, (uint8_t)(wake & 0x7FU));                    /* single taps only */
}

/* true when the chip felt a tap since the last read (reading clears it) */
static bool spook_tap_read_(void)
{
    uint8_t src = 0U;
    if (!s_tap_ok || !spook_lsm_read_(0x1CU, &src))                              /* TAP_SRC */
    {
        return false;
    }
    return (src & 0x60U) != 0U;                                                  /* TAP_IA or SINGLE_TAP */
}

/* ======================================================================== */
/* Radio energy sweep: the Zigbee radio's energy detect on channels 11-26   */
/* ======================================================================== */
/* The 802.15.4 radio can measure raw radio energy on a channel, whatever is making it: Wi-Fi,
   Bluetooth, microwaves, baby monitors, anything in the 2.4 GHz band. That's a real field
   reading. Each channel's normal level is learned while calibrating; a jump of 10 dB or more
   above it is a spike. */
#define SPOOK_ED_CH0 (11)
#define SPOOK_ED_SYMBOLS (24U)      /* 24 symbols x 16 us = 384 us per channel */
#define SPOOK_ED_SPIKE_DB (10)
#define s_ed_now (s_session->ed_now)
#define s_ed_base (s_session->ed_base)
#define s_ed_peak (s_session->ed_peak)
#define s_ed_have_base (s_session->ed_have_base)
#define s_ed_excess (s_session->ed_excess)
/* Learning the room: each channel's loudest reading in each second, and the two loudest
   seconds so far. The room's level is the second of those: the loudest it got more than once,
   so one burst (a phone checking in) can't make a channel look louder than it really is. */
#define s_ed_sec (s_session->ed_sec)
#define s_ed_top (s_session->ed_top)
#define s_ed_pending (s_session->ed_pending)
#define s_ed_sec_end_us (s_session->ed_sec_end_us)

/* keeps the two biggest values, biggest first */
static void spook_top2_i8_(int8_t *top, int8_t v)
{
    if (v > top[0])
    {
        top[1] = top[0];
        top[0] = v;
    }
    else if (v > top[1])
    {
        top[1] = v;
    }
}

static void spook_ed_flush_(void)
{
    for (int i = 0; i < SPOOK_ED_N; ++i)
    {
        if (s_ed_sec[i] > -127)
        {
            spook_top2_i8_(s_ed_top[i], s_ed_sec[i]);
            const int8_t lvl = (s_ed_top[i][1] > -127) ? s_ed_top[i][1] : s_ed_top[i][0];
            s_ed_base[i] = (lvl > -100) ? (float)lvl : -100.0f;
        }
        s_ed_sec[i] = -127;
    }
}

static void IRAM_ATTR spook_ed_done_cb_(int8_t power, void *user)
{
    (void)user;
    s_ed_power = power;
    s_ed_done = true;
}

static bool spook_ed_begin_(void)
{
    s_ed_trace_pass = 0U;
    return poom_scanner_core_start_ieee802154_energy(spook_ed_done_cb_, NULL) == ESP_OK;
}

static void spook_ed_end_(void)
{
    (void)poom_scanner_core_stop();
}

/* one pass over all 16 channels (about 7 ms) */
static void spook_ed_pass_(void)
{
    const uint32_t pass = s_ed_trace_pass++;
    const bool trace = (pass < 2U);
    if (trace)
    {
        SPOOK_PRINT(SPOOK_TAG, "ED pass begin pass=%u", (unsigned)pass);
    }
    for (int i = 0; i < SPOOK_ED_N; ++i)
    {
        s_ed_now[i] = -127;
        s_ed_done = false;
        const uint8_t channel = (uint8_t)(SPOOK_ED_CH0 + i);
        if (trace)
        {
            SPOOK_PRINT(SPOOK_TAG, "ED ch=%u set begin", (unsigned)channel);
        }
        const esp_err_t set_err = poom_scanner_core_ieee802154_set_channel(channel);
        if (trace)
        {
            SPOOK_PRINT(SPOOK_TAG, "ED ch=%u set end err=%s", (unsigned)channel, esp_err_to_name(set_err));
        }
        if (set_err != ESP_OK)
        {
            continue;
        }
        if (trace)
        {
            SPOOK_PRINT(SPOOK_TAG, "ED ch=%u detect begin", (unsigned)channel);
        }
        const esp_err_t detect_err = poom_scanner_core_ieee802154_energy_detect(SPOOK_ED_SYMBOLS);
        if (trace)
        {
            SPOOK_PRINT(SPOOK_TAG, "ED ch=%u detect end err=%s", (unsigned)channel, esp_err_to_name(detect_err));
        }
        if (detect_err != ESP_OK)
        {
            continue;
        }
        for (int w = 0; (w < 40) && !s_ed_done; ++w)
        {
            esp_rom_delay_us(25);
        }
        if (s_ed_done)
        {
            s_ed_now[i] = s_ed_power;
        }
        if (trace)
        {
            SPOOK_PRINT(SPOOK_TAG, "ED ch=%u wait end done=%d power=%d", (unsigned)channel, s_ed_done,
                        (int)s_ed_power);
        }
    }
    if (trace)
    {
        SPOOK_PRINT(SPOOK_TAG, "ED pass end pass=%u", (unsigned)pass);
    }
}

/* Learns the room while calibrating (the loudest each channel gets more than once, not its one
   loudest moment), then reports the biggest jump over it (in dB) and which channel it was on.
   Steady new sources fade into the room over a minute or so. */
static int spook_ed_judge_(bool learning, bool baseline_set, int *channel)
{
    int best = 0;
    *channel = -1;
    const int64_t now = esp_timer_get_time();
    if (s_ed_pending && (!learning || (now >= s_ed_sec_end_us)))
    {
        spook_ed_flush_();   /* a second of learning is over (or learning ended): keep it */
        s_ed_pending = false;
    }
    if (learning && !s_ed_pending)
    {
        s_ed_sec_end_us = now + 1000000LL;
    }
    for (int i = 0; i < SPOOK_ED_N; ++i)
    {
        const int v = s_ed_now[i];
        if (v == -127)
        {
            continue;
        }
        s_ed_peak[i] = ((float)v > s_ed_peak[i]) ? (float)v : (s_ed_peak[i] - 0.4f);
        if (learning || !s_ed_have_base)
        {
            if (!s_ed_have_base)
            {
                for (int k = 0; k < SPOOK_ED_N; ++k)
                {
                    /* not calibrating: start from what each channel reads right now */
                    s_ed_base[k] = (!learning && (s_ed_now[k] > -100)) ? (float)s_ed_now[k] : -100.0f;
                    s_ed_sec[k] = -127;
                    s_ed_top[k][0] = -127;
                    s_ed_top[k][1] = -127;
                }
                s_ed_have_base = true;
                s_ed_pending = false;
                s_ed_sec_end_us = now + 1000000LL;
            }
            if (learning)
            {
                s_ed_sec[i] = ((int8_t)v > s_ed_sec[i]) ? (int8_t)v : s_ed_sec[i];
                s_ed_pending = true;
            }
            continue;
        }
        const int over = (int)((float)v - s_ed_base[i]);
        if (baseline_set && (over > best))
        {
            best = over;
            *channel = SPOOK_ED_CH0 + i;
        }
        if ((float)v > s_ed_base[i])
        {
            s_ed_base[i] += ((float)v - s_ed_base[i]) * 0.005f;
        }
    }
    s_ed_excess = best;
    return best;
}

/* RF SWEEP: raw radio energy on the 16 Zigbee channels (2405-2480 MHz). A bar per channel,
   a dotted tick at the room's calibrated level, and a peak dot that slowly falls. */
static void spook_draw_rfsweep_(bool live)
{
    char buf[24];
    if (!live)
    {
        spook_text_c_(24, "TUNING THE RADIO...");
        spook_busy_bar_(14, 36, 100, 7, 1.0f);
        return;
    }
    int top = 0, top_dbm = -127;
    for (int i = 0; i < SPOOK_ED_N; ++i)
    {
        if (s_ed_now[i] > top_dbm)
        {
            top_dbm = s_ed_now[i];
            top = i;
        }
    }
    if (s_ed_excess >= SPOOK_ED_SPIKE_DB)
    {
        (void)snprintf(buf, sizeof(buf), "SPIKE +%ddB", s_ed_excess);
        spook_text_(4, 12, buf);
        poom_arduboy_fill_rect(2, 11, (int16_t)(strlen(buf) * 6 + 3), 9, INVERT);
    }
    else
    {
        spook_text_(3, 12, s_ed_have_base ? "NORMAL SET" : "LEARNING");
    }
    (void)snprintf(buf, sizeof(buf), "%ddBm", top_dbm);
    spook_text_((int16_t)(125 - (int16_t)strlen(buf) * 6), 12, buf);
    /* bars: -100 dBm at the floor, -40 dBm at the top */
    const int16_t floor_y = 53, h = 29;
    for (int i = 0; i < SPOOK_ED_N; ++i)
    {
        const int16_t x = (int16_t)(4 + i * 7 + 1);
        int v = s_ed_now[i];
        v = (v < -100) ? -100 : ((v > -40) ? -40 : v);
        const int16_t bh = (int16_t)((v + 100) * h / 60);
        if (bh > 0)
        {
            poom_arduboy_fill_rect(x, (int16_t)(floor_y - bh), 5, bh, WHITE);
        }
        float b = s_ed_base[i];
        b = (b < -100.0f) ? -100.0f : ((b > -40.0f) ? -40.0f : b);
        const int16_t by = (int16_t)(floor_y - (int16_t)((b + 100.0f) * (float)h / 60.0f));
        if (s_ed_have_base)
        {
            poom_arduboy_draw_pixel((int16_t)(x - 1), by, WHITE);
            poom_arduboy_draw_pixel((int16_t)(x + 5), by, WHITE);
        }
        float p = s_ed_peak[i];
        p = (p < -100.0f) ? -100.0f : ((p > -40.0f) ? -40.0f : p);
        const int16_t py = (int16_t)(floor_y - (int16_t)((p + 100.0f) * (float)h / 60.0f) - 2);
        poom_arduboy_draw_fast_hline((int16_t)(x + 1), py, 3, WHITE);
        if (i == top)
        {
            char cl[4];
            (void)snprintf(cl, sizeof(cl), "%d", SPOOK_ED_CH0 + i);
            int16_t lx = (int16_t)(x + 3 - poom_arduboy_tiny_text_width(cl) / 2);
            lx = (lx < 3) ? 3 : ((lx > 117) ? 117 : lx);
            poom_arduboy_draw_tiny_text(lx, (int16_t)(py - 7), cl, WHITE);
        }
    }
    poom_arduboy_draw_fast_hline(3, (int16_t)(floor_y + 1), 122, WHITE);
}

#define s_csi (s_session->csi)
#define s_no_motion (s_session->no_motion)
#define s_radio_warn_kind (s_session->radio_warn_kind)
#define s_radio_warn_until_us (s_session->radio_warn_until_us)

static void spook_radio_stop_(void)
{
    const bool was_on = (s_radio != RADIO_NONE);
    const spook_radio_t previous = s_radio;
    const int64_t started_us = esp_timer_get_time();
    if (was_on)
    {
        SPOOK_PRINT(SPOOK_TAG, "radio stop begin mode=%d", (int)previous);
    }
    switch (s_radio)
    {
        case RADIO_BLE:
            poom_ble_scan_register_cb(NULL);
            (void)poom_ble_scan_stop();
            break;
        case RADIO_WIFI:
        case RADIO_ZB:
            (void)poom_scanner_core_stop();
            break;
        case RADIO_ED:
            spook_ed_end_();
            break;
        case RADIO_CSI:
            for (int tries = 0; tries < 20; ++tries)
            {
                esp_err_t err = poom_wifi_csi_stop(&s_csi);
                if (err == ESP_OK)
                {
                    err = poom_wifi_ctrl_deinit();
                }
                if (err == ESP_OK)
                {
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(100));
            }
            (void)poom_wifi_scanner_clear_ap_records();
            break;
        default:
            break;
    }
    s_radio = RADIO_NONE;
    if (was_on)
    {
        /* a radio's own tasks are tidied away by the system a moment after it stops; wait for
           that, so the next radio starts with all of that memory back */
        vTaskDelay(pdMS_TO_TICKS(30));
        SPOOK_PRINT(SPOOK_TAG, "radio stop done mode=%d elapsed=%lldms", (int)previous,
                 (long long)((esp_timer_get_time() - started_us) / 1000LL));
    }
}

#define s_radio_last_err (s_session->radio_last_err)
static bool spook_radio_start_(spook_radio_t r)
{
    esp_err_t err = ESP_FAIL;
    SPOOK_PRINT(SPOOK_TAG, "radio start request mode=%d", (int)r);
    spook_radio_stop_();
    switch (r)
    {
        case RADIO_BLE:
            poom_ble_scan_set_uart_forward_enabled(false);
            poom_ble_scan_set_scan_type(BLE_SCAN_TYPE_ACTIVE);
            poom_ble_scan_register_cb(spook_ble_cb_);
            err = poom_ble_scan_start();
            if (err != ESP_OK)
            {
                poom_ble_scan_register_cb(NULL);
            }
            break;
        case RADIO_WIFI:
            err = poom_scanner_core_start_wifi(120U);       /* hops every 2.4 and 5 GHz channel */
            break;
        case RADIO_ZB:
            err = poom_scanner_core_start_ieee802154(180U); /* Zigbee / Thread channels 11-26 */
            break;
        case RADIO_ED:
            err = spook_ed_begin_() ? ESP_OK : ESP_FAIL;
            break;
        default:
            break;
    }
    s_radio = (err == ESP_OK) ? r : RADIO_NONE;
    s_radio_last_err = err;
    if (err != ESP_OK)
    {
        s_radio_warn_kind = (int8_t)r;
        s_radio_warn_until_us = esp_timer_get_time() + 6000000LL;
    }
    SPOOK_PRINT(SPOOK_TAG, "radio start result mode=%d ok=%d err=%s", (int)r, err == ESP_OK,
             esp_err_to_name(err));
    return (err == ESP_OK);
}

/* Finds the strongest Wi-Fi source and starts the disturbance detector on it. Blocks for a
   few seconds while it listens. Returns false when there is no Wi-Fi to watch. */
/* ======================================================================== */
/* RuvSense-style reading of the Wi-Fi field                                 */
/* ======================================================================== */
/* After RuView's RuvSense (github.com/ruvnet/RuView): the same three answers its "heads" give,
   worked out here from the POOM's once-a-second motion scores instead of a trained model.
     presence  0..1, "someone is there" from 0.3 up (RuvSense's presence line)
     activity  nobody / someone still / shifting / walking
     thud      a sharp burst and then dead stillness (RuvSense calls it a fall alert) */
typedef enum { ACT_NONE = 0, ACT_STILL, ACT_SHIFT, ACT_WALK } spook_act_t;
#define SPOOK_PRESENCE_LINE (0.3f)
#define SPOOK_CSI_POSSIBLE (12)   /* the motion model's own lines */
#define SPOOK_CSI_MOTION (28)

typedef struct
{
    spook_act_t act;
    float presence;
    bool thud;
} spook_sense_t;

static void spook_sense_(const poom_csi_status_t *st, int breath_bpm, spook_sense_t *out)
{
    out->act = ACT_NONE;
    out->presence = 0.0f;
    out->thud = false;
    if (!st->calibrated)
    {
        return;
    }
    /* the last 10 seconds */
    int valid = 0, moving = 0, stirring = 0, run = 0, longest = 0, sum = 0;
    for (int i = 54; i < 64; ++i)
    {
        const uint8_t v = st->history[i];
        if (v == 255U)
        {
            run = 0;
            continue;
        }
        valid++;
        sum += v;
        if (v >= SPOOK_CSI_MOTION)
        {
            moving++;
            run++;
            longest = (run > longest) ? run : longest;
        }
        else
        {
            run = 0;
            if (v >= SPOOK_CSI_POSSIBLE)
            {
                stirring++;
            }
        }
    }
    if (valid < 6)
    {
        return;   /* too few good seconds to say anything */
    }
    const float mean = (float)sum / (float)valid;
    /* activity: walking is steady movement, shifting is bursts, still is a breathing body */
    if ((moving >= 6) && (longest >= 4))
    {
        out->act = ACT_WALK;
        out->presence = 1.0f;
    }
    else if ((moving >= 1) || (stirring >= 3))
    {
        out->act = ACT_SHIFT;
        out->presence = 0.45f + 0.06f * (float)moving + 0.03f * (float)stirring;
    }
    else if (breath_bpm > 0)
    {
        out->act = ACT_STILL;
        out->presence = 0.6f;
    }
    else
    {
        out->presence = 0.3f * mean / (float)SPOOK_CSI_POSSIBLE;   /* a quiet room stays under the line */
        if (out->presence >= SPOOK_PRESENCE_LINE)
        {
            out->act = ACT_STILL;
        }
    }
    out->presence = (out->presence > 1.0f) ? 1.0f : out->presence;
    /* thud: a big burst a few seconds back, then 8 seconds of nothing */
    int peak = 0;
    for (int i = 48; i < 56; ++i)
    {
        peak = ((st->history[i] != 255U) && (st->history[i] > peak)) ? st->history[i] : peak;
    }
    bool dead = true;
    for (int i = 56; i < 64; ++i)
    {
        dead = dead && (st->history[i] != 255U) && (st->history[i] < SPOOK_CSI_POSSIBLE);
    }
    out->thud = (peak >= 60) && dead;
}

static const char *spook_act_name_(spook_act_t a)
{
    switch (a)
    {
        case ACT_WALK: return "WALKING!";
        case ACT_SHIFT: return "SHIFTING";
        case ACT_STILL: return "SOMEONE STILL";
        default: return "ALL CALM";
    }
}

#define s_csi_pick (s_session->csi_pick)
/* Why the last try to start the Wi-Fi reading failed: 0 = it worked, 1 = no Wi-Fi was heard,
   2 = the radio wouldn't start (most often not enough free memory). */
#define s_csi_fail (s_session->csi_fail)
#define s_csi_fail_kb (s_session->csi_fail_kb)
#define s_csi_bssid (s_session->csi_bssid)
#define s_csi_channel (s_session->csi_channel)
#define s_csi_rssi (s_session->csi_rssi)
#define s_csi_have (s_session->csi_have)
#define s_csi_phone (s_session->csi_phone)
#define s_csi_recheck (s_session->csi_recheck)

static bool spook_ap_phone_(const wifi_ap_record_t *ap)
{
    char name[33];
    (void)memcpy(name, ap->ssid, sizeof(name) - 1U);
    name[sizeof(name) - 1U] = '\0';
    for (char *p = name; *p != '\0'; ++p) *p = (char)tolower((unsigned char)*p);
    static const char *const words[] = {"iphone", "android", "pixel", "galaxy", "hotspot", "direct-", "mifi", "poco"};
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
    {
        if (strstr(name, words[i]) != NULL) return true;
    }
    return false;
}

static int spook_ap_score_(const wifi_ap_record_t *ap)
{
    int score = (int)ap->rssi * 2;
    if (spook_ap_phone_(ap)) score += 12;
    if ((ap->authmode == WIFI_AUTH_OPEN) && (ap->rssi > -70)) score += 2;
    return score;
}

static bool spook_csi_cancel_requested_(void)
{
    bool cancel = true;
    portENTER_CRITICAL(&s_lock);
    if (s_session != NULL)
    {
        cancel = s_session->csi_worker_cancel;
    }
    portEXIT_CRITICAL(&s_lock);
    return cancel;
}

/* One try: listen, pick, start. Returns 0 when the reading started, 1 when nothing was heard,
   2 when the radio wouldn't start. */
static int spook_csi_try_(bool active_scan, int8_t *rssi_out, uint8_t *channel_out)
{
    if (spook_csi_cancel_requested_())
    {
        return 3;
    }
    wifi_scan_config_t config = {.show_hidden = true, .scan_type = WIFI_SCAN_TYPE_PASSIVE, .scan_time.passive = 120U};
    if (active_scan)
    {
        /* ask the Wi-Fi around to answer: it finds quiet ones a plain listen can miss */
        config.scan_type = WIFI_SCAN_TYPE_ACTIVE;
        config.scan_time.active.min = s_csi_recheck ? 30U : 60U;
        config.scan_time.active.max = s_csi_recheck ? 90U : 150U;
    }
    if (poom_wifi_scanner_scan_configured(&config) != ESP_OK)
    {
        s_csi_fail_kb = (int)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024U);
        (void)poom_wifi_ctrl_deinit();
        return 2;
    }
    const poom_wifi_scanner_ap_records_t *found = poom_wifi_scanner_get_ap_records();
    if (spook_csi_cancel_requested_())
    {
        (void)esp_wifi_scan_stop();
        (void)poom_wifi_scanner_clear_ap_records();
        (void)poom_wifi_ctrl_deinit();
        return 3;
    }
    /* RuView uses the neighbours' Wi-Fi as "illuminators". Rank them strongest first and take
       the one we're on (if the first one gives a weak picture, the next is tried). */
    int best = -1;
    int usable = 0;
    for (int i = 0; (found != NULL) && (i < (int)found->count); ++i)
    {
        if (poom_wifi_ctrl_channel_is_valid(found->records[i].primary) && (found->records[i].rssi > -88))
        {
            usable++;
        }
    }
    const int want = (usable > 0) ? (s_csi_pick % ((usable < 3) ? usable : 3)) : 0;
    for (int rank = 0; (rank <= want) && (found != NULL); ++rank)
    {
        int pick = -1;
        for (int i = 0; i < (int)found->count; ++i)
        {
            const wifi_ap_record_t *r = &found->records[i];
            if (!poom_wifi_ctrl_channel_is_valid(r->primary))
            {
                continue;
            }
            /* stronger than the one picked so far, but weaker than the previous rank */
            if ((best >= 0) && ((r->rssi > found->records[best].rssi) ||
                                ((r->rssi == found->records[best].rssi) && (i <= best))))
            {
                continue;
            }
            if ((pick < 0) || (spook_ap_score_(r) > spook_ap_score_(&found->records[pick])))
            {
                pick = i;
            }
        }
        if (pick < 0)
        {
            break;
        }
        best = pick;
    }
    if (best < 0)
    {
        (void)poom_wifi_scanner_clear_ap_records();
        (void)poom_wifi_ctrl_deinit();
        return 1;
    }
    const wifi_ap_record_t ap = found->records[best];
    if (spook_csi_cancel_requested_())
    {
        (void)poom_wifi_scanner_clear_ap_records();
        (void)poom_wifi_ctrl_deinit();
        return 3;
    }
    if (poom_wifi_csi_start(&s_csi, ap.bssid, ap.primary) != ESP_OK)
    {
        s_csi_fail_kb = (int)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024U);
        (void)poom_wifi_csi_stop(&s_csi);
        (void)poom_wifi_scanner_clear_ap_records();
        (void)poom_wifi_ctrl_deinit();
        return 2;
    }
    *rssi_out = ap.rssi;
    *channel_out = ap.primary;
    (void)memcpy(s_csi_bssid, ap.bssid, sizeof(s_csi_bssid));
    s_csi_channel = ap.primary;
    s_csi_rssi = ap.rssi;
    s_csi_phone = spook_ap_phone_(&ap);
    s_csi_have = true;
    return 0;
}

/* Finds the strongest Wi-Fi source and starts the disturbance detector on it. Blocks for a
   few seconds while it listens. If nothing is heard it asks once more; if the radio won't
   start it tries three times in all. Returns false when there is no Wi-Fi to watch. */
static bool spook_csi_begin_(int8_t *rssi_out, uint8_t *channel_out)
{
    if (spook_csi_cancel_requested_())
    {
        return false;
    }
    spook_radio_stop_();
    /* a reading left over from before (its stop failed) would block a new one */
    for (int tries = 0; (s_csi != NULL) && (tries < 10); ++tries)
    {
        if (spook_csi_cancel_requested_())
        {
            (void)poom_wifi_csi_stop(&s_csi);
            return false;
        }
        if (poom_wifi_csi_stop(&s_csi) != ESP_OK)
        {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
    (void)poom_wifi_ctrl_deinit();
    vTaskDelay(pdMS_TO_TICKS(250));   /* let the radio and its memory settle after the round */
    if (s_csi_have && !s_csi_recheck && (poom_wifi_ctrl_init_sta() == ESP_OK))
    {
        if (poom_wifi_csi_start(&s_csi, s_csi_bssid, s_csi_channel) == ESP_OK)
        {
            *rssi_out = s_csi_rssi;
            *channel_out = s_csi_channel;
            s_radio = RADIO_CSI;
            s_csi_fail = 0;
            return true;
        }
        (void)poom_wifi_csi_stop(&s_csi);
        (void)poom_wifi_scanner_clear_ap_records();
        (void)poom_wifi_ctrl_deinit();
        s_csi_have = false;
    }
    int heard_none = 0;
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        if (spook_csi_cancel_requested_())
        {
            return false;
        }
        s_csi_fail = spook_csi_try_(attempt > 0, rssi_out, channel_out);
        if (s_csi_fail == 3)
        {
            return false;
        }
        if (s_csi_fail == 0)
        {
            s_radio = RADIO_CSI;
            return true;
        }
        if ((s_csi_fail == 1) && (++heard_none >= 2))
        {
            break;   /* two listens heard nothing: there's no Wi-Fi here (a graveyard, a field) */
        }
        vTaskDelay(pdMS_TO_TICKS(400));
    }
    return false;
}

/* The Wi-Fi scan is synchronous inside the scanner library. Keep it out of
 * the UI task so the display and button processing continue while it runs. */
static void spook_csi_worker_(void *arg)
{
    spook_session_t *const session = (spook_session_t *)arg;
    int8_t rssi = -127;
    uint8_t channel = 0U;
    SPOOK_PRINT(SPOOK_TAG, "CSI worker begin");
    const bool ok = spook_csi_begin_(&rssi, &channel);
    const bool cancelled = spook_csi_cancel_requested_();

    portENTER_CRITICAL(&s_lock);
    if (s_session == session)
    {
        session->csi_worker_rssi = rssi;
        session->csi_worker_channel = channel;
        session->csi_worker_result = cancelled ? 3 : (ok ? 1 : 2);
        session->csi_worker_done = true;
    }
    portEXIT_CRITICAL(&s_lock);
    SPOOK_PRINT(SPOOK_TAG, "CSI worker end ok=%d cancelled=%d result=%d rssi=%d ch=%u", ok, cancelled,
             cancelled ? 3 : (ok ? 1 : 2), (int)rssi, (unsigned)channel);
    vTaskDelete(NULL);
}

static bool spook_csi_worker_start_(void)
{
    SPOOK_PRINT(SPOOK_TAG, "CSI worker start request");
    portENTER_CRITICAL(&s_lock);
    s_session->csi_worker_done = false;
    s_session->csi_worker_cancel = false;
    s_session->csi_worker_result = 0;
    s_session->csi_worker_rssi = -127;
    s_session->csi_worker_channel = 0U;
    portEXIT_CRITICAL(&s_lock);
    BaseType_t created = pdFAIL;
#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM && CONFIG_SPIRAM
    created = xTaskCreateWithCaps(spook_csi_worker_, "polter_csi", 4096U, s_session, SPOOK_PRIO,
                                  &s_session->csi_worker, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
    if (created != pdPASS)
    {
        created = xTaskCreate(spook_csi_worker_, "polter_csi", 4096U, s_session, SPOOK_PRIO, &s_session->csi_worker);
    }
    if (created != pdPASS)
    {
        portENTER_CRITICAL(&s_lock);
        s_session->csi_worker_done = true;
        s_session->csi_worker_result = 2;
        portEXIT_CRITICAL(&s_lock);
        SPOOK_PRINT(SPOOK_TAG, "ERROR: CSI worker task create failed");
        return false;
    }
    SPOOK_PRINT(SPOOK_TAG, "CSI worker task created");
    return true;
}

static void spook_csi_worker_cancel_wait_(void)
{
    if (s_session == NULL)
    {
        return;
    }
    const int64_t started_us = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    if (s_session->csi_worker == NULL)
    {
        portEXIT_CRITICAL(&s_lock);
        return;
    }
    SPOOK_PRINT(SPOOK_TAG, "CSI worker cancel requested");
    s_session->csi_worker_cancel = true;
    portEXIT_CRITICAL(&s_lock);
    (void)esp_wifi_scan_stop();
    for (int tries = 0; tries < 500; ++tries)
    {
        portENTER_CRITICAL(&s_lock);
        const bool done = s_session->csi_worker_done;
        portEXIT_CRITICAL(&s_lock);
        if (done)
        {
            s_session->csi_worker = NULL;
            SPOOK_PRINT(SPOOK_TAG, "CSI worker stopped after %lldms",
                     (long long)((esp_timer_get_time() - started_us) / 1000LL));
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    SPOOK_PRINT(SPOOK_TAG, "WARN: CSI worker did not stop within timeout elapsed=%lldms",
             (long long)((esp_timer_get_time() - started_us) / 1000LL));
}

static bool spook_csi_worker_take_(int *result, int8_t *rssi, uint8_t *channel)
{
    bool ready = false;
    portENTER_CRITICAL(&s_lock);
    if ((s_session != NULL) && s_session->csi_worker_done)
    {
        *result = s_session->csi_worker_result;
        *rssi = s_session->csi_worker_rssi;
        *channel = s_session->csi_worker_channel;
        s_session->csi_worker = NULL;
        ready = true;
    }
    portEXIT_CRITICAL(&s_lock);
    return ready;
}

/* ======================================================================== */
/* More screens: room sweep, signals, disturbance                           */
/* ======================================================================== */

static int spook_count_known_(void)
{
    int n = 0;
    portENTER_CRITICAL(&s_lock);
    for (int i = 0; i < SPOOK_MAX_DEV; ++i)
    {
        if (s_dev[i].used && s_dev[i].known && !s_dev[i].everyday)
        {
            n++;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return n;
}

/* phones, watches and other personal gear heard in the last 20 s (all ignored) */
static int spook_count_everyday_(int64_t now)
{
    int n = 0;
    portENTER_CRITICAL(&s_lock);
    for (int i = 0; i < SPOOK_MAX_DEV; ++i)
    {
        if (s_dev[i].used && s_dev[i].everyday && ((now - s_dev[i].last_us) < SPOOK_STALE_US))
        {
            n++;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return n;
}

static void spook_text_c_(int16_t y, const char *t)
{
    spook_text_((int16_t)((ARDUBOY_WIDTH - (int16_t)(strlen(t) * 6 - 1)) / 2), y, t);
}

/* CALIBRATING: learn everything already in the room so only new signals and movement count.
   While it sweeps, a radio wave ripples out from a little antenna and the bar crawls. */
/* CALIBRATED: Poom is happy, the room is learned, pick POOM up and go */
static void spook_draw_cal_done_(const char *tool)
{
    spook_ghost_(13, 16, GHOST_HAPPY, s_frame);
    poom_arduboy_set_text_size(2);
    poom_arduboy_set_cursor(34, 14);
    (void)poom_arduboy_print("ALL SET");
    poom_arduboy_set_text_size(1);
    spook_text_(34, 32, "ALL LEARNED.");
    spook_text_(34, 41, "PICK POOM UP.");
    if (tool != NULL)
    {
        char buf[24];
        (void)snprintf(buf, sizeof(buf), "A: %s", tool);
        spook_htext_(34, 50, buf, WHITE);
    }
}

/* an original little "all set" tune: a ghostly swoop up, then two bright chimes */
static void spook_cal_done_sound_(void)
{
    for (uint32_t f = 330U; f <= 690U; f += 40U)
    {
        spook_tone_(f, 22U);
        vTaskDelay(pdMS_TO_TICKS(24));
    }
    vTaskDelay(pdMS_TO_TICKS(60));
    spook_tone_(1319U, 70U);
    vTaskDelay(pdMS_TO_TICKS(110));
    spook_tone_(1760U, 160U);
}

static void spook_draw_sweep_(int state, int pct, const char *listening, int bt, float wifi, float zb, int secs_left, int total_s,
                              bool quick)
{
#define result_frame (s_session->sweep_result_frame)
#define shown (s_session->sweep_shown)
    char buf[24];
    if (state != 2)
    {
        shown = 0;   /* the next result replays its reveal */
    }
    if ((state == 0) && quick)
    {
        /* a tool that needs the room learned first: what to do, then A starts it */
        spook_text_c_(13, "FIRST IT LEARNS THE");
        spook_text_c_(22, "PLACE FOR 1 MINUTE.");
        spook_text_c_(31, "PRESS A, PUT POOM");
        spook_text_c_(40, "DOWN AND WALK AWAY.");
    }
    else if (state == 0)
    {
        spook_text_c_(13, "TURN OFF THE BREAKER");
        spook_text_c_(22, "CLEAR ELECTRONICS");
        spook_text_c_(31, "OUT OF THE AREA,");
        spook_text_c_(40, "THEN PRESS A: 3 MIN");
    }
    else if (state == 1)
    {
        /* Poom listens, eyes sliding side to side, with sound ripples coming in to it */
        spook_ghost_(13, 15, GHOST_LISTEN, s_frame);
        for (int k = 0; k < 3; ++k)
        {
            const int r = 8 - (int)((s_frame + (uint32_t)k * 3U) % 8U);   /* ripples come in toward Poom */
            for (int a = -40; a <= 40; a += 10)
            {
                const float t = (float)a * (float)M_PI / 180.0f;
                const int16_t px = (int16_t)(14 + cosf(t) * (float)(r + 6)), py = (int16_t)(24 + sinf(t) * (float)(r + 6));
                if ((px > 23) && (px < 33) && spook_dither_(px, py, 1 + r / 4))
                {
                    poom_arduboy_draw_pixel(px, py, WHITE);
                }
            }
        }
        spook_text_(36, 12, "LISTENING");
        (void)snprintf(buf, sizeof(buf), "%d:%02d", secs_left / 60, secs_left % 60);
        poom_arduboy_set_text_size(2);
        poom_arduboy_set_cursor(36, 22);
        (void)poom_arduboy_print(buf);
        poom_arduboy_set_text_size(1);
        spook_text_(98, 27, listening);
        spook_busy_bar_(10, 38, 108, 7, (float)pct / 100.0f);
        spook_text_c_(47, (secs_left > total_s - 10) ? "PUT DOWN, WALK AWAY" : ((secs_left <= 10) ? "ALMOST DONE" : "STAY AWAY FROM POOM"));
    }
    else
    {
        if (shown == 0)
        {
            result_frame = s_frame;
            shown = 1;
        }
        const uint32_t age = s_frame - result_frame;
        const bool clean = (bt == 0) && (wifi < 1.0f) && (zb < 1.0f);
        /* the three results print one after another */
        if (age > 0U)
        {
            (void)snprintf(buf, sizeof(buf), "BLUETOOTH %d", bt);
            spook_text_(8, 12, buf);
        }
        if (age > 4U)
        {
            (void)snprintf(buf, sizeof(buf), "WI-FI   %4.0f/S", (double)wifi);
            spook_text_(8, 21, buf);
        }
        if (age > 8U)
        {
            (void)snprintf(buf, sizeof(buf), "ZIGBEE  %4.0f/S", (double)zb);
            spook_text_(8, 30, buf);
        }
        if (age > 14U)
        {
            const char *verdict = clean ? "AREA IS CLEAN" : "STILL TRANSMITTING";
            const int16_t w = (int16_t)(strlen(verdict) * 6 - 1);
            /* the verdict stamps down: its box shrinks onto the words */
            const int16_t grow = (age < 18U) ? (int16_t)((18U - age) * 2U) : 0;
            spook_text_c_(42, verdict);
            poom_arduboy_fill_rect((int16_t)((ARDUBOY_WIDTH - w) / 2 - 2), 41, (int16_t)(w + 4), 9, INVERT);
            if (grow > 0)
            {
                poom_arduboy_draw_rect((int16_t)((ARDUBOY_WIDTH - w) / 2 - 2 - grow), (int16_t)(41 - grow / 2),
                                       (int16_t)(w + 4 + grow * 2), (int16_t)(9 + grow), WHITE);
            }
        }
    }
}

#undef result_frame
#undef shown

/* a bar 0..1 drawn at y with a label on the left and a value on the right. The bar glides to
   its value and a peak marker holds the highest point, then drifts back down. */
static void spook_bar_(int16_t y, const char *label, float frac, const char *value, bool live)
{
#define shown (s_session->signals_shown)
#define peak (s_session->signals_peak)
    const int slot = (y < 20) ? 0 : ((y < 30) ? 1 : 2);
    frac = (frac < 0.0f) ? 0.0f : ((frac > 1.0f) ? 1.0f : frac);
    shown[slot] = spook_ease_(shown[slot], frac, 0.25f);
    peak[slot] = (shown[slot] > peak[slot]) ? shown[slot] : (peak[slot] - 0.004f);
    spook_text_(3, y, label);
    poom_arduboy_draw_rect(36, y, 54, 7, WHITE);
    poom_arduboy_fill_rect(38, (int16_t)(y + 2), (int16_t)(50.0f * shown[slot]), 3, WHITE);
    if (peak[slot] > 0.02f)
    {
        poom_arduboy_draw_fast_vline((int16_t)(38 + 50.0f * peak[slot]), (int16_t)(y + 1), 5, WHITE);
    }
    spook_text_(94, y, value);
    if (live)
    {
        /* the arrow on the radio that's listening now nudges back and forth */
        const int16_t nx = (int16_t)(((s_frame / 3U) % 2U) ? 1 : 0);
        poom_arduboy_fill_triangle((int16_t)(33 + nx), (int16_t)(y + 3), (int16_t)(30 + nx), y, (int16_t)(30 + nx), (int16_t)(y + 6), WHITE);
    }
}

#undef shown
#undef peak

/* SIGNALS: every radio the POOM can hear, and which one is listening right now */
static void spook_draw_signals_(int bt, float wifi_rate, float zb_rate, int wifi_rssi, spook_radio_t live, bool baseline)
{
    char buf[12];
    (void)snprintf(buf, sizeof(buf), "%d", bt);
    spook_bar_(13, "BT", (float)bt / 12.0f, buf, live == RADIO_BLE);
    (void)snprintf(buf, sizeof(buf), "%.0f/S", (double)wifi_rate);
    spook_bar_(24, "WIFI", log10f(1.0f + wifi_rate) / 3.0f, buf, live == RADIO_WIFI);
    (void)snprintf(buf, sizeof(buf), "%.0f/S", (double)zb_rate);
    spook_bar_(35, "ZIG", log10f(1.0f + zb_rate) / 2.0f, buf, live == RADIO_ZB);
    if (baseline)
    {
        /* after calibrating, the bars only show what's new; wifi_rssi carries the ignored count */
        (void)snprintf(buf, sizeof(buf), "%d", wifi_rssi);
        spook_text_(3, 46, "IGNORED DEVICES");
        spook_text_((int16_t)(125 - (int16_t)strlen(buf) * 6), 46, buf);
    }
    else if (wifi_rssi > -127)
    {
        (void)snprintf(buf, sizeof(buf), "%ddBm", wifi_rssi);
        spook_text_(3, 46, "LOUDEST WIFI");
        spook_text_(84, 46, buf);
    }
}

/* WI-FI FIELD: how much the Wi-Fi field in the room is being bent by something moving.
   The graph has a live dot at "now"; a disturbance shakes the banner. */
static void spook_draw_disturb_(int state, const poom_csi_status_t *st, int8_t ap_rssi, uint8_t ap_ch, const spook_sense_t *sense)
{
    char buf[24];
    if ((state == 0) || (state == 3))
    {
        spook_text_c_(22, "LOOKING FOR A");
        spook_text_c_(31, "WI-FI SIGNAL...");
        spook_busy_bar_(14, 42, 100, 7, 1.0f);
        return;
    }
    if (state == 2)
    {
        if (s_csi_fail == 2)
        {
            /* the radio itself wouldn't start: say so, with the real free memory */
            spook_text_c_(12, "WI-FI WOULDN'T START");
            spook_text_c_(22, "NOT ENOUGH FREE");
            (void)snprintf(buf, sizeof(buf), "MEMORY (%dK FREE).", s_csi_fail_kb);
            spook_text_c_(31, buf);
            spook_text_c_(40, "A TRIES AGAIN.");
        }
        else
        {
            spook_text_c_(12, "NO WI-FI HERE");
            spook_text_c_(22, "THIS ONE NEEDS WI-FI");
            spook_text_c_(31, "NEARBY. THE OTHER");
            spook_text_c_(40, "TOOLS DON'T NEED IT.");
        }
        return;
    }
    /* which Wi-Fi it's reading, small, in the corner of the graph */
    (void)snprintf(buf, sizeof(buf), "WIFI CH%u", (unsigned)ap_ch);
    (void)ap_rssi;
    if (!st->calibrated)
    {
        spook_text_(3, 12, buf);
    }
    if (!st->calibrated)
    {
        (void)snprintf(buf, sizeof(buf), "%u%%", (unsigned)st->calibration);
        spook_text_(104, 12, buf);
        spook_text_c_(25, "CALIBRATING");
        spook_text_c_(35, "KEEP STILL");
        spook_busy_bar_(10, 44, 108, 7, (float)st->calibration / 100.0f);
        return;
    }
    char chb[12];
    (void)snprintf(chb, sizeof(chb), "%s", buf);
    (void)snprintf(buf, sizeof(buf), "PRESENCE %d%%", (int)(sense->presence * 100.0f + 0.5f));
    spook_text_c_(12, buf);
    const char *mood = (st->state == POOM_CSI_INSUFFICIENT) ? "WEAK SIGNAL" : spook_act_name_(sense->act);
    const int16_t w = (int16_t)(strlen(mood) * 6 - 1);
    int16_t x0 = (int16_t)((ARDUBOY_WIDTH - w) / 2);
    const bool big = (st->state != POOM_CSI_INSUFFICIENT) && (sense->act >= ACT_SHIFT);
    if (sense->act == ACT_WALK)
    {
        x0 = (int16_t)(x0 + (int16_t)((s_frame % 3U) - 1U));   /* the banner shakes */
    }
    spook_text_(x0, 21, mood);
    if (big)
    {
        poom_arduboy_fill_rect((int16_t)(x0 - 2), 20, (int16_t)(w + 4), 9, INVERT);
    }
    /* the last 60 readings as a line graph, with a pulsing dot on the newest */
    poom_arduboy_draw_rect(2, 31, 124, 25, WHITE);
    for (int16_t gy = 36; gy < 55; gy = (int16_t)(gy + 5))
    {
        for (int16_t gx = 6; gx < 124; gx = (int16_t)(gx + 8))
        {
            poom_arduboy_draw_pixel(gx, gy, WHITE);
        }
    }
    for (int16_t gx = 4; gx < 124; gx = (int16_t)(gx + 3))
    {
        poom_arduboy_draw_pixel(gx, (int16_t)(54 - SPOOK_CSI_MOTION * 21 / 100), WHITE);   /* the moving line */
    }
    int prev_x = -1, prev_y = 0;
    for (int i = 4; i < 64; ++i)
    {
        if (st->history[i] == 255U)
        {
            prev_x = -1;
            continue;
        }
        const int x = 4 + (i - 4) * 2;
        const int y = 54 - (int)st->history[i] * 21 / 100;
        if (prev_x >= 0)
        {
            poom_arduboy_draw_line((int16_t)prev_x, (int16_t)prev_y, (int16_t)x, (int16_t)y, WHITE);
        }
        prev_x = x;
        prev_y = y;
    }
    if (prev_x >= 0)
    {
        const uint8_t rr = (uint8_t)(1U + ((s_frame / 3U) % 3U));
        poom_arduboy_draw_circle((int16_t)prev_x, (int16_t)prev_y, rr, WHITE);
    }
    poom_arduboy_fill_rect(3, 32, (int16_t)(poom_arduboy_tiny_text_width(chb) + 3), 7, BLACK);
    poom_arduboy_draw_tiny_text(4, 33, chb, WHITE);
}

/* ======================================================================== */
/* Calibrating out what doesn't matter: a learned level for every channel    */
/* ======================================================================== */

#define s_wifi_ch (&s_session->wifi_ch)

/* ---- Letters, spread evenly ----
   Wi-Fi crowds onto a few channels, so "letter = place on the dial" would spell mostly A, D and
   G. Instead every burst is placed by how usual it is for this room: its channel, its size (how
   many packets above normal) and the loudest signal heard on that channel so far are looked up
   among all the bursts heard so far (seeded from calibration), giving a position from 0 (the
   most usual kind) to 1 around a ring of A to Z, and that is the burst's letter. Ordinary
   traffic then gives every letter about equally often. */
#define s_sb_hist (s_session->sb_hist_ptr)
#define s_sb_hist_total (s_session->sb_hist_total)

static void spook_sb_hist_free_(void)
{
    s_sb_hist = NULL;
    s_sb_hist_total = 0.0f;
}

/* A burst's size, 1..16, from the packets that came on top of the channel's normal: each
   doubling is 4 steps (1 packet = 1, 2 = 5, 4 = 9, 8 = 13, 16 or more = 16). 0 = no burst.
   (The radio's signal strength is only the loudest it has heard on a channel so far, not this
   burst's, so the size of each burst is what's measured burst by burst.) */
static int spook_sb_burst_lvl_(uint32_t got)
{
    if (got == 0U)
    {
        return 0;
    }
    const int l = 1 + (int)(4.0f * log2f((float)got));
    return (l > 16) ? 16 : l;
}

/* the loudest signal heard on a channel so far, in 4 steps (below -90, -90..-76, -75..-61, -60 up) */
static int spook_sb_loud_(int8_t rssi_max)
{
    return (rssi_max < -90) ? 0 : ((rssi_max < -75) ? 1 : ((rssi_max < -60) ? 2 : 3));
}

static int spook_sb_bin_(int idx, int lvl, int loud)
{
    const int lv = (lvl < 0) ? 0 : ((lvl > 16) ? 16 : lvl);
    const int ld = (loud < 0) ? 0 : ((loud > 3) ? 3 : loud);
    return idx * SPOOK_SB_LVLS + lv * 4 + ld;
}

/* where this burst falls among all the bursts heard so far, 0..1; then it joins them */
static float spook_sb_place_(int idx, int lvl, int loud, int cnt)
{
    const int nb = cnt * SPOOK_SB_LVLS;
    if (s_sb_hist == NULL)
    {
        return -1.0f;   /* no room for the table: no letters this time */
    }
    if (s_sb_hist_total <= 0.0f)
    {
        /* first use: a light seed from what calibration heard on each channel (worth about
           eight bursts in all), so the room's own bursts take over within the first few passes */
        float sum = 0.0f;
        for (int c = 0; c < cnt; ++c)
        {
            sum += (s_baseline_set ? s_wifi_ch->base[c] : 0.0f) + 0.2f;
        }
        for (int c = 0; c < cnt; ++c)
        {
            const float w = ((s_baseline_set ? s_wifi_ch->base[c] : 0.0f) + 0.2f) * 8.0f / sum;
            for (int l = 0; l < SPOOK_SB_LVLS; ++l)
            {
                s_sb_hist[c * SPOOK_SB_LVLS + l] = w / (float)SPOOK_SB_LVLS;
                s_sb_hist_total += w / (float)SPOOK_SB_LVLS;
            }
        }
    }
    const int b = spook_sb_bin_(idx, lvl, loud);
    float below = 0.0f;
    for (int k = 0; (k < b) && (k < nb); ++k)
    {
        below += s_sb_hist[k];
    }
    const float at = (b < nb) ? s_sb_hist[b] : 0.0f;
    /* inside its own stretch, the n-th burst of the same kind steps along by the golden ratio,
       so repeats of one kind of burst still cover their whole stretch evenly */
    const float step = at * 0.618034f;
    const float within = step - floorf(step);
    const float u = (s_sb_hist_total > 0.0f) ? (below + at * within) / s_sb_hist_total : 0.0f;
    if (b < nb)
    {
        s_sb_hist[b] += 1.0f;
        s_sb_hist_total += 1.0f;
    }
    if (s_sb_hist_total > 4000.0f)
    {
        for (int k = 0; k < nb; ++k)
        {
            s_sb_hist[k] *= 0.5f;
        }
        s_sb_hist_total *= 0.5f;
    }
    return u;
}

/* The letters on their way to a word, and the two ways bursts become letters. */
static void spook_sb_dec_reset_(spook_sb_dec_t *d)
{
    (void)memset(d, 0, sizeof(*d));
}

static void spook_sb_dec_add_(spook_sb_dec_t *d, char c, int mode)
{
    if ((c != '\0') && (d->nlet < 9))
    {
        d->let[d->nlet++] = c;
        d->let[d->nlet] = '\0';
        spook_sb_lp_add_(mode, c);
    }
    if (d->nlet >= 9)
    {
        d->finish = true;
    }
}

/* Every sweep step: a break-through is a letter the moment it comes, at the same moment as its
   voice. Where it falls on the A-Z ring (by its frequency, its size and how loud that channel
   gets) is the letter. A whole pass of the dial with nothing ends the word.
   lvl <= 0 = no burst on this step. */
static void spook_sb_dial_feed_(spook_sb_dec_t *d, int idx, int lvl, int loud, int cnt)
{
    if (lvl > 0)
    {
        const float u = spook_sb_place_(idx, lvl, loud, cnt);
        if (u < 0.0f)
        {
            d->pass_steps = 0;
            return;
        }
        int k = (int)(u * 26.0f);
        k = (k < 0) ? 0 : ((k > 25) ? 25 : k);
        spook_sb_dec_add_(d, (char)('A' + k), 0);
        d->pass_steps = 0;
        return;
    }
    if ((++d->pass_steps >= cnt) && (d->nlet > 0))
    {
        d->finish = true;
        d->pass_steps = 0;
    }
}

#define s_zb_ch (&s_session->zb_ch)

/* Reads every channel's packet counter, works out packets per second since the last poll,
   and returns how far the channels are above their learned level ("unexplained"). */
static float spook_channels_poll_(spook_chans_t *c, bool first, float dt, bool learning, bool learned, int *rssi_max)
{
#define wst (s_session->wifi_stats)
#define zst (s_session->zb_stats)
    const uint32_t *counts = NULL;
    int n = 0;
    *rssi_max = -127;
    if ((s_radio == RADIO_WIFI) && poom_scanner_core_get_wifi_stats(&wst))
    {
        counts = wst.packet_count;
        n = (wst.channel_count < POOM_SCANNER_CORE_WIFI_CH_COUNT) ? (int)wst.channel_count : SPOOK_CH_MAX;
        for (int i = 0; i < n; ++i)
        {
            if ((wst.packet_count[i] > 0U) && (wst.rssi_max_dbm[i] > *rssi_max))
            {
                *rssi_max = wst.rssi_max_dbm[i];
            }
        }
    }
    else if ((s_radio == RADIO_ZB) && poom_scanner_core_get_ieee802154_stats(&zst))
    {
        counts = zst.packet_count;
        n = ((int)POOM_SCANNER_CORE_IEEE802154_CH_COUNT < SPOOK_CH_MAX) ? (int)POOM_SCANNER_CORE_IEEE802154_CH_COUNT : SPOOK_CH_MAX;
    }
    if (counts == NULL)
    {
        return 0.0f;
    }
    c->count = n;
    float excess = 0.0f;
    for (int i = 0; i < n; ++i)
    {
        const uint32_t now_count = counts[i];
        const float r = (first || (now_count < c->prev[i]) || (dt <= 0.0f)) ? 0.0f : (float)(now_count - c->prev[i]) / dt;
        c->prev[i] = now_count;
        c->rate[i] = c->rate[i] * 0.5f + r * 0.5f;
        if (learning)
        {
            /* learning the room: the busiest each channel gets more than once (its second
               busiest half second), so one burst can't make it look busier than it is */
            const float rq = r * 2.0f + 0.5f;
            const uint16_t q = (rq >= 65535.0f) ? 65535U : (uint16_t)rq;
            uint16_t *t = c->top[i];
            if (q > t[0])
            {
                t[1] = t[0];
                t[0] = q;
            }
            else if (q > t[1])
            {
                t[1] = q;
            }
            c->base[i] = (float)t[1] * 0.5f;
        }
        else if (learned)
        {
            const float line = c->base[i] * 1.5f + 1.0f;
            if (r > line)
            {
                excess += r - line;
            }
            /* a steady source slowly becomes part of the room; a burst does not */
            if (r < (c->base[i] * 3.0f + 2.0f))
            {
                c->base[i] = c->base[i] * 0.995f + r * 0.005f;
            }
        }
    }
    return excess;
}

#undef wst
#undef zst

static float spook_channels_total_(const spook_chans_t *c)
{
    float t = 0.0f;
    for (int i = 0; i < c->count; ++i)
    {
        t += c->rate[i];
    }
    return t;
}

/* ======================================================================== */
/* Breathing: a slow, regular rhythm in the Wi-Fi field                     */
/* ======================================================================== */

/* The idea comes from RuView (github.com/ruvnet/RuView): a person breathing moves the Wi-Fi
   field 6-30 times a minute. We keep 20 s of the CSI amplitude feature (20 readings a second)
   and look for one strong, steady rhythm in that band with a Goertzel filter per rate. */
#define SPOOK_BREATH_FS (20.0f)
#define s_breath (s_session->breath)
#define s_breath_head (s_session->breath_head)
#define s_breath_count (s_session->breath_count)

static void spook_breath_push_(float v)
{
    s_breath[s_breath_head] = (v <= 0.0f) ? 0U : ((v >= 255.0f) ? 255U : (uint8_t)(v + 0.5f));
    s_breath_head = (s_breath_head + 1) % SPOOK_BREATH_N;
    if (s_breath_count < SPOOK_BREATH_N)
    {
        s_breath_count++;
    }
}

static void spook_breath_reset_(void)
{
    s_breath_head = 0;
    s_breath_count = 0;
}

/* Returns the breaths per minute of the strongest rhythm, or 0 when there isn't a clear one. */
static int spook_breath_bpm_(void)
{
    if (s_breath_count < SPOOK_BREATH_N)
    {
        return 0;
    }
    float mean = 0.0f;
    for (int i = 0; i < SPOOK_BREATH_N; ++i)
    {
        mean += (float)s_breath[i];
    }
    mean /= (float)SPOOK_BREATH_N;
    /* remove the average and the slow drift (a straight line through the window) */
    float sxy = 0.0f, sxx = 0.0f;
    for (int i = 0; i < SPOOK_BREATH_N; ++i)
    {
        const float t = (float)i - (float)(SPOOK_BREATH_N - 1) / 2.0f;
        sxy += t * ((float)s_breath[(s_breath_head + i) % SPOOK_BREATH_N] - mean);
        sxx += t * t;
    }
    const float slope = (sxx > 0.0f) ? sxy / sxx : 0.0f;
    /* each detrended reading is worked out again as it's needed, so no copy is kept */
#define SPOOK_BREATH_X(i) ((float)s_breath[(s_breath_head + (i)) % SPOOK_BREATH_N] - mean - \
                           slope * ((float)(i) - (float)(SPOOK_BREATH_N - 1) / 2.0f))
    float energy = 0.0f;
    for (int i = 0; i < SPOOK_BREATH_N; ++i)
    {
        const float xi = SPOOK_BREATH_X(i);
        energy += xi * xi;
    }
    if (energy < (float)SPOOK_BREATH_N * 0.25f)
    {
        return 0;   /* the field is flat: nothing to find */
    }
    float best = 0.0f;
    int best_bpm = 0;
    for (int bpm = 6; bpm <= 30; ++bpm)
    {
        const float w = 2.0f * (float)M_PI * ((float)bpm / 60.0f) / SPOOK_BREATH_FS;
        const float coeff = 2.0f * cosf(w);
        float s1 = 0.0f, s2 = 0.0f;
        for (int i = 0; i < SPOOK_BREATH_N; ++i)
        {
            const float s0 = SPOOK_BREATH_X(i) + coeff * s1 - s2;
            s2 = s1;
            s1 = s0;
        }
        const float power = s1 * s1 + s2 * s2 - coeff * s1 * s2;
        if (power > best)
        {
            best = power;
            best_bpm = bpm;
        }
    }
    /* how much of all the wobble is that one rhythm (1.0 = a pure tone) */
    const float share = 2.0f * best / ((float)SPOOK_BREATH_N * energy);
    return (share > 0.35f) ? best_bpm : 0;
#undef SPOOK_BREATH_X
}

/* ======================================================================== */
/* Stakeout + alarm screens and lights                                      */
/* ======================================================================== */

static const char *const s_questions[] = {
    "KNOCK IF YOU'RE HERE", "IS ANYONE WITH US?", "TOUCH THE POOM", "MAKE A SOUND",
    "WHAT IS YOUR NAME?", "SHOW US A SIGN", "COME CLOSER", "ARE YOU ANGRY?",
};
#define SPOOK_QUESTION_COUNT ((int)(sizeof(s_questions) / sizeof(s_questions[0])))

static float spook_clamp01_(float v)
{
    return (v < 0.0f) ? 0.0f : ((v > 1.0f) ? 1.0f : v);
}

static void spook_encounter_score_(spook_score_t *sc)
{
    (void)memset(sc, 0, sizeof(*sc));
    for (int k = 0; k < 5; ++k)
    {
        sc->senses_fired += (s_hunt_counts[k] > 0) ? 1 : 0;
    }
    const int agree2 = s_hunt_counts[5] - s_hunt_agree3;
    /* how big the biggest readings were, each 0..1, then the two strongest averaged */
    float mag[4] = {
        spook_clamp01_((s_hunt_max_temp - 0.5f) / 3.5f),          /* 2 C ~ 0.4, 4 C ~ 1 */
        spook_clamp01_((float)(s_hunt_max_rf_db - 6) / 24.0f),    /* 10 dB ~ 0.2, 30 dB ~ 1 */
        spook_clamp01_((float)s_hunt_counts[4] / 6.0f),           /* knocks */
        spook_clamp01_((float)s_hunt_max_act / 3.0f),             /* calm .. walking */
    };
    for (int i = 0; i < 4; ++i)
    {
        for (int j = i + 1; j < 4; ++j)
        {
            if (mag[j] > mag[i])
            {
                const float t = mag[i];
                mag[i] = mag[j];
                mag[j] = t;
            }
        }
    }
    sc->peak = (int)(35.0f * spook_clamp01_(s_hunt_peak) + 0.5f);
    sc->breadth = (int)(20.0f * (float)sc->senses_fired / 5.0f + 0.5f);
    sc->agree = (int)(15.0f * spook_clamp01_((float)(agree2 + 2 * s_hunt_agree3) / 4.0f) + 0.5f);
    sc->magnitude = (int)(15.0f * (mag[0] + mag[1]) / 2.0f + 0.5f);
    sc->persist = (int)(10.0f * spook_clamp01_((float)s_hunt_hot_ms / 300000.0f) + 0.5f);
    sc->answers = (int)(5.0f * spook_clamp01_((float)s_hunt_answers / 2.0f) + 0.5f);
    sc->total = sc->peak + sc->breadth + sc->agree + sc->magnitude + sc->persist + sc->answers;
    sc->total = (sc->total > 100) ? 100 : sc->total;
}

static const char *spook_verdict_(const spook_score_t *sc)
{
    if ((sc->total >= 50) || (s_hunt_alarms > 0))
    {
        return "PRESENCE DETECTED";
    }
    return (sc->total >= 25) ? "POSSIBLE PRESENCE" : ((sc->total > 0) ? "FAINT ACTIVITY" : "NOTHING DETECTED");
}

/* HUNT REPORT: what happened while you were away */
static void spook_draw_report_(void)
{
    char buf[40];
    spook_score_t sc;
    spook_encounter_score_(&sc);
    const uint32_t ls = s_hunt_len_ms / 1000U;
    const bool detected = (sc.total >= 50) || (s_hunt_alarms > 0);
    /* Poom's reaction follows the score */
    spook_ghost_(116, 12, detected ? GHOST_SPOOKED : ((sc.total > 0) ? GHOST_LISTEN : GHOST_CALM), s_frame);
    spook_text_(3, 11, spook_verdict_(&sc));   /* leaves a gap before Poom's arm */
    /* the strength: a number, a word and a bar */
    (void)snprintf(buf, sizeof(buf), "STRENGTH %d  %s", sc.total, spook_score_word_(sc.total));
    spook_htext_(4, 21, buf, WHITE);
    poom_arduboy_draw_rect(4, 28, 102, 5, WHITE);
    if (sc.total > 0)
    {
        poom_arduboy_fill_rect(5, 29, (int16_t)(sc.total), 3, WHITE);
    }
    /* what it was made of */
    char t[16];
    spook_clock12_(s_hunt_peak_ms, false, t, sizeof(t));
    if (s_hunt_peak > 0.0f)
    {
        (void)snprintf(buf, sizeof(buf), "PEAK %d%% AT %s ALARMS %d", (int)(s_hunt_peak * 100.0f + 0.5f), t, s_hunt_alarms);
    }
    else
    {
        (void)snprintf(buf, sizeof(buf), "PEAK 0%%  ALARMS %d", s_hunt_alarms);
    }
    spook_htext_(4, 36, buf, WHITE);
    (void)snprintf(buf, sizeof(buf), "SENSES %d/5 AGREED %d ANSWERS %d", sc.senses_fired, s_hunt_counts[5], s_hunt_answers);
    spook_htext_(4, 43, buf, WHITE);
    (void)snprintf(buf, sizeof(buf), "WATCHED %lu:%02lu:%02lu", (unsigned long)(ls / 3600U), (unsigned long)((ls / 60U) % 60U),
                   (unsigned long)(ls % 60U));
    spook_htext_(4, 50, buf, WHITE);
    if (s_hunt_no_sd)
    {
        (void)snprintf(buf, sizeof(buf), "NOT SAVED");
        spook_htext_((int16_t)(124 - spook_htext_width_(buf)), 50, buf, WHITE);
    }
    else if (s_hunt_n > 0)
    {
        (void)snprintf(buf, sizeof(buf), "HUNT_%d.TXT", s_hunt_n);
        spook_htext_((int16_t)(124 - spook_htext_width_(buf)), 50, buf, WHITE);
    }
}



/* the graph's header: when the hunt ran, e.g. "GRAPH 9:05PM-11:19PM" */
static const char *spook_graph_title_(void)
{
    char *t = s_session->belief_text;
    char a[16], b[16];
    spook_clock12_(s_hunt_start_ms, false, a, sizeof(a));
    spook_clock12_(s_hunt_start_ms + s_hunt_len_ms, false, b, sizeof(b));
    for (char *p = a, *q = a; ; ++p) { if (*p != ' ') { *q++ = *p; } if (*p == '\0') { break; } }
    for (char *p = b, *q = b; ; ++p) { if (*p != ' ') { *q++ = *p; } if (*p == '\0') { break; } }
    (void)snprintf(t, sizeof(s_session->belief_text), "GRAPH %s-%s", a, b);
    return t;
}

/* HUNT: GRAPH: the whole hunt as six little seismograph traces, with the alarms and your marks
   drawn down through them, and the start and end times underneath */
static void spook_draw_rec_graph_(void)
{
    static const char *const lab[6] = {"PRS", "TMP", "RF", "MOV", "FLD", "KNK"};
    int16_t lw = 0;
    for (int L = 0; L < 6; ++L)
    {
        const int16_t w = spook_htext_width_(lab[L]);
        lw = (w > lw) ? w : lw;
    }
    const int16_t gx0 = (int16_t)(3 + lw + 3), gw = (int16_t)(124 - gx0), top = 11, lh = 7;
    int pk_t = 1, pk_r = 1, pk_k = 1;
    for (int i = 0; i < s_rec_n; ++i)
    {
        pk_t = (abs(s_rec[i].temp) > pk_t) ? abs(s_rec[i].temp) : pk_t;
        pk_r = (s_rec[i].rf > pk_r) ? s_rec[i].rf : pk_r;
        pk_k = (s_rec[i].knock > pk_k) ? s_rec[i].knock : pk_k;
    }
    pk_t = (pk_t < 20) ? 20 : pk_t;   /* at least 2 C full scale */
    {
        /* HUMAN LIKELY: a light diagonal hatch behind the traces */
        const int n = (s_rec_n > 0) ? s_rec_n : 1;
        for (int16_t x = 0; x < gw; ++x)
        {
            bool human = false;
            for (int c = x * n / gw; (c < ((x + 1) * n / gw > x * n / gw ? (x + 1) * n / gw : x * n / gw + 1)) && (c < s_rec_n); ++c)
            {
                human = human || ((s_rec[c].flags & REC_HUMAN) != 0U);
            }
            for (int16_t y = (int16_t)(top + 1); human && (y < top + 6 * lh - 1); ++y)
            {
                if (((gx0 + x + y) % 4) == 0)
                {
                    poom_arduboy_draw_pixel((int16_t)(gx0 + x), y, WHITE);
                }
            }
        }
    }
    pk_r = (pk_r < 20) ? 20 : pk_r;
    pk_k = (pk_k < 3) ? 3 : pk_k;
    for (int L = 0; L < 6; ++L)
    {
        const int16_t cy = (int16_t)(top + L * lh + 3);
        spook_htext_(3, (int16_t)(cy - 2), lab[L], WHITE);
        for (int16_t x = 0; x < gw; ++x)
        {
            const int n = (s_rec_n > 0) ? s_rec_n : 1;
            const int c0 = x * n / gw;
            int c1 = (x + 1) * n / gw;
            c1 = (c1 <= c0) ? c0 + 1 : c1;
            int v = 0;
            int t = 0;
            for (int c = c0; (c < c1) && (c < s_rec_n); ++c)
            {
                const spook_rec_t *r = &s_rec[c];
                const int val = (L == 0) ? r->pres : ((L == 2) ? r->rf * 100 / pk_r : ((L == 3) ? r->move : ((L == 4) ? r->field :
                                ((L == 5) ? r->knock * 100 / pk_k : 0))));
                v = (val > v) ? val : v;
                t = (abs(r->temp) > abs(t)) ? r->temp : t;
            }
            const int16_t px = (int16_t)(gx0 + x);
            if ((x >= 0) && (s_rec_n > 0) && (x * n / gw < s_rec_n))
            {
                if (L == 1)
                {
                    /* temperature: up warmer, down colder */
                    const int h = t * 2 / pk_t;
                    if (h != 0)
                    {
                        poom_arduboy_draw_fast_vline(px, (int16_t)((h > 0) ? cy - h : cy), (int16_t)(abs(h) + 1), WHITE);
                    }
                    else if ((x % 2) == 0)
                    {
                        poom_arduboy_draw_pixel(px, cy, WHITE);
                    }
                }
                else
                {
                    const int amp = (v * 2 + 50) / 100;   /* up to 2 px each way: a gap stays between traces */
                    if (amp > 0)
                    {
                        poom_arduboy_draw_fast_vline(px, (int16_t)(cy - amp), (int16_t)(amp * 2 + 1), WHITE);
                    }
                    else
                    {
                        poom_arduboy_draw_pixel(px, (int16_t)(cy + (((x / 2) % 2) ? 0 : -1 + (x % 2))), WHITE);   /* a quiet tremble */
                    }
                }
            }
        }
    }
    /* alarms (solid) and your marks (dotted) right down through every trace */
    const float span = (float)((s_rec_n > 0) ? s_rec_n : 1) * (float)s_rec_spc * (float)SPOOK_REC_BASE_MS;
    for (int i = 0; i < s_rec_mark_n; ++i)
    {
        const spook_ev_t *m = &s_rec_marks[i];
        if ((m->type != EV_PRESENCE) && (m->type != EV_MARK))
        {
            continue;
        }
        const uint32_t rel = (m->t_ms > s_hunt_start_ms) ? (m->t_ms - s_hunt_start_ms) : 0U;
        int16_t x = (int16_t)(gx0 + (int16_t)((float)rel / span * (float)gw));
        x = (x > gx0 + gw - 1) ? (int16_t)(gx0 + gw - 1) : x;
        for (int16_t y = (int16_t)(top + 1); y < top + 6 * lh - 1; ++y)   /* clear of the header */
        {
            if ((m->type == EV_PRESENCE) || ((y % 2) == 0))
            {
                poom_arduboy_draw_pixel(x, y, WHITE);
            }
        }
    }
}

static void spook_draw_stakeout_(int state, int countdown, float belief, int64_t watched_us, bool learning,
                                 int learn_left_s, int wifi_state, int cal_pct, int bpm, const char *question)
{
#define last_count (s_session->stakeout_last_count)
#define count_frame (s_session->stakeout_count_frame)
#define shown_belief (s_session->stakeout_shown_belief)
    char buf[24];
    if (state == 0)
    {
        spook_text_c_(14, "SET POOM DOWN,");
        spook_text_c_(23, "START THE COUNTDOWN");
        spook_text_c_(32, "AND WALK AWAY.");
        spook_text_c_(44, "IT WATCHES ALONE");
        return;
    }
    if (state == 1)
    {
        spook_text_c_(22, "GETTING READY");
        spook_busy_bar_(14, 34, 100, 7, 1.0f);
        return;
    }
    if (state == 2)
    {
        /* each number drops in from above, with a ring that closes around it as the second runs out */
        if (countdown != last_count)
        {
            last_count = countdown;
            count_frame = s_frame;
        }
        const uint32_t age = s_frame - count_frame;
        const int16_t drop = (age < 5U) ? (int16_t)((5U - age) * (5U - age)) : 0;
        (void)snprintf(buf, sizeof(buf), "%d", countdown);
        poom_arduboy_set_text_size(3);
        const int16_t w = (int16_t)(strlen(buf) * 18 - 3);
        poom_arduboy_set_cursor((int16_t)(64 - w / 2), (int16_t)(18 - drop));
        (void)poom_arduboy_print(buf);
        poom_arduboy_set_text_size(1);
        const float left = 1.0f - (float)((age > 20U) ? 20U : age) / 20.0f;   /* 20 frames = one second */
        for (int k = 0; k < 40; ++k)
        {
            if ((float)k / 40.0f <= left)
            {
                const float t = -(float)M_PI / 2.0f + (float)k * 2.0f * (float)M_PI / 40.0f;
                poom_arduboy_draw_pixel((int16_t)(64 + cosf(t) * 18.0f), (int16_t)(28 + sinf(t) * 15.0f), WHITE);
            }
        }
        spook_text_c_(46, "WALK AWAY");
        return;
    }
    last_count = -1;

    /* watching: the presence meter glides; an eye in the corner looks around and blinks */
    shown_belief = spook_ease_(shown_belief, belief, 0.2f);
    (void)snprintf(buf, sizeof(buf), "PRESENCE %d%%", (int)(shown_belief * 100.0f + 0.5f));
    spook_text_(3, 12, buf);
    /* Poom keeps watch: calm when the room is quiet, wide-eyed as the engine climbs */
    spook_ghost_(116, 11, (shown_belief >= 0.6f) ? GHOST_SPOOKED : ((shown_belief >= 0.3f) ? GHOST_LISTEN : GHOST_CALM), s_frame);
    poom_arduboy_draw_rect(3, 21, 102, 7, WHITE);
    poom_arduboy_fill_rect(5, 23, (int16_t)(98.0f * shown_belief), 3, WHITE);
    poom_arduboy_draw_fast_vline((int16_t)(5 + 98 * 85 / 100), 20, 9, WHITE);   /* the alarm line */
    if (question != NULL)
    {
        spook_text_c_(31, question);
    }
    else if (learning)
    {
        const int left = learn_left_s;
        (void)snprintf(buf, sizeof(buf), "CALIBRATING %d:%02d", (left > 0 ? left : 0) / 60, (left > 0 ? left : 0) % 60);
        spook_text_c_(31, buf);
    }
    else
    {
        const uint32_t sec = (uint32_t)(watched_us / 1000000LL);
        (void)snprintf(buf, sizeof(buf), "WATCHING %02lu:%02lu", (unsigned long)(sec / 60U), (unsigned long)(sec % 60U));
        spook_text_c_(31, buf);
    }
    if ((wifi_state == 1) && (cal_pct >= 100) && (bpm > 0))
    {
        /* a breathing wave at the rate it found, drawn live beside the number */
        (void)snprintf(buf, sizeof(buf), "BREATH %d", bpm);
        spook_text_(8, 41, buf);
        const float ph = (float)s_frame * (float)bpm / 60.0f * 2.0f * (float)M_PI / 20.0f;
        for (int16_t x = 0; x < 40; ++x)
        {
            const int16_t y = (int16_t)(44 + 3.0f * sinf(ph - (float)x * 0.18f));
            poom_arduboy_draw_pixel((int16_t)(78 + x), y, WHITE);
        }
        return;
    }
    if (wifi_state == 1)
    {
        if (cal_pct < 100)
        {
            (void)snprintf(buf, sizeof(buf), "WIFI CAL %d%%", cal_pct);
        }
        else
        {
            (void)snprintf(buf, sizeof(buf), "WIFI FIELD ON");
        }
    }
    else
    {
        (void)snprintf(buf, sizeof(buf), "RADIOS + MOTION");
    }
    if (s_no_motion)
    {
        (void)snprintf(buf, sizeof(buf), "NO MOTION CHIP");
    }
    else if ((s_radio_warn_kind > 0) && (esp_timer_get_time() < s_radio_warn_until_us))
    {
        (void)snprintf(buf, sizeof(buf), "RADIO RETRY");
    }
    else if (s_save_err == 1U)
    {
        (void)snprintf(buf, sizeof(buf), "NOT SAVING: SD FULL");
    }
    else if (s_save_err == 2U)
    {
        (void)snprintf(buf, sizeof(buf), "NOT SAVING: SD OUT");
    }
    else if (s_hunt_no_sd && (((s_frame / 60U) % 2U) == 0U))
    {
        (void)snprintf(buf, sizeof(buf), "NOT SAVING: NO SD");
    }
    else if (s_human_active)
    {
        (void)snprintf(buf, sizeof(buf), "HUMAN LIKELY");
    }
    spook_text_c_(41, buf);
}

#undef last_count
#undef count_frame
#undef shown_belief

/* the alarm takes over the whole screen: a border of dashes marches round it and the words
   shake; nothing blinks on and off */
static void spook_draw_alarm_(float belief, const char *why)
{
    char buf[24];
    poom_arduboy_clear();
    const int off = (int)(s_frame % 8U);
    for (int i = 0; i < 2 * (ARDUBOY_WIDTH + ARDUBOY_HEIGHT); ++i)
    {
        if (((i + off) % 8) < 4)
        {
            int16_t x, y;
            if (i < ARDUBOY_WIDTH) { x = (int16_t)i; y = 0; }
            else if (i < ARDUBOY_WIDTH + ARDUBOY_HEIGHT) { x = ARDUBOY_WIDTH - 1; y = (int16_t)(i - ARDUBOY_WIDTH); }
            else if (i < 2 * ARDUBOY_WIDTH + ARDUBOY_HEIGHT) { x = (int16_t)(2 * ARDUBOY_WIDTH + ARDUBOY_HEIGHT - 1 - i); y = ARDUBOY_HEIGHT - 1; }
            else { x = 0; y = (int16_t)(2 * (ARDUBOY_WIDTH + ARDUBOY_HEIGHT) - 1 - i); }
            poom_arduboy_draw_pixel(x, y, WHITE);   /* one pixel thick, like the normal border */
        }
    }
    const int16_t sx = (int16_t)((s_frame % 3U) - 1U), sy = (int16_t)(((s_frame / 2U) % 3U) - 1U);
    poom_arduboy_set_text_size(2);
    poom_arduboy_set_cursor((int16_t)(16 + sx), (int16_t)(6 + sy));
    (void)poom_arduboy_print("PRESENCE");
    poom_arduboy_set_cursor((int16_t)(16 - sx), (int16_t)(23 - sy));
    (void)poom_arduboy_print("DETECTED");
    poom_arduboy_set_text_size(1);
    /* the strength and what set it off, then how to silence it, between two shaking Pooms */
    (void)snprintf(buf, sizeof(buf), "%d%%  %s", (int)(belief * 100.0f + 0.5f), why);
    spook_htext_((int16_t)(64 - spook_htext_width_(buf) / 2), 44, buf, WHITE);
    spook_htext_((int16_t)(64 - spook_htext_width_("[ SILENCE") / 2), 53, "[ SILENCE", WHITE);
    spook_ghost_(12, 40, GHOST_SPOOKED, s_frame);
    spook_ghost_(115, 40, GHOST_SPOOKED, s_frame + 1U);
}

/* the temperature alarm: COLD SPOT / HOT SPOT, the swing in big numbers that shake, and how far
   past the line it is as a bar */
static void spook_draw_temp_alarm_(float dev, float temp_c)
{
    char buf[24];
    poom_arduboy_clear();
    const bool cold = (dev < 0.0f);
    const int16_t sx = (int16_t)((s_frame % 3U) - 1U);
    spook_text_c_(4, cold ? "COLD SPOT" : "HOT SPOT");
    poom_arduboy_fill_rect(30, 3, 68, 9, INVERT);
    for (int side = 0; side < 2; ++side)
    {
        /* a little thermometer; the mercury sits low for cold and high for hot */
        const int16_t tx = (side == 0) ? 12 : 112;
        poom_arduboy_draw_rect(tx, 2, 5, 11, WHITE);
        spook_fill_circle_((int16_t)(tx + 2), 14, 3, WHITE);
        const int16_t lvl = cold ? 9 : 4;
        poom_arduboy_draw_fast_vline((int16_t)(tx + 2), lvl, (int16_t)(13 - lvl), WHITE);
        if (cold)
        {
            poom_arduboy_draw_pixel((int16_t)(tx - 3 + side * 11), 4, WHITE);   /* a frosty sparkle */
            poom_arduboy_draw_pixel((int16_t)(tx - 4 + side * 11), 5, WHITE);
            poom_arduboy_draw_pixel((int16_t)(tx - 2 + side * 11), 5, WHITE);
            poom_arduboy_draw_pixel((int16_t)(tx - 3 + side * 11), 6, WHITE);
        }
    }
    (void)snprintf(buf, sizeof(buf), "%+.1fC", (double)dev);
    poom_arduboy_set_text_size(3);
    const int16_t w = (int16_t)(strlen(buf) * 18 - 3);
    poom_arduboy_set_cursor((int16_t)(64 - w / 2 + sx), 16);
    (void)poom_arduboy_print(buf);
    poom_arduboy_set_text_size(1);
    /* the bar: from the alarm line (2 C) up to 5 C */
    float k = (fabsf(dev) - SPOOK_TEMP_ALARM_C) / 3.0f;
    k = (k < 0.0f) ? 0.0f : ((k > 1.0f) ? 1.0f : k);
    poom_arduboy_draw_rect(8, 42, 112, 5, WHITE);
    poom_arduboy_fill_rect(9, 43, (int16_t)(110.0f * (0.08f + 0.92f * k)), 3, WHITE);
    (void)snprintf(buf, sizeof(buf), "CHIP %.1fC A SILENCE", (double)temp_c);
    spook_text_c_(52, buf);
}

/* The title card, one frame of it: the ghost floats up from below and bobs (f counts frames),
   its eyes look around, the name appears one sound at a time (shown = letters so far), then a
   line underlines it (line_w pixels). */
static void spook_draw_splash_(int f, int shown, int16_t line_w)
{
    poom_arduboy_clear();
    const int16_t gx = 64;
    const float rise = (f < 14) ? (float)(14 - f) * (float)(14 - f) * 0.14f : 0.0f;   /* eases in */
    const int16_t gy = (int16_t)(16.0f + rise + 1.5f * sinf((float)f * 0.35f));
    for (int16_t r = 0; r <= 9; ++r)
    {
        poom_arduboy_draw_circle(gx, gy, (uint8_t)r, WHITE);
    }
    poom_arduboy_fill_rect((int16_t)(gx - 9), gy, 19, 12, WHITE);
    for (int k = 0; k < 4; ++k)
    {
        /* the hem ripples */
        const int16_t x0 = (int16_t)(gx - 9 + k * 5);
        const int16_t dip = (int16_t)(((k + f / 3) % 2) ? 1 : 0);
        poom_arduboy_fill_triangle(x0, (int16_t)(gy + 11), (int16_t)(x0 + 4), (int16_t)(gy + 11),
                                   (int16_t)(x0 + 2), (int16_t)(gy + 14 + dip), WHITE);
    }
    const int16_t look = (f < 18) ? 0 : ((f < 26) ? -1 : ((f < 32) ? 1 : 0));   /* glances left, right */
    poom_arduboy_fill_rect((int16_t)(gx - 5 + look), (int16_t)(gy - 3), 3, 4, BLACK);
    poom_arduboy_fill_rect((int16_t)(gx + 3 + look), (int16_t)(gy - 3), 3, 4, BLACK);
    poom_arduboy_fill_rect((int16_t)(gx - 2), (int16_t)(gy + 4), 5, 3, BLACK);   /* a little "oo" mouth */

    static const char name[] = "POLTERPOOM";
    shown = (shown < 0) ? 0 : ((shown > 10) ? 10 : shown);
    char part[11];
    (void)memcpy(part, name, (size_t)shown);
    part[shown] = '\0';
    poom_arduboy_set_text_size(2);
    poom_arduboy_set_cursor(4, 38);
    (void)poom_arduboy_print(part);
    poom_arduboy_set_text_size(1);
    if (line_w > 0)
    {
        poom_arduboy_draw_fast_hline(4, 56, (line_w > 119) ? 119 : line_w, WHITE);
    }
    poom_arduboy_draw_rect(0, 0, ARDUBOY_WIDTH, ARDUBOY_HEIGHT, WHITE);   /* the 1-pixel frame */
    poom_arduboy_display();
}

/* ======================================================================== */
/* The tool menu                                                            */
/* ======================================================================== */

typedef struct
{
    const char *name;
    spook_screen_t screen;
    const char *icon;    /* 16x16, rows top to bottom, '#' = lit; drawn in the ghost's style */
} spook_tool_t;

/* PolterPoom's list: one line per thing to do. card = its how-to card (-1 none). */
typedef enum
{
    LI_HUNT = 0, LI_SPIRIT, LI_MOTION, LI_RESULTS, LI_METER, LI_DISTANCE, LI_SIGNALS, LI_RFSWEEP,
    LI_FIELD, LI_EVIDENCE, LI_CLOCK, LI_CAL, LI_COUNT
} spook_item_t;
typedef struct
{
    const char *name;
    spook_screen_t screen;
    int8_t card;
} spook_item_def_t;
static const spook_item_def_t s_items[LI_COUNT] = {
    {"START HUNT", SCR_STAKEOUT, 0}, {"SPIRIT BOX", SCR_SPIRIT, 3}, {"MOTION TRAP", SCR_MOTION, 10},
    {"LAST RESULTS", SCR_STAKEOUT, -1}, {"RF METER", SCR_EMF, 1}, {"DISTANCE", SCR_RADAR, 7},
    {"SIGNALS", SCR_SIGNALS, 2}, {"RF SWEEP", SCR_RFSWEEP, 8}, {"WI-FI FIELD", SCR_DISTURB, 9},
    {"EVIDENCE", SCR_LOG, 4}, {"SET CLOCK", SCR_CLOCK, 5}, {"CALIBRATE", SCR_SWEEP, 6},
};
#define SPOOK_TOOL_COUNT ((int)LI_COUNT)

/* which line of the list a screen belongs to (for coming back to the list) */
static int spook_item_of_(spook_screen_t scr, bool results)
{
    if (scr == SCR_STAKEOUT)
    {
        return results ? (int)LI_RESULTS : (int)LI_HUNT;
    }
    for (int i = 0; i < LI_COUNT; ++i)
    {
        if (s_items[i].screen == scr)
        {
            return i;
        }
    }
    return 0;
}

/* How to use each tool: shown the first time you open it after PolterPoom starts. */
/* In these, [ draws the A key, ] the B key, | the UP/DOWN key and < the LEFT/RIGHT key. */
static const char *const s_tool_howto[][6] = {
    {"[ STARTS. SET POOM DOWN AND", "WALK AWAY. IT LEARNS THE", "SPOT, THEN WATCHES ON ITS OWN.", "| MARKS A MOMENT. [ ENDS IT", "AND SHOWS THE RESULTS.", NULL},   /* 0 HUNT */
    {"HOLD IT AND WALK AROUND. THE", "NEEDLE RISES WITH NEW RADIO", "SIGNALS; NEAR IS THE CLOSEST", "ONE. CHIP TEMP NEEDS 10", "MINUTES LYING STILL.", NULL},   /* 1 RF METER */
    {"LIVE BLUETOOTH, WIFI AND", "ZIGBEE TRAFFIC. AFTER", "CALIBRATING, PHONES AND", "WATCHES ARE IGNORED AND ONLY", "NEW SIGNALS COUNT.", NULL},   /* 2 SIGNALS */
    {"SWEEPS REAL WIFI CHANNELS.", "EACH BREAK-THROUGH IS A VOICE", "AND A LETTER; THE LETTERS", "SPELL THE WORD. A QUIET SWEEP", "ENDS IT. | SPEED", "[ REVERSE / MUTE / PLAY"},   /* 3 SPIRIT BOX */
    {"ALL IT CAUGHT, WITH TIMES.", "| SCROLLS. IT SAVES ITSELF.", "EACH HUNT ALSO SAVES A COLOUR", "GRAPH PICTURE (.PNG) AND EVERY", "READING (.CSV, OPEN IN EXCEL", "OR NUMBERS)."},   /* 4 EVIDENCE */
    {"UP / DOWN CHANGE THE NUMBER.", "LEFT / RIGHT PICK THE HOUR", "OR THE MINUTES. [ SETS IT.", "THE LOG THEN SHOWS REAL", "TIMES.", NULL},   /* 5 SET CLOCK */
    {"PRESS [, SET POOM DOWN AND", "WALK AWAY FOR 3 MINUTES.", "IT LEARNS WHAT'S NORMAL, THEN", "ONLY NEW THINGS COUNT.", "TEMPERATURE TAKES 10 MINUTES", "TO WARM UP."},   /* 6 CALIBRATE */
    {"HOW FAR EACH UNEXPLAINED", "BLUETOOTH SIGNAL IS. THE LINE", "THROUGH EACH IS ITS LIKELY", "RANGE. ONE ANTENNA CAN'T TELL", "WHICH WAY, ONLY HOW FAR.", NULL},   /* 7 DISTANCE */
    {"RAW RADIO ENERGY ON 16", "CHANNELS. 10 DB OVER NORMAL", "IS A SPIKE, AND IT'S LOGGED.", "IT TAKES THE RADIO TO ITSELF", "WHILE IT'S OPEN.", NULL},   /* 8 RF SWEEP */
    {"WATCHES ONE WI-FI SIGNAL FOR", "THE BENDING A MOVING BODY", "CAUSES. [ STARTS: SET POOM", "DOWN, KEEP STILL WHILE IT", "CALIBRATES. WITH NO WI-FI", "AROUND, IT SAYS SO."},   /* 9 WI-FI FIELD */
    {"SET POOM DOWN, PRESS [ TO ARM.", "IF IT'S MOVED OR FEELS A", "VIBRATION, IT ALARMS. YOU", "HAVE 3 SECONDS TO LET GO.", "KNOCKS ARE COUNTED TOO.", NULL},   /* 10 MOTION TRAP */
};

static const char *const s_tool_howto_title_[] = {
    "HOW TO: HUNT", "HOW TO: RF METER", "HOW TO: SIGNALS", "HOW TO: SPIRIT BOX", "HOW TO: EVIDENCE",
    "HOW TO: SET CLOCK", "HOW TO: CALIBRATE", "HOW TO: DISTANCE", "HOW TO: RF SWEEP", "HOW TO: WI-FI FIELD",
    "HOW TO: MOTION TRAP"};

static void spook_draw_howto_(int tool)
{
    /* the small font, 7 rows a line, so a card can say it properly */
    for (int l = 0; l < 6; ++l)
    {
        if (s_tool_howto[tool][l] != NULL)
        {
            spook_htext_(4, (int16_t)(12 + l * 7), s_tool_howto[tool][l], WHITE);
        }
    }
}

/* the list: five lines at a time, the chosen one lit, a scroll bar down the right */
static void spook_draw_menu_(int sel, const char *status, bool hunting)
{
    spook_header_("POLTERPOOM");
    s_hdr_right = status;
    const char *labels[LI_COUNT];
    for (int i = 0; i < LI_COUNT; ++i)
    {
        labels[i] = ((i == LI_HUNT) && hunting) ? "HUNT RUNNING" : s_items[i].name;
    }
    const poom_ui_list_t list = {.items = labels, .count = LI_COUNT, .selected = (sel < 0) ? 0U : (size_t)sel, .visible_rows = 5U};
    poom_ui_list_draw(&list);
}

/* Sliding between screens: the old picture moves out one side while the new one moves in from
   the other, easing to a stop. The screen memory is 8 rows of 128 columns, one byte per column
   per row, so a sideways slide is a shift of each row. */
static void spook_slide_compose_(float t, int dir)
{
    poom_ui_slide_compose(s_session->slide_from, t, dir);
}

/* Session buffers live in PSRAM and are released when the application exits.  Keeping them out
 * of the static image leaves internal HP SRAM available to the radio stacks and other apps. */
static void spook_session_free_(void)
{
    if (s_session == NULL)
    {
        return;
    }
    s_session->sb_lp_ready = false;
    free(s_session);
    s_session = NULL;
}

static bool spook_session_alloc_(void)
{
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;

    s_session = heap_caps_calloc(1U, sizeof(*s_session), caps);
    if (s_session == NULL)
    {
        return false;
    }
    s_session->cd_shown = -1;
    s_session->temp_thr = 0.6f;
    s_session->led_shown = -1;
    s_session->chirp_class = -1;
    s_session->radio = RADIO_NONE;
    s_session->radio_last_err = ESP_OK;
    s_session->radar_ripple_frame = 0xFFFFFFF0U;
    s_session->sb_hist_ptr = NULL;
    poom_ui_frame_init(&s_session->ui);
    return true;
}

/* Button delivery follows the same non-blocking queue pattern as the other
 * applications. The UI task translates queued events into the existing
 * navigation accumulators, including held UP/DOWN steps. */
static void spook_input_drain_(void)
{
    if (s_session == NULL)
    {
        return;
    }
    QueueHandle_t queue = NULL;
    portENTER_CRITICAL(&s_lock);
    queue = s_session->input_queue;
    portEXIT_CRITICAL(&s_lock);
    if (queue == NULL)
    {
        return;
    }

    spook_input_event_t event;
    while (xQueueReceive(queue, &event, 0U) == pdPASS)
    {
        const int64_t now = esp_timer_get_time();
        portENTER_CRITICAL(&s_lock);
        s_button_us = now;
        if ((event.button == BUTTON_UP) || (event.button == BUTTON_DOWN))
        {
            bool step = (event.event == BUTTON_PRESS_DOWN);
            if ((event.event == BUTTON_LONG_PRESS_HOLD) &&
                ((now - s_session->button_last_hold_us) > 120000LL))
            {
                s_session->button_last_hold_us = now;
                step = true;
            }
            if (step)
            {
                s_updown_delta += (event.button == BUTTON_UP) ? -1 : 1;
            }
        }
        else if (event.event == BUTTON_SINGLE_CLICK)
        {
            switch (event.button)
            {
                case BUTTON_LEFT: s_nav_delta -= 1; break;
                case BUTTON_RIGHT: s_nav_delta += 1; break;
                case BUTTON_A: s_a_pressed = true; break;
                case BUTTON_B: s_back_pressed = true; break;
                default: break;
            }
        }
        portEXIT_CRITICAL(&s_lock);

        /* Keep button diagnostics low-volume: single clicks and the first
         * press-down are enough to tell whether delivery reached the UI task. */
        if ((event.event == BUTTON_SINGLE_CLICK) ||
            (((event.button == BUTTON_A) || (event.button == BUTTON_B)) &&
             (event.event == BUTTON_PRESS_DOWN)))
        {
            SPOOK_PRINT(SPOOK_TAG, "button consumed button=%d event=%d", (int)event.button, (int)event.event);
        }
    }
}

/* ======================================================================== */
/* Main task                                                                */
/* ======================================================================== */

static void spook_task_(void *arg)
{
    (void)arg;

    spook_screen_t screen = SCR_CLOCK;   /* after the splash: the clock, then the list */
    float emf = 0.0f;              /* 0..5 meter value, smoothed */
    int lamps = 0;
    float led_strength = 0.0f;      /* 0..1, smoothed: drives how many LEDs and how bright */
    int sb_dir = 0;                 /* 0 forward, 1 reverse, 2 muted */
    int sb_speed = 1;               /* index into s_sweep_ms: 100 ms a step (the P-SB7 range is 50-350 ms) */
    int sb_idx = 0;                 /* which channel of the sweep we're on */
    int64_t sb_next_step_us = 0;
    int64_t sb_step_start_us = 0;
    uint32_t sb_count_at_step = 0;
    uint8_t sb_ch = 1;
    uint8_t sb_trace[SPOOK_SB_TRACE];
    int sb_trace_head = 0;
    int sb_voice_ticks = 0;         /* a fragment is "speaking" for this many more ticks */
    uint32_t sb_voice_f = 200;
    int sb_frags = 0;
#define sbd (s_session->sb_dec)      /* letters on their way to a word */
    spook_sb_dec_reset_(&sbd);
    char sb_odds[12] = {0};         /* how often noise would do as well, shown with the word */
    bool emf_word_armed = true;     /* an EMF spike speaks once, then waits for the field to settle */
    float emf_peak = 0.0f;          /* the top of the spike so far */
    int wifi_count_for_draw = 1;               /* fragments heard recently (decays) */
    bool sb_radio = false;          /* the spirit box has the Wi-Fi radio */
    (void)memset(sb_trace, 0, sizeof(sb_trace));
    char word[14] = {0};
    int64_t word_until_us = 0;
    int64_t word_ready_us = 0;
    int64_t emf5_ready_us = 0;
    int64_t jolt_ready_us = 0;
    int64_t vibe_ready_us = 0;
    int64_t turn_ready_us = 0;
    int64_t steps_ready_us = 0;
    int64_t hum_ready_us = 0;
    float hum_vib = 0.0f;
    /* motion */
    float prev_a[3] = {0.0f, 0.0f, 0.0f};
    bool have_prev_a = false;
    float vib = 0.0f;               /* shake / vibration level, smoothed */
    float vib_floor = 0.0f;         /* the background shake measured while calibrating (fans, traffic, floors) */
    float move_thr = 12.0f;         /* how much shake counts as "it moved": set by calibration */
    uint8_t trace[120];
    int trace_head = 0;
    bool trap_armed = false;
    bool trap_tripped = false;
    int64_t trap_arm_at_us = 0;     /* a short grace period after arming so your hand can let go */
    int64_t next_alarm_us = 0;
    int64_t moving_until_us = 0;    /* LEDs stay purple until this time */
    int64_t cold_ready_us = 0;
    int64_t arrival_ready_us = 0;
    int64_t next_tick_sound_us = 0;
    /* radio round */
    spook_radio_t phase = RADIO_BLE;
    int64_t phase_end_us = 0;
    int64_t log_heartbeat_us = 0;
    uint32_t phase_pkts_prev = 0;
    int64_t last_poll_us = 0;
    float wifi_rate = 0.0f, zb_rate = 0.0f;
    float wifi_excess = 0.0f, zb_excess = 0.0f;   /* packets per second above the calibrated room */
    float wifi_base = 0.0f, zb_base = 0.0f;       /* what the swept room sounded like */
    int wifi_rssi = -127;
    int64_t signal_ready_us = 0;
    /* room sweep */
    int sweep_state = 0;
    bool sweep_request = false;          /* start calibrating */
    bool cal_quick = false;              /* the one-minute calibration a hand tool starts by itself */
    int cal_for = -1;                    /* the list item waiting for this calibration (LI_CAL: CALIBRATE itself) */
    bool cal_done = false;               /* ALL SET is showing */
    int last_cal_tick = -1;                    /* calibrate as soon as the app opens */
    int64_t sweep_start_us = 0, sweep_end_us = 0;
    float sweep_wifi = 0.0f, sweep_zb = 0.0f;
    int sweep_bt = 0;
    /* disturbance detector */
    int dist_state = 0;                           /* 0 = find Wi-Fi, 1 = watching, 2 = no Wi-Fi */
    poom_csi_status_t csi_st;
    int8_t ap_rssi = 0;
    uint8_t ap_ch = 0;
    int64_t disturb_ready_us = 0;
    int64_t ed_ready_us = 0;
    spook_sense_t sense = {ACT_NONE, 0.0f, false};
    spook_act_t act_logged = ACT_NONE;
    int64_t act_ready_us = 0, thud_ready_us = 0;
    int64_t csi_weak_since_us = 0, csi_started_us = 0;
    /* stakeout: set it down, walk away, it watches alone */
    int stake_state = 0;                          /* 0 idle, 1 getting ready, 2 countdown, 3 watching */
    s_learning = false;
    bool hunt_report = false;                     /* show what happened while you were away */
    int results_page = 0;                         /* RESULTS: 0 summary, 1 graph, 2 events (LEFT / RIGHT) */
    bool have_results = false;                    /* a kept hunt to show under LAST RESULTS (or one just rebuilt) */
    int64_t mark_ready_us = 0;                    /* MARK: at most one every 2 seconds */
    int64_t mark_glow_until_us = 0;               /* MARK glows yellow for a moment */
    float sb_light_pos = 0.0f;                    /* where the spirit box sweep is, 0..1, for the lights */
    int64_t human_sign_us[4] = {-100000000LL, -100000000LL, -100000000LL, -100000000LL};   /* phone, walking, breathing, footsteps */
    int64_t human_until_us = 0;
    uint16_t human_phones_seen = 0;
    int64_t temp_alarm_start_us = 0;              /* the temperature alarm beeps 20 s, like a REM-Pod */
    bool hunt_radio_phase = false;                /* during a hunt: the radio round (true) or the field (false) */
    int64_t hunt_phase_until_us = 0;
    bool resting = false;                         /* the screen is resting during a long hunt */
    int chirp_kind = 0, chirp_step = -1;
    int64_t chirp_next_us = 0, chirp_glow_until_us = 0;
    bool stake_no_wifi = false;
    int64_t countdown_end_us = 0, watch_start_us = 0, learn_end_us = 0;
    int64_t wifi_recheck_us = 0;
    bool wifi_rechecking = false;
    /* the presence engine: evidence adds up in log-odds and slowly fades back to "nobody" */
    const float prior_l = -3.0f;
    float belief_l = prior_l;
    float belief = 0.05f;
    int64_t alarm_until_us = 0, alarm_ready_us = 0;
    const char *alarm_why = "";
    float why_best = 0.0f;
    const char *why_now = "";
    int64_t still_ev_ready_us = 0;
    /* the temperature alarm: 2 C from normal sets it off; the bigger the swing, the bigger the alarm */
    bool temp_alarm = false;
    int64_t temp_next_beep_us = 0;
    int64_t temp_alarm_ready_us = 0;
    /* questions and random happenings */
    int question = -1;
    int64_t question_until_us = 0, next_question_us = 0;
    int64_t quiet_at_us = 0, quiet_until_us = 0;
    bool quiet_on = false;
    int last_question = -1;
    /* breathing */
    int breath_bpm = 0, breath_hits = 0, breath_last = 0;
    int64_t breath_log_ready_us = 0;
    bool wifi_first = true, zb_first = true;
    int64_t disturbed_until_us = 0;
    (void)memset(&csi_st, 0, sizeof(csi_st));
    float sweep = 0.0f;
    uint32_t frame = 0;
    int log_scroll = 0;
    bool in_menu = false;           /* the tool menu is showing (it comes straight after the clock) */
    int menu_sel = 0;
    uint32_t slide_start = 0xFFFFFF00U;
    int slide_dir = 1;

    float temp_base = 0.0f;         /* the room's normal: follows only very slowly (about a minute) */
    float temp_fast = 0.0f;         /* the temperature now, lightly smoothed */
    float temp_noise = 0.0f;        /* how much it wobbles on its own (the POOM's radios warm the board) */
    float temp_c = 0.0f;
    bool temp_ok = false;
    bool imu_ok = poom_imu_stream_try_init();
    bool imu_lost = !imu_ok;
    int64_t imu_last_us = esp_timer_get_time();
    int64_t imu_retry_us = 0;
    s_no_motion = !imu_ok;
    s_tap_ok = imu_ok && spook_tap_setup_();
    s_fifo_ok = imu_ok && spook_fifo_setup_();
    s_knocks_total = 0;
    int knock_group = 0;
    int64_t knock_last_us = 0, knock_first_us = 0;
    int64_t knock_glow_until_us = 0;
    float knock_ev = 0.0f;
    float rest_a[3] = {0.0f, 0.0f, 1000.0f};
    bool have_rest = false;
    int move_ticks = 0;
    float temp_drift = 0.0f;        /* the POOM's own slow warming or cooling, C per minute */
    int temp_hist_n = 0;
    int64_t temp_next_s_us = 0;
    float temp_alarm_ref = 0.0f;

    (void)memset(trace, 0, sizeof(trace));

    buzzer_init(PIN_NUM_BUZZER);
    buzzer_set_volume(60U);
    spook_leds_begin_();
    /* the SD card first: starting it needs memory that Bluetooth and Wi-Fi use up once they run,
       so it's mounted now and stays mounted for every hunt */
    sd_card_begin();
    const bool sd_was_mounted = sd_card_is_mounted();   /* if PolterPoom mounts it, it unmounts it on the way out */
    if (!sd_was_mounted)
    {
        (void)sd_card_mount();
    }
    s_heap_open_kb = (int)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024U);

    s_sweeping = false;
    s_baseline_set = false;

    s_start_us = esp_timer_get_time();
    /* a hunt cut short (a flat battery): finish its report and graph from the files it left */
    int recover_last = 0;
    int recover_cnt = spook_hunt_recover_(&recover_last);
    have_results = (recover_cnt > 0);
    s_temp_settle_end_us = s_start_us + SPOOK_TEMP_SETTLE_US;
    s_handled_us = s_start_us;
    s_temp_state = 0;
    s_clock_known = false;
    spook_clock_check_();
    int clk_h = 12, clk_m = 0, clk_field = 0;
    bool clk_setup = true;               /* the first time through, straight after the splash: SKIP, then the list */
    bool clock_leave = false;
    int howto_tool = -1;                 /* the how-to card showing, or -1 */
    uint32_t howto_seen = 0U;            /* which tools' cards were already read this time */
    bool howto_then_cal = false;         /* calibrating starts when the card is read */
    if (s_clock_known)
    {
        const int32_t c = spook_clock_of_((uint32_t)((esp_timer_get_time() - s_start_us) / 1000LL));
        clk_h = (int)(c / 3600);
        clk_m = (int)((c / 60) % 60);
    }
    s_log_count = 0;
    s_case_path[0] = '\0';
    s_case_retry_us = 0;
    SPOOK_PRINT(SPOOK_TAG, "hunt started (imu %s)", imu_ok ? "ok" : "missing");

    /* the opening theme, sung with the title card: POL - TER - POOM as the name appears, one
       sound per syllable, then ding - ding - ding as the line draws under it. The buzzer holds
       each note for its full length, so the card is drawn first and the note heard with it. */
    {
        static const struct
        {
            int8_t shown;       /* letters of POLTERPOOM showing (-1: keep) */
            int16_t line_w;     /* underline width (-1: keep) */
            uint16_t hz, ms;    /* the note (0 = no note) */
            uint8_t hold;       /* frames to hold after it */
        } theme[] = {
            {0, 0, 0U, 0U, 12U},           /* the ghost rises */
            {3, -1, 660U, 230U, 3U},       /* POL */
            {6, -1, 523U, 230U, 3U},       /* TER */
            {10, -1, 392U, 480U, 6U},      /* POOM */
            {-1, 40, 988U, 110U, 3U},      /* ding */
            {-1, 80, 988U, 110U, 3U},      /* ding */
            {-1, 119, 1319U, 180U, 14U},   /* ding */
        };
        int f = 0, shown = 0;
        int16_t line_w = 0;
        for (size_t i = 0; i < sizeof(theme) / sizeof(theme[0]); ++i)
        {
            shown = (theme[i].shown >= 0) ? theme[i].shown : shown;
            line_w = (theme[i].line_w >= 0) ? theme[i].line_w : line_w;
            if (theme[i].hz != 0U)
            {
                s_frame = (uint32_t)f;
                spook_draw_splash_(f++, shown, line_w);
                spook_tone_(theme[i].hz, theme[i].ms);
            }
            for (int k = 0; k < (int)theme[i].hold; ++k)
            {
                s_frame = (uint32_t)f;
                spook_draw_splash_(f++, shown, line_w);
                vTaskDelay(pdMS_TO_TICKS(SPOOK_TICK_MS));
            }
        }
    }
    (void)spook_radio_start_(RADIO_BLE);
    phase_end_us = esp_timer_get_time() + SPOOK_PHASE_BLE_US;

    while (s_active)
    {
        const int64_t now = esp_timer_get_time();
        frame++;
        s_frame = frame;

        /* If this heartbeat stops, the UI task is blocked before its next
         * iteration. That is more useful than logging every render frame. */
        if ((log_heartbeat_us == 0) || ((now - log_heartbeat_us) >= 5000000LL))
        {
            log_heartbeat_us = now;
            SPOOK_PRINT(SPOOK_TAG, "heartbeat screen=%d menu=%d radio=%d dist=%d frame=%u hp=%u",
                     (int)screen, in_menu, (int)s_radio, dist_state, (unsigned)frame,
                     (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024U));
        }

        /* ---- buttons ---- */
        spook_input_drain_();
        portENTER_CRITICAL(&s_lock);
        int nav = s_nav_delta;
        int updown = s_updown_delta;
        s_updown_delta = 0;
        bool a = s_a_pressed;
        bool back = s_back_pressed;
        s_nav_delta = 0;
        s_a_pressed = false;
        s_back_pressed = false;
        portEXIT_CRITICAL(&s_lock);

        if ((a || back || (nav != 0) || (updown != 0)))
        {
            SPOOK_PRINT(SPOOK_TAG, "input screen=%d menu=%d A=%d B=%d nav=%d ud=%d",
                     (int)screen, in_menu, a, back, nav, updown);
        }

        if (resting && ((now < alarm_until_us) || temp_alarm))
        {
            resting = false;   /* an alarm is on screen: the screen is awake, so A silences it at once */
        }
        if (resting && ((a || back) || (nav != 0) || (updown != 0)))
        {
            /* the screen was resting during a hunt: the first press only wakes it */
            a = false;
            back = false;
            nav = 0;
            updown = 0;
            resting = false;
            spook_tone_(1200U, 10U);
        }

        if ((recover_cnt > 0) && (screen == SCR_CLOCK) && (a || back))
        {
            recover_cnt = 0;   /* the notice about a rebuilt hunt is read: on to the clock */
            a = false;
            back = false;
            spook_tone_(1400U, 20U);
        }
        if (back && temp_alarm)
        {
            back = false;   /* B doesn't leave while the temperature alarm is up: A silences it */
        }
        if (back && (screen == SCR_CLOCK) && !in_menu && clk_setup)
        {
            back = false;          /* B the first time = SKIP: no clock, times run from when it opened */
            clk_field = 0;
            clock_leave = true;
            SPOOK_PRINT(SPOOK_TAG, "B skips initial clock");
        }
        if (clock_leave)
        {
            clock_leave = false;
            /* The clock is the first screen after startup and is a special case: a
             * framebuffer slide here can leave a half-composed image if the display
             * driver is busy.  Enter the selectable menu atomically instead. */
            slide_start = frame - 10U;
            if (clk_setup)
            {
                clk_setup = false;
                in_menu = true;          /* straight on to the list of what PolterPoom can do */
                menu_sel = 0;
                screen = s_items[LI_HUNT].screen;
                howto_tool = -1;
                SPOOK_PRINT(SPOOK_TAG, "clock transition complete: initial menu selected=%d", menu_sel);
            }
            else
            {
                slide_dir = -1;
                in_menu = true;
                menu_sel = LI_CLOCK;
            }
        }
        if ((nav != 0) && !in_menu && (screen == SCR_STAKEOUT) && (stake_state == 0) && hunt_report && (howto_tool < 0))
        {
            /* RESULTS: LEFT / RIGHT flip summary, graph and events */
            (void)memcpy(s_slide_from, poom_arduboy_get_buffer(), SPOOK_SLIDE_BYTES);
            slide_start = frame;
            slide_dir = (nav > 0) ? 1 : -1;
            results_page = (results_page + nav + 3) % 3;
            log_scroll = 0;
            nav = 0;
        }
        if (back && (now >= alarm_until_us))
        {
            if (in_menu)
            {
                if (stake_state == 3)
                {
                    spook_hunt_close_();   /* leaving mid-hunt: still finish its file with the report */
                }
                SPOOK_PRINT(SPOOK_TAG, "B leaves menu");
                break;                    /* B in the menu leaves PolterPoom */
            }
            /* B in a tool goes back to the menu. A calibration stops: nothing calibrates in the
               background, so the room is learned only while you're on that screen. */
            if (dist_state == 3)
            {
                spook_csi_worker_cancel_wait_();
                dist_state = 0;
            }
            if (sweep_state == 1)
            {
                if (stake_state == 0)
                {
                    portENTER_CRITICAL(&s_lock);
                    s_sweeping = false;
                    portEXIT_CRITICAL(&s_lock);
                }
                sweep_state = 0;
                spook_tone_(0U, 0U);
            }
            cal_for = -1;
            cal_done = false;
            (void)memcpy(s_slide_from, poom_arduboy_get_buffer(), SPOOK_SLIDE_BYTES);
            slide_start = frame;
            slide_dir = -1;
            in_menu = true;
            menu_sel = spook_item_of_(screen, hunt_report && (stake_state == 0));
        }
        if (in_menu && (now >= alarm_until_us))
        {
            /* the menu takes the buttons: UP / DOWN choose, A opens */
            menu_sel = (int)poom_ui_list_step((size_t)menu_sel, SPOOK_TOOL_COUNT, updown, true);
            if (updown != 0)
            {
                spook_tone_(1800U, 8U);
            }
            if (a)
            {
                (void)memcpy(s_slide_from, poom_arduboy_get_buffer(), SPOOK_SLIDE_BYTES);
                slide_start = frame;
                slide_dir = 1;
                if ((menu_sel == LI_RESULTS) && (stake_state != 0))
                {
                    menu_sel = LI_HUNT;   /* a hunt is still running: open it, where A ends it and shows its results */
                }
                screen = s_items[menu_sel].screen;
                in_menu = false;
                log_scroll = 0;
                if (menu_sel == LI_RESULTS)
                {
                    hunt_report = have_results;
                    results_page = 0;
                }
                else if ((menu_sel == LI_HUNT) && (stake_state == 0))
                {
                    hunt_report = false;   /* START HUNT: the start screen, not the old results */
                }
                const int card = s_items[menu_sel].card;
                howto_tool = ((card >= 0) && ((howto_seen & (1U << card)) == 0U)) ? card : -1;
                if (menu_sel == LI_CAL)
                {
                    cal_for = LI_CAL;   /* when it finishes: ALL SET, then back to the list */
                    cal_quick = false;
                    cal_done = false;
                }
                else if (((menu_sel == LI_METER) || (menu_sel == LI_SIGNALS) || (menu_sel == LI_RFSWEEP) ||
                          (menu_sel == LI_SPIRIT)) && !s_baseline_set && (stake_state == 0))
                {
                    /* this tool needs to know the room first: its screen says what to do, and A
                       starts a one-minute calibration. Nothing calibrates until you press A. */
                    cal_for = menu_sel;
                    cal_done = false;
                    cal_quick = true;
                    screen = SCR_SWEEP;
                    howto_tool = -1;
                    sweep_state = 0;
                }
                else if ((menu_sel == LI_FIELD) && (stake_state == 0))
                {
                    howto_tool = 9;   /* the Wi-Fi field's card every time: A starts its calibration */
                }
                spook_tone_(1400U, 20U);
                if ((menu_sel == LI_RESULTS) && !have_results)
                {
                    /* nothing to show yet: stay on the list and say so */
                    in_menu = true;
                    slide_start = frame - 10U;
                    (void)snprintf(s_saved_msg, sizeof(s_saved_msg), "NO HUNT YET");
                    s_saved_until_us = now + 2000000LL;
                    spook_tone_(220U, 80U);
                }
            }
            nav = 0;
            updown = 0;
            a = false;
        }
        if ((updown != 0) && (screen == SCR_CLOCK) && !in_menu)
        {
            /* UP is later, DOWN earlier; the hour wraps through the day, the minute through the hour */
            if (clk_field == 0)
            {
                clk_h = (clk_h - updown + 24 * 8) % 24;
            }
            else
            {
                clk_m = (clk_m - updown + 60 * 8) % 60;
            }
            spook_tone_(1800U, 6U);
        }
        if ((updown != 0) && (screen == SCR_LOG))
        {
            const int max_scroll = (s_log_count > 5) ? (s_log_count - 5) : 0;
            log_scroll += updown;
            log_scroll = (log_scroll < 0) ? 0 : ((log_scroll > max_scroll) ? max_scroll : log_scroll);
        }
        if ((updown != 0) && ((screen == SCR_STAKEOUT) || (screen == SCR_DISTURB) || (screen == SCR_MOTION)) && !in_menu && (howto_tool < 0))
        {
            if ((screen == SCR_STAKEOUT) && (stake_state == 0) && hunt_report)
            {
                if (results_page == 2)
                {
                    /* RESULTS: EVENTS scrolls */
                    const int max_scroll = (s_log_count > 5) ? (s_log_count - 5) : 0;
                    log_scroll += updown;
                    log_scroll = (log_scroll < 0) ? 0 : ((log_scroll > max_scroll) ? max_scroll : log_scroll);
                }
            }
            else if ((stake_state == 3) && (now >= mark_ready_us))
            {
                /* "I heard / saw something": flagged on the graph and in the log, with the time */
                spook_log_(EV_MARK, "YOU MARKED");
                mark_ready_us = now + 2000000LL;
                spook_tone_(1568U, 40U);
                mark_glow_until_us = now + 1000000LL;
                spook_lights_ripple_(7U);
            }
        }
        if ((updown != 0) && (screen == SCR_SPIRIT))
        {
            /* UP sweeps faster, DOWN slower */
            sb_speed += updown;
            sb_speed = (sb_speed < 0) ? 0 : ((sb_speed >= SPOOK_SB_SPEEDS) ? SPOOK_SB_SPEEDS - 1 : sb_speed);
        }
        if ((howto_tool >= 0) && !in_menu)
        {
            if (a)
            {
                howto_seen |= (1U << howto_tool);
                howto_tool = -1;
                a = false;
                if (howto_then_cal)
                {
                    howto_then_cal = false;
                    sweep_request = true;
                }
                spook_tone_(1400U, 20U);
            }
            updown = 0;
            if ((nav != 0) && !((howto_tool == 9) && (stake_state == 0)))   /* the field's card waits for A */
            {
                howto_tool = -1;
                howto_then_cal = false;
            }
        }
        if (in_menu)
        {
            howto_tool = -1;
        }
        if ((nav != 0) && (screen == SCR_CLOCK) && !in_menu && (recover_cnt == 0))
        {
            clk_field = (nav > 0) ? 1 : 0;   /* LEFT: the hour, RIGHT: the minutes */
            spook_tone_(1400U, 15U);
        }
        nav = 0;   /* LEFT / RIGHT otherwise only flip the results pages */
        if (a && temp_alarm && (now >= alarm_until_us))
        {
            temp_alarm = false;
            temp_alarm_ready_us = now + 20000000LL;
            buzzer_set_volume(60U);
            a = false;
        }
        if (a && (now < alarm_until_us))
        {
            alarm_until_us = 0;           /* A silences the alarm (the evidence stays logged) */
            belief_l = prior_l;
            /* during a hunt you've come back to it: give a minute to press A again for END HUNT
               before the alarm can go off again (you are the presence now) */
            alarm_ready_us = now + ((stake_state == 3) ? 60000000LL : 15000000LL);
            spook_tone_(0U, 0U);
            buzzer_set_volume(60U);
            if (s_strip_ok)
            {
                ws2812_set_brightness(&s_strip, SPOOK_LED_BRIGHT);
            }
        }
        else if (a)
        {
            if ((screen == SCR_STAKEOUT) && (stake_state == 0) && hunt_report)
            {
                /* RESULTS: A = DONE, back to the list */
                (void)memcpy(s_slide_from, poom_arduboy_get_buffer(), SPOOK_SLIDE_BYTES);
                slide_start = frame;
                slide_dir = -1;
                in_menu = true;
                menu_sel = LI_RESULTS;
                spook_tone_(1400U, 20U);
            }
            else if (screen == SCR_STAKEOUT)
            {
                if ((stake_state == 0) && (sweep_state == 1))
                {
                    spook_tone_(220U, 120U);   /* still calibrating: a hunt waits until that's done */
                }
                else if (stake_state == 0)
                {
                    stake_state = 1;
                    stake_no_wifi = false;
                    hunt_report = false;
                    spook_tone_(880U, 60U);
                }
                else
                {
                    if (stake_state == 3)
                    {
                        spook_hunt_close_();   /* the hunt's files are finished: every hunt is kept */
                        hunt_report = true;    /* straight to its results */
                        have_results = true;
                        results_page = 0;
                        spook_tone_(1400U, 30U);
                    }
                    stake_state = 0;      /* stop watching */
                    stake_no_wifi = false;
                    question = -1;
                    if (s_sweeping && (sweep_state != 1))
                    {
                        portENTER_CRITICAL(&s_lock);
                        s_sweeping = false;
                        s_baseline_set = true;
                        portEXIT_CRITICAL(&s_lock);
                    }
                }
            }
            else if ((screen == SCR_SPIRIT) && s_sb_gave_up)
            {
                s_sb_gave_up = false;   /* RETRY: five more tries */
                s_sb_fails = 0;
            }
            else if (screen == SCR_SPIRIT)
            {
                sb_dir = (sb_dir + 1) % 3;   /* forward -> reverse -> mute */
            }
            else if (screen == SCR_CLOCK)
            {
                spook_clock_set_(clk_h, clk_m);   /* DONE */
                clk_field = 0;
                clock_leave = true;
                spook_tone_(1568U, 60U);
            }
            else if ((screen == SCR_SWEEP) && cal_done)
            {
                /* ALL SET: on to the tool that was waiting (or back to the list after CALIBRATE) */
                cal_done = false;
                (void)memcpy(s_slide_from, poom_arduboy_get_buffer(), SPOOK_SLIDE_BYTES);
                slide_start = frame;
                slide_dir = 1;
                if ((cal_for >= 0) && (cal_for != LI_CAL))
                {
                    menu_sel = cal_for;
                    screen = s_items[cal_for].screen;
                    const int card = s_items[cal_for].card;
                    howto_tool = ((card >= 0) && ((howto_seen & (1U << card)) == 0U)) ? card : -1;
                }
                else
                {
                    in_menu = true;
                    menu_sel = LI_CAL;
                }
                cal_for = -1;
                spook_tone_(1400U, 20U);
            }
            else if ((screen == SCR_SWEEP) && (sweep_state != 1))
            {
                /* START / REDO: a tool's one minute, or CALIBRATE's full three */
                cal_quick = (cal_for >= 0) && (cal_for != LI_CAL);
                sweep_request = true;
            }
            else if (screen == SCR_DISTURB)
            {
                if ((dist_state == 3))
                {
                    spook_csi_worker_cancel_wait_();
                    s_csi_fail = 1;
                    dist_state = 2;
                }
                else if ((dist_state == 1) && (s_csi != NULL))
                {
                    poom_wifi_csi_recalibrate(s_csi);
                }
                else if (dist_state == 2)
                {
                    dist_state = 0;   /* look for Wi-Fi again */
                }
            }
            else if (screen == SCR_MOTION)
            {
                if (trap_armed)
                {
                    trap_armed = false;
                    trap_tripped = false;
                }
                else
                {
                    trap_armed = true;
                    trap_tripped = false;
                    trap_arm_at_us = now + 3000000LL;
                    spook_tone_(1200U, 40U);
                }
            }
            else if (screen == SCR_EMF)
            {
                emf = 0.0f;   /* re-zero the meter */
                temp_base = temp_fast;
            }
        }

        /* ---- sensors ---- */
        portENTER_CRITICAL(&s_lock);
        const float kick = s_ble_kick;
        const float known_jump = s_known_jump;
        const uint16_t arrivals = s_arrivals;
        s_ble_kick = 0.0f;
        s_known_jump = 0.0f;
        s_arrivals = 0;
        portEXIT_CRITICAL(&s_lock);

        /* ---- calibrating: when the app opens, and whenever A is pressed on the CALIBRATING screen ---- */
        if (sweep_request && (sweep_state != 1))
        {
            /* forget everything heard so far and listen to the empty room */
            portENTER_CRITICAL(&s_lock);
            (void)memset(s_dev, 0, sizeof(*s_dev) * SPOOK_MAX_DEV);
            s_sweeping = true;
            s_baseline_set = false;
            portEXIT_CRITICAL(&s_lock);
            sweep_state = 1;
            (void)memset(s_wifi_ch, 0, sizeof(*s_wifi_ch));
            (void)memset(s_zb_ch, 0, sizeof(*s_zb_ch));
            wifi_first = true;
            zb_first = true;
            sweep_wifi = 0.0f;
            sweep_zb = 0.0f;
            sweep_start_us = now;
            sweep_end_us = now + (cal_quick ? SPOOK_QUICK_CAL_US : SPOOK_CAL_US);
            cal_done = false;
            vib_floor = 0.0f;
            s_ed_have_base = false;   /* radio energy: learn the room again from scratch */
            phase = RADIO_BLE;
            (void)spook_radio_start_(RADIO_BLE);
            phase_end_us = now + SPOOK_PHASE_BLE_US;
            spook_tone_(880U, 60U);
        }
        sweep_request = false;

        /* ---- radios ---- */
        float radio_kick = 0.0f;
        float radio_ev = 0.0f;              /* evidence for the presence engine from the radios */
        /* During a hunt the radio is shared: about 2.5 minutes of Wi-Fi field sensing, then a
           40-second round of Bluetooth, Wi-Fi, Zigbee and the energy sweep, over and over. The
           watch opens with a round, so every radio learns the empty room. */
        if ((stake_state == 3) && !stake_no_wifi && (now >= hunt_phase_until_us))
        {
            hunt_radio_phase = !hunt_radio_phase;
            if (hunt_radio_phase)
            {
                spook_radio_stop_();
                dist_state = 0;
                phase = RADIO_ED;          /* the round starts with Bluetooth */
                phase_end_us = now;
                /* the opening round is longer, so every radio hears the gear that only wakes now
                   and then while the room is empty; later rounds are 40 seconds */
                hunt_phase_until_us = now + ((now < learn_end_us) ? (SPOOK_CAL_US - 60000000LL) : 40000000LL);
            }
            else
            {
                hunt_phase_until_us = now + 150000000LL;
            }
        }
        if (stake_state != 3)
        {
            hunt_radio_phase = false;
        }
        const bool hunt_field = (stake_state >= 1) && !stake_no_wifi && !hunt_radio_phase;
        if ((stake_state == 3) && stake_no_wifi && !hunt_radio_phase && (now >= wifi_recheck_us))
        {
            /* A temporary quiet AP or a phone hotspot should not permanently disable the field
               sensor. Retry periodically without blocking the input task. */
            wifi_recheck_us = now + 180000000LL;
            wifi_rechecking = true;
            stake_no_wifi = false;
            dist_state = 0;
        }
        const bool want_csi = hunt_field || ((screen == SCR_DISTURB) && !in_menu && (howto_tool < 0) &&
                                             !((stake_state == 3) && hunt_radio_phase));
        if (want_csi)
        {
            /* the disturbance detector needs the Wi-Fi radio to itself */
            if (dist_state == 0)
            {
                poom_arduboy_clear();
                spook_header_((screen == SCR_STAKEOUT) ? "HUNT" : "WI-FI FIELD");
                spook_page_dot_((int)screen);
                spook_draw_disturb_(3, &csi_st, 0, 0, &sense);
                spook_header_finish_();
                poom_arduboy_display();
                s_csi_recheck = wifi_rechecking;
                dist_state = spook_csi_worker_start_() ? 3 : 2;
                if (dist_state == 2)
                {
                    s_csi_recheck = false;
                    wifi_rechecking = false;
                }
                csi_started_us = now;
                csi_weak_since_us = 0;
                spook_breath_reset_();
                if ((dist_state == 2) && (stake_state >= 1) && (screen != SCR_DISTURB))
                {
                    stake_no_wifi = true;   /* no Wi-Fi to watch: the stakeout uses the radio round instead */
                }
            }
            if (dist_state == 3)
            {
                int result = 0;
                if (spook_csi_worker_take_(&result, &ap_rssi, &ap_ch))
                {
                    dist_state = (result == 1) ? 1 : ((result == 3) ? 0 : 2);
                    if (result == 1)
                    {
                        stake_no_wifi = false;
                        if (wifi_rechecking || s_csi_phone)
                        {
                            spook_log_(EV_NOTE, s_csi_phone ? "PHONE WIFI" : "WIFI BACK");
                        }
                    }
                    else if ((result == 2) && (stake_state >= 1))
                    {
                        stake_no_wifi = true;
                    }
                    s_csi_recheck = false;
                    wifi_rechecking = false;
                    csi_started_us = now;
                    csi_weak_since_us = 0;
                    spook_breath_reset_();
                }
            }
            if ((dist_state == 1) && (s_csi != NULL))
            {
                poom_wifi_csi_poll(s_csi, &csi_st);
                if (csi_st.calibrated)
                {
                    spook_breath_push_((float)csi_st.amplitude);
                }
                spook_sense_(&csi_st, breath_bpm, &sense);
                if (csi_st.calibrated && (stake_state != 1))
                {
                    /* what RuvSense would call it, into the evidence log (each kind at most every 20 s) */
                    if ((sense.act >= ACT_STILL) && ((sense.act != act_logged) || (now > act_ready_us)) && (now > disturb_ready_us))
                    {
                        spook_log_(EV_DISTURB, (sense.act == ACT_WALK) ? "WALKING" : (sense.act == ACT_SHIFT) ? "SHIFTING" : "STILL ONE");
                        act_logged = sense.act;
                        act_ready_us = now + 20000000LL;
                        disturb_ready_us = now + 8000000LL;
                    }
                    if (sense.act == ACT_STILL)
                    {
                        radio_ev += 0.012f;   /* someone motionless: slow, steady evidence */
                    }
                    if (sense.thud && (now > thud_ready_us))
                    {
                        spook_log_(EV_JOLT, "THUD+STILL");
                        radio_ev += 1.5f;
                        radio_kick += 3.0f;
                        thud_ready_us = now + 30000000LL;
                    }
                }
                /* a poor picture: move to the next-strongest Wi-Fi (RuView's other illuminators) */
                const bool weak = (csi_st.calibrated && (csi_st.state == POOM_CSI_INSUFFICIENT)) ||
                                  (!csi_st.calibrated && ((now - csi_started_us) > 90000000LL));
                csi_weak_since_us = weak ? ((csi_weak_since_us == 0) ? now : csi_weak_since_us) : 0;
                if ((csi_weak_since_us != 0) && ((now - csi_weak_since_us) > 20000000LL))
                {
                    s_csi_pick++;
                    spook_radio_stop_();
                    dist_state = 0;
                    spook_log_(EV_SIGNAL, "NEW WIFI");
                }
                if (csi_st.calibrated && (csi_st.state == POOM_CSI_MOTION))
                {
                    radio_ev += 0.06f;   /* sustained movement for ~5 s reaches the alarm line */
                    radio_kick += (float)csi_st.score / 20.0f;
                    disturbed_until_us = now + 1500000LL;
                }
                else if (csi_st.calibrated && (csi_st.state == POOM_CSI_POSSIBLE))
                {
                    radio_ev += 0.024f;  /* on its own this levels off around 60% */
                    radio_kick += (float)csi_st.score / 40.0f;
                }
            }
        }
        else if ((screen == SCR_RFSWEEP) && !in_menu)
        {
            /* the radio energy sweep needs the Zigbee radio to itself */
            if (s_radio != RADIO_ED)
            {
                spook_radio_stop_();
                sb_radio = false;
                dist_state = 0;
                (void)spook_radio_start_(RADIO_ED);
            }
            phase = RADIO_ED;
            phase_end_us = now + SPOOK_PHASE_ED_US;   /* back to the round as soon as you leave */
        }
        else if ((screen == SCR_SPIRIT) && !in_menu)
        {
#define sb_retry_us (s_session->spirit_retry_us)
            if (((s_radio != RADIO_WIFI) || !sb_radio) && (now >= sb_retry_us) && !s_sb_gave_up)
            {
                sb_retry_us = now + 1000000LL;   /* if it won't start, try again in a second */
                spook_radio_stop_();
                dist_state = 0;
                if (s_sb_fails > 0)
                {
                    /* the last try failed: clear out anything half-started before the next */
                    (void)poom_scanner_core_stop();
                    (void)poom_wifi_ctrl_deinit();
                    (void)poom_wifi_scanner_clear_ap_records();
                    vTaskDelay(pdMS_TO_TICKS(250));
                }
                sb_radio = spook_radio_start_(RADIO_WIFI);
                if (sb_radio)
                {
                    s_sb_fails = 0;
                    if (s_sb_hist == NULL)
                    {
                        /* The table belongs to the session block; activate it only after the radio starts. */
                        s_sb_hist = s_session->sb_hist;
                        (void)memset(s_sb_hist, 0, sizeof(s_session->sb_hist));
                        s_sb_hist_total = 0.0f;
                    }
                }
                else if (++s_sb_fails >= SPOOK_SB_MAX_TRIES)
                {
                    /* about 5 seconds of trying: stop and say so, rather than sit on STARTING */
                    s_sb_gave_up = true;
                    s_sb_fail_kb = (int)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024U);
                    s_sb_fail_code = (int)s_radio_last_err;
                    (void)poom_scanner_core_stop();
                    (void)poom_wifi_ctrl_deinit();
                }
                spook_sb_lp_seed_();
                sb_idx = 0;
                spook_sb_dec_reset_(&sbd);
                sb_next_step_us = now;
                sb_count_at_step = 0;
            }
#define st (s_session->spirit_wifi_stats)
            if (sb_radio && (now >= sb_next_step_us))
            {
                if (poom_scanner_core_get_wifi_stats(&st) && (st.channel_count > 0U))
                {
                    const int cnt = (st.channel_count < POOM_SCANNER_CORE_WIFI_CH_COUNT) ? (int)st.channel_count : SPOOK_CH_MAX;
                    /* what came through on the step that just ended */
                    const int prev = (sb_idx < cnt) ? sb_idx : 0;
                    const uint32_t c_now = st.packet_count[prev];
                    uint32_t got = (c_now >= sb_count_at_step) ? (c_now - sb_count_at_step) : 0U;
                    if (s_baseline_set && (prev < SPOOK_CH_MAX))
                    {
                        /* the room's normal chatter on this channel is calibrated out */
                        const float expected = s_wifi_ch->base[prev] * (float)s_sweep_ms[sb_speed] / 1000.0f * 1.5f + 1.0f;
                        got = ((float)got > expected) ? got : 0U;
                    }
                    const int lvl = spook_sb_burst_lvl_(got);
                    sb_trace[sb_trace_head] = (uint8_t)((got == 0U) ? (int)(esp_random() % 3U) : ((lvl < 3) ? 3 : lvl));
                    sb_trace_head = (sb_trace_head + 1) % SPOOK_SB_TRACE;
                    const int step_ms = s_sweep_ms[sb_speed];
                    if (got > 0U)
                    {
                        /* a transmission broke through: it "speaks" for most of the next step, its
                           pitch set by how big the burst was, in the range of a voice */
                        sb_voice_ticks = (step_ms * 3 / 4) / (int)SPOOK_TICK_MS;
                        sb_voice_ticks = (sb_voice_ticks < 1) ? 1 : sb_voice_ticks;
                        sb_voice_f = 140U + (uint32_t)lvl * 16U;
                        radio_kick += 0.05f * (float)lvl;
                    }
                    spook_sb_dial_feed_(&sbd, prev, lvl, spook_sb_loud_(st.rssi_max_dbm[prev]), cnt);
                    /* move to the next channel, forward or backward */
                    sb_idx = (sb_dir == 1) ? ((sb_idx - 1 + cnt) % cnt) : ((sb_idx + 1) % cnt);
                    sb_light_pos = (cnt > 1) ? (float)sb_idx / (float)(cnt - 1) : 0.0f;
                    sb_ch = st.channels[sb_idx];
                    (void)poom_scanner_core_wifi_focus_channel(sb_ch);
                    sb_count_at_step = st.packet_count[sb_idx];
                    sb_step_start_us = now;
                    sb_next_step_us = now + (int64_t)step_ms * 1000LL;
                    wifi_count_for_draw = cnt;
                }
                else
                {
                    sb_next_step_us = now + 100000LL;
                }
            }
        }
#undef sb_retry_us
#undef st
        else
        {
            s_sb_fails = 0;          /* a fresh start next time the spirit box opens */
            s_sb_gave_up = false;
            spook_sb_hist_free_();   /* its letter table goes back the moment you leave */
            if (sb_radio)
            {
                /* left the spirit box: hand the radio back to the round */
                spook_radio_stop_();
                sb_radio = false;
                phase = RADIO_BLE;
                (void)spook_radio_start_(RADIO_BLE);
                phase_end_us = now + SPOOK_PHASE_BLE_US;
            }
            if ((s_radio == RADIO_CSI) || (dist_state != 0))
            {
                /* left the disturbance screen: hand the radio back to the round */
                spook_radio_stop_();
                dist_state = 0;
                phase = RADIO_BLE;
                (void)spook_radio_start_(RADIO_BLE);
                phase_end_us = now + SPOOK_PHASE_BLE_US;
            }
            if (now >= phase_end_us)
            {
                phase = (phase == RADIO_BLE) ? RADIO_WIFI : ((phase == RADIO_WIFI) ? RADIO_ZB :
                        ((phase == RADIO_ZB) ? RADIO_ED : RADIO_BLE));
                (void)spook_radio_start_(phase);
                phase_end_us = now + ((phase == RADIO_BLE) ? SPOOK_PHASE_BLE_US :
                                      (phase == RADIO_WIFI) ? SPOOK_PHASE_WIFI_US :
                                      (phase == RADIO_ZB) ? SPOOK_PHASE_ZB_US : SPOOK_PHASE_ED_US);
                phase_pkts_prev = 0U;
                last_poll_us = now;
            }
            if (((s_radio == RADIO_WIFI) || (s_radio == RADIO_ZB)) && ((now - last_poll_us) >= 500000LL))
            {
                const bool is_wifi = (s_radio == RADIO_WIFI);
                spook_chans_t *ch = is_wifi ? s_wifi_ch : s_zb_ch;
                bool *first = is_wifi ? &wifi_first : &zb_first;
                const float dt = (float)(now - last_poll_us) / 1000000.0f;
                const bool learning = (sweep_state == 1) || ((stake_state == 3) && (now < learn_end_us));
                int rssi_max = -127;
                /* the scanner restarts its counters every time the radio takes its turn */
                if (phase_pkts_prev == 0U)
                {
                    *first = true;
                }
                const float excess = spook_channels_poll_(ch, *first, dt, learning, s_baseline_set, &rssi_max);
                if (is_wifi)
                {
                    wifi_excess = excess;
                }
                else
                {
                    zb_excess = excess;
                }
                *first = false;
                phase_pkts_prev = 1U;
                last_poll_us = now;
                const float total = spook_channels_total_(ch);
                if (is_wifi)
                {
                    wifi_rssi = rssi_max;
                    wifi_rate = total;
                }
                else
                {
                    zb_rate = total;
                }
                if (s_baseline_set && !learning && (excess > 0.0f))
                {
                    /* only the channels louder than the calibrated room count */
                    radio_ev += 0.4f + excess * 0.02f;
                    radio_kick += excess * 0.03f + 0.5f;
                    if (now > signal_ready_us)
                    {
                        spook_log_(EV_SIGNAL, is_wifi ? "WIFI BURST" : "ZIGBEE");
                        signal_ready_us = now + 8000000LL;
                    }
                }
                if (sweep_state == 1)
                {
                    if (is_wifi)
                    {
                        sweep_wifi = (total > sweep_wifi) ? total : sweep_wifi;
                    }
                    else
                    {
                        sweep_zb = (total > sweep_zb) ? total : sweep_zb;
                    }
                }
            }
        }
        /* ---- radio energy sweep: one pass per tick while it has the radio ---- */
        if (s_radio == RADIO_ED)
        {
            spook_ed_pass_();
            const bool learning = (sweep_state == 1) || ((stake_state == 3) && (now < learn_end_us));
            int spike_ch = -1;
            const int over = spook_ed_judge_(learning, s_baseline_set, &spike_ch);
            if (s_baseline_set && !learning && (over >= SPOOK_ED_SPIKE_DB))
            {
                radio_ev += 0.3f + (float)(over - SPOOK_ED_SPIKE_DB) * 0.05f;
                radio_kick += (float)over * 0.08f;
                if (now > ed_ready_us)
                {
                    char t[14];
                    (void)snprintf(t, sizeof(t), "CH%d +%ddB", spike_ch, over);
                    spook_log_(EV_RFSPIKE, t);
                    ed_ready_us = now + 6000000LL;
                }
            }
        }
        else
        {
            s_ed_excess = 0;
        }

        if (sweep_state == 1)
        {
            const int left = (int)((sweep_end_us - now + 999999LL) / 1000000LL);
            if ((left <= 10) && (left > 0) && (left != last_cal_tick))
            {
                spook_tone_(1100U, 25U);
            }
            last_cal_tick = left;
        }
        if ((sweep_state == 1) && (now >= sweep_end_us))
        {
            /* the sweep is done: what's still on is the room's normal, everything new is suspect */
            sweep_bt = spook_count_known_();
            wifi_base = sweep_wifi;
            zb_base = sweep_zb;
            portENTER_CRITICAL(&s_lock);
            s_sweeping = false;
            s_baseline_set = true;
            portEXIT_CRITICAL(&s_lock);
            sweep_state = 2;
            emf = 0.0f;
            cal_done = (cal_for >= 0) && (screen == SCR_SWEEP) && !in_menu;   /* ALL SET: pick POOM up */
            temp_base = temp_fast;   /* the room's temperature right now is "normal" */
            spook_cal_done_sound_();
        }

        /* ---- stakeout ---- */
        if ((stake_state == 1) && ((dist_state != 0) || stake_no_wifi))
        {
            stake_state = 2;
            countdown_end_us = now + SPOOK_COUNTDOWN_US;
        }
        if (stake_state == 2)
        {
            if (now >= countdown_end_us)
            {
                /* the watch begins: everything already here becomes part of the room */
                stake_state = 3;
                watch_start_us = now;
                spook_hunt_open_();
                s_button_us = now;
                learn_end_us = now + SPOOK_CAL_US + 20000000LL;   /* a radio round, then the field's own calibration */
                hunt_radio_phase = false;
                hunt_phase_until_us = now;   /* switches to the radio round straight away */
                portENTER_CRITICAL(&s_lock);
                for (int i = 0; i < SPOOK_MAX_DEV; ++i)
                {
                    s_dev[i].known = s_dev[i].used;
                }
                s_sweeping = true;
                s_baseline_set = false;
                portEXIT_CRITICAL(&s_lock);
                (void)memset(s_wifi_ch, 0, sizeof(*s_wifi_ch));
                (void)memset(s_zb_ch, 0, sizeof(*s_zb_ch));
                wifi_first = true;
                zb_first = true;
                vib_floor = 0.0f;          /* the shake of the room with you gone, not your hand */
                s_ed_have_base = false;
                belief_l = prior_l;
                next_question_us = now + 45000000LL;
                question = -1;
                quiet_on = false;
                quiet_at_us = 0;
                quiet_until_us = 0;
                last_question = -1;
                spook_breath_reset_();   /* the field calibrates fresh when its turn comes, with you gone */
                spook_tone_(392U, 400U);
            }
        }
        if ((stake_state == 3) && s_sweeping && (now >= learn_end_us) && (sweep_state != 1))
        {
            portENTER_CRITICAL(&s_lock);
            s_sweeping = false;
            s_baseline_set = true;
            portEXIT_CRITICAL(&s_lock);
        }

        /* SD writes are best-effort while the sensors continue running. Report a transition once
           and periodically remount after a pulled card instead of leaving the hunt silently bad. */
        if ((s_hunt_path[0] != '\0') && (s_save_err != s_save_seen))
        {
            const uint8_t err = s_save_err;
            s_save_seen = err;
            if (err == 1U)
            {
                spook_log_(EV_NOTE, "SD FULL");
            }
            else if (err == 2U)
            {
                spook_log_(EV_NOTE, "SD OUT");
                s_save_retry_us = now + 15000000LL;
            }
            else
            {
                spook_log_(EV_NOTE, "SD SAVING");
            }
        }
        if ((s_save_err == 2U) && (now >= s_save_retry_us))
        {
            s_save_retry_us = now + 15000000LL;
            sd_card_begin();
            if (sd_card_is_mounted() || (sd_card_mount() == ESP_OK))
            {
                s_save_err = 0U;
                s_save_seen = 2U;
            }
        }

        /* ---- breathing (only while the Wi-Fi field is being watched) ---- */
        if ((s_radio == RADIO_CSI) && csi_st.calibrated)
        {
            if ((frame % 20U) == 0U)
            {
                const int b = spook_breath_bpm_();
                if ((b > 0) && (breath_last > 0) && (abs(b - breath_last) <= 3))
                {
                    breath_hits++;
                }
                else if (b == 0)
                {
                    breath_hits = 0;
                }
                breath_last = b;
                breath_bpm = (breath_hits >= 2) ? b : 0;
                if ((breath_bpm > 0) && (now > breath_log_ready_us))
                {
                    char t[14];
                    (void)snprintf(t, sizeof(t), "%d/MIN", breath_bpm);
                    spook_log_(EV_BREATH, t);
                    breath_log_ready_us = now + 30000000LL;
                }
            }
        }
        else
        {
            breath_bpm = 0;
            breath_hits = 0;
            breath_last = 0;
        }

        const int n = spook_snapshot_(s_dev_snapshot, SPOOK_MAX_DEV, now);
        int nearest = -127;
        float near_m = 1.0e9f, near_lo = -1.0f, near_hi = -1.0f;
        for (int i = 0; i < n; ++i)
        {
            const float r = spook_dev_rssi_(&s_dev_snapshot[i]);
            if ((int)r > nearest)
            {
                nearest = (int)r;
            }
            float lo, hi;
            const float m = spook_dev_m_(&s_dev_snapshot[i], &lo, &hi);
            if (m < near_m)
            {
                near_m = m;
                near_lo = lo;
                near_hi = hi;
            }
        }

        float jolt = 0.0f;
        if (imu_ok)
        {
            poom_imu_data_t d;
            if (poom_imu_stream_read_data(&d))
            {
                imu_last_us = now;
                if (imu_lost)
                {
                    SPOOK_PRINT(SPOOK_TAG, "motion recovered");
                    s_no_motion = false;
                    imu_lost = false;
                }
                const float g = sqrtf(d.acceleration_mg[0] * d.acceleration_mg[0] +
                                      d.acceleration_mg[1] * d.acceleration_mg[1] +
                                      d.acceleration_mg[2] * d.acceleration_mg[2]);
                jolt = fabsf(g - 1000.0f);
                /* vibration: how much the acceleration changed over 50 ms, plus how fast the POOM
                   is turning. Every reading the chip kept since the last tick is checked; if its
                   memory can't be read, the change since the last tick is used instead. */
                float da = 0.0f;
                float fifo_jolt = 0.0f;
                spook_motion_t motion = {0};
                if (spook_fifo_poll_(&da, &fifo_jolt, &motion) > 0)
                {
                    jolt = (fifo_jolt > jolt) ? fifo_jolt : jolt;
                }
                else if (have_prev_a)
                {
                    for (int k = 0; k < 3; ++k)
                    {
                        da += fabsf(d.acceleration_mg[k] - prev_a[k]);
                    }
                }
                for (int k = 0; k < 3; ++k)
                {
                    prev_a[k] = d.acceleration_mg[k];
                }
                have_prev_a = true;
                const float spin = (fabsf(d.angular_rate_mdps[0]) + fabsf(d.angular_rate_mdps[1]) +
                                    fabsf(d.angular_rate_mdps[2])) / 1000.0f;   /* degrees per second */
                const float raw = (now < s_self_noise_until_us) ? 0.0f : (da + ((spin > 3.0f) ? (spin - 3.0f) * 4.0f : 0.0f));
                vib = (raw > vib) ? raw : (vib * 0.8f + raw * 0.2f);
                /* handled? A tilt of more than about 10 degrees from where it was resting, or
                   shaking that lasts more than 0.4 s. A single knock is neither. */
                bool handled = false;
                const float an = sqrtf(d.acceleration_mg[0] * d.acceleration_mg[0] + d.acceleration_mg[1] * d.acceleration_mg[1] +
                                       d.acceleration_mg[2] * d.acceleration_mg[2]);
                const float rn = sqrtf(rest_a[0] * rest_a[0] + rest_a[1] * rest_a[1] + rest_a[2] * rest_a[2]);
                if (have_rest && (an > 1.0f) && (rn > 1.0f))
                {
                    const float c = (d.acceleration_mg[0] * rest_a[0] + d.acceleration_mg[1] * rest_a[1] +
                                     d.acceleration_mg[2] * rest_a[2]) / (an * rn);
                    handled = (c < 0.985f);
                }
                move_ticks = (vib > move_thr) ? move_ticks + 1 : 0;
                handled = handled || (move_ticks >= 8) || (motion.turned >= SPOOK_TURN_DEG);
                if (!have_rest || handled)
                {
                    for (int k = 0; k < 3; ++k)
                    {
                        rest_a[k] = d.acceleration_mg[k];
                    }
                    have_rest = true;
                }
                else if (vib < move_thr)
                {
                    for (int k = 0; k < 3; ++k)
                    {
                        rest_a[k] = rest_a[k] * 0.98f + d.acceleration_mg[k] * 0.02f;
                    }
                }
                if (handled)
                {
                    s_handled_us = now;
                    temp_hist_n = 0;   /* readings from a warm hand don't count */
                }
                if ((motion.turned >= SPOOK_TURN_DEG) && (now >= turn_ready_us) &&
                    ((now - s_start_us) > 5000000LL))
                {
                    char t[14];
                    const int deg = (motion.turned > 99.0f) ? 99 : (int)(motion.turned + 0.5f);
                    (void)snprintf(t, sizeof(t), "%s %d", motion.yaw ? "TURN" : "TILT", deg);
                    spook_log_(EV_TURN, t);
                    spook_lights_ripple_(2U);
                    turn_ready_us = now + 5000000LL;
                }
                if (motion.steps && (now >= steps_ready_us) && ((now - s_handled_us) > 3000000LL))
                {
                    spook_log_(EV_STEPS, "FOOTSTEPS");
                    spook_lights_ripple_(1U);
                    human_sign_us[3] = now;
                    steps_ready_us = now + 6000000LL;
                }

                temp_c = d.temperature_degC;
                if (!temp_ok)
                {
                    temp_base = temp_c;
                    temp_fast = temp_c;
                    temp_ok = true;
                }
                temp_fast = temp_fast * 0.8f + temp_c * 0.2f;
                temp_base = temp_base * 0.999f + temp_fast * 0.001f;   /* only for display and the case file */
                s_temp_state = (now < s_temp_settle_end_us) ? 0 : (((now - s_handled_us) < SPOOK_TEMP_STILL_US) ? 1 : 2);
                if (s_temp_state != 2)
                {
                    temp_hist_n = 0;
                }
                else if (now >= temp_next_s_us)
                {
                    /* one reading a second, lying still */
                    if (temp_hist_n == SPOOK_TEMP_HIST)
                    {
                        (void)memmove(&s_temp_hist[0], &s_temp_hist[1], sizeof(s_temp_hist[0]) * (SPOOK_TEMP_HIST - 1));
                        temp_hist_n--;
                    }
                    s_temp_hist[temp_hist_n++] = (int16_t)lroundf(temp_fast * 100.0f);
                    temp_next_s_us = now + 1000000LL;
                    /* the POOM's own warm-up (or cool-down): the straight-line trend of everything
                       before the last minute, once there are 2 minutes or more. Its share of the
                       last minute's change is taken out, so only a real, quicker change counts. */
                    temp_drift = 0.0f;
                    const int fit_n = temp_hist_n - SPOOK_TEMP_WINDOW_S;
                    if (fit_n >= 60)
                    {
                        const float tm = (float)(fit_n - 1) * 0.5f;
                        float sxy = 0.0f, sxx = 0.0f, mean = 0.0f;
                        for (int i = 0; i < fit_n; ++i)
                        {
                            mean += (float)s_temp_hist[i];
                        }
                        mean /= (float)fit_n;
                        for (int i = 0; i < fit_n; ++i)
                        {
                            const float t = (float)i - tm;
                            sxy += t * ((float)s_temp_hist[i] - mean);
                            sxx += t * t;
                        }
                        temp_drift = (sxx > 0.0f) ? (sxy / sxx) * 60.0f / 100.0f : 0.0f;   /* C a minute */
                        temp_drift = (temp_drift > 1.0f) ? 1.0f : ((temp_drift < -1.0f) ? -1.0f : temp_drift);
                    }
                }
                /* the change over the last minute; held at the start of an alarm so a cold spot
                   keeps alarming until the temperature really comes back */
                if (temp_alarm)
                {
                    s_temp_dev = temp_fast - temp_alarm_ref;
                }
                else if ((s_temp_state == 2) && (temp_hist_n > SPOOK_TEMP_WINDOW_S))
                {
                    s_temp_dev = temp_fast - (float)s_temp_hist[temp_hist_n - 1 - SPOOK_TEMP_WINDOW_S] / 100.0f - temp_drift;
                }
                else
                {
                    s_temp_dev = 0.0f;
                }
                (void)temp_noise;
            }
        }

        if (imu_ok && !imu_lost && ((now - imu_last_us) > 2000000LL))
        {
            imu_lost = true;
            s_no_motion = true;
            s_tap_ok = false;
            s_fifo_ok = false;
            SPOOK_PRINT(SPOOK_TAG, "motion read timeout");
            spook_log_(EV_NOTE, "MOTION GONE");
            imu_retry_us = now + 5000000LL;
        }
        if (imu_lost && (now >= imu_retry_us))
        {
            imu_retry_us = now + 5000000LL;
            if (poom_imu_stream_try_init())
            {
                imu_ok = true;
                s_tap_ok = spook_tap_setup_();
                s_fifo_ok = spook_fifo_setup_();
                imu_last_us = now;
                imu_lost = false;
                s_no_motion = false;
                spook_log_(EV_NOTE, "MOTION BACK");
                SPOOK_PRINT(SPOOK_TAG, "motion retry ok fifo=%d", s_fifo_ok);
            }
        }

        /* ---- knocks: only while the POOM has been lying still for a few seconds ---- */
        if (s_tap_ok && spook_tap_read_() && ((now - s_handled_us) > 5000000LL) && ((now - s_button_us) > 1000000LL) &&
            (now >= s_self_noise_until_us))   /* (read first, so the chip's latch clears either way) */
        {
            if ((now - knock_last_us) > SPOOK_KNOCK_GAP_US)
            {
                knock_group = 0;
                knock_first_us = now;
            }
            knock_group++;
            knock_last_us = now;
            knock_glow_until_us = now + 1200000LL;
            spook_lights_ripple_(6U);   /* a violet ripple out from the middle */
            spook_tone_(160U + (uint32_t)knock_group * 25U, 18U);   /* a soft wooden "tock" for each one felt */
        }
        if ((knock_group > 0) && ((now - knock_last_us) > SPOOK_KNOCK_GAP_US) && (s_button_us > (knock_first_us - 1000000LL)))
        {
            knock_group = 0;   /* a button was pressed around then: those taps were fingers, not knocks */
            knock_glow_until_us = 0;
        }
        if ((knock_group > 0) && ((now - knock_last_us) > SPOOK_KNOCK_GAP_US))
        {
            s_knocks_total += knock_group;
            char t[14];
            (void)snprintf(t, sizeof(t), "KNOCK x%d", knock_group);
            spook_log_(EV_KNOCK, t);
            knock_ev += 1.0f + 0.4f * (float)knock_group;
            if (question >= 0)
            {
                spook_log_(EV_ANSWER, t);   /* it answered the question with knocks */
                knock_ev += 2.0f;
                question = -1;
            }
            knock_group = 0;
        }

        /* ---- activity -> EMF ---- */
        float target = radio_kick + kick * 0.12f + (float)arrivals * 2.0f;
        if (stake_state == 3)
        {
            target += ((jolt > 250.0f) ? (jolt - 250.0f) / 200.0f : 0.0f) + ((vib > 30.0f) ? (vib - 30.0f) / 120.0f : 0.0f);
        }
        if (temp_ok && (fabsf(s_temp_dev) > s_temp_thr))
        {
            target += (fabsf(s_temp_dev) - s_temp_thr) * 4.0f + 0.5f;   /* a cold or hot spot */
        }
        if (!s_baseline_set)
        {
            target = 0.0f;   /* until the room is calibrated, it reads zero */
        }
        if (target > 5.5f)
        {
            target = 5.5f;
        }
        /* the needle jumps up fast and falls back slowly */
        if (target > emf)
        {
            emf = emf * 0.4f + target * 0.6f;
        }
        else
        {
            emf = emf * 0.93f + target * 0.07f;
        }
        lamps = (int)(emf + 0.15f);
        lamps = (lamps > 5) ? 5 : lamps;

        /* ---- evidence ---- */
        if ((lamps >= 5) && (now > emf5_ready_us))
        {
            spook_log_(EV_EMF5, "LEVEL 5");
            emf5_ready_us = now + 8000000LL;
        }
        if ((arrivals > 0) && (now > arrival_ready_us) && ((now - s_start_us) > 8000000LL))
        {
            arrival_ready_us = now + 6000000LL;
            char t[14];
            (void)snprintf(t, sizeof(t), "%u CAME IN", (unsigned)arrivals);
            spook_log_(s_baseline_set ? EV_SIGNAL : EV_ARRIVAL, s_baseline_set ? "NEW BT" : t);
        }
        /* while calibrating, learn how much the place shakes on its own (a fridge, a fan, a road) */
        if ((sweep_state == 1) || ((stake_state == 3) && (now < learn_end_us)))
        {
            /* a slowly-fading peak of the background shake; a single big bump (over 40) is ignored */
            /* only while it's lying still: a hand's tremor isn't the room's */
            if ((now - s_handled_us) > 3000000LL)
            {
                const float v = (vib > 40.0f) ? 0.0f : vib;
                vib_floor = (v > vib_floor * 0.995f) ? v : vib_floor * 0.995f;
            }
        }
        else
        {
            move_thr = (vib_floor * 2.5f > 12.0f) ? vib_floor * 2.5f : 12.0f;
        }
        if ((stake_state == 3) && (now >= learn_end_us) && ((now - s_handled_us) > 3000000LL))
        {
            hum_vib = hum_vib * 0.995f + vib * 0.005f;
            if ((hum_vib > 20.0f) && (vib > hum_vib * 2.5f) && (now >= hum_ready_us))
            {
                spook_log_(EV_VIBE, "STEADY HUM");
                hum_ready_us = now + 60000000LL;
            }
        }
        /* the seismograph: one column per tick, scaled so a light tap shows and a shake fills it */
        {
            float h = (vib < 4.0f) ? 0.0f : sqrtf(vib - 4.0f) * 1.4f;
            trace[trace_head] = (uint8_t)((h > 15.0f) ? 15.0f : h);
            trace_head = (trace_head + 1) % (int)sizeof(trace);
        }
        if (vib > 25.0f)
        {
            moving_until_us = now + 1500000LL;
        }
        if (trap_armed && (now > trap_arm_at_us) && !trap_tripped && (vib > move_thr))
        {
            trap_tripped = true;
            spook_log_(EV_TRAP, "TRIPPED");
            next_alarm_us = now;
        }
        if (trap_tripped)
        {
            moving_until_us = now + 1500000LL;
            if (now >= next_alarm_us)
            {
                /* the trap alarm: a low two-note wail, every two seconds until disarmed */
                spook_tone_(220U, 260U);
                next_alarm_us = now + 2000000LL;
            }
            else if ((next_alarm_us - now) > 1650000LL && (next_alarm_us - now) < 1720000LL)
            {
                spook_tone_(185U, 300U);
            }
        }
        if (!trap_armed && (vib > 40.0f) && (vib < 400.0f) && (now > vibe_ready_us) && ((now - s_start_us) > 5000000LL) &&
            ((now - s_handled_us) > 5000000LL))
        {
            spook_log_(EV_VIBE, "TREMOR");
            vibe_ready_us = now + 6000000LL;
            human_sign_us[3] = now;   /* footsteps feel like this */
        }
        if ((jolt > 700.0f) && (now > jolt_ready_us))
        {
            spook_log_(EV_JOLT, "BUMPED");
            jolt_ready_us = now + 4000000LL;
        }
        if (temp_ok && (fabsf(s_temp_dev) > s_temp_thr * 1.5f) && (now > cold_ready_us))
        {
            char t[14];
            (void)snprintf(t, sizeof(t), "%s %+.1f", (s_temp_dev < 0.0f) ? "COLD" : "HOT", (double)s_temp_dev);
            spook_log_(EV_COLD, t);
            cold_ready_us = now + 15000000LL;
        }

        /* ---- the presence engine ---- */
        s_learning = (sweep_state == 1) || (stake_state == 2) || ((stake_state == 3) && (now < learn_end_us));
        {
            const bool watching = (stake_state == 3) && (now >= learn_end_us);
            const bool armed = (watching || s_baseline_set) && !s_learning;   /* never while it's learning */
            float ev = 0.0f;
            why_best = 0.0f;
            /* strict radio: radio and the Wi-Fi field only count while a non-radio sense agrees */
            const bool physical = spook_physical_recent_(now) || (vib > move_thr) ||
                                  (temp_ok && (fabsf(s_temp_dev) > s_temp_thr));
            #define SPOOK_EVIDENCE(v, label) do { const float v_ = (v); ev += v_; if (v_ > why_best) { why_best = v_; why_now = (label); } } while (0)
            if ((radio_ev > 0.0f) && physical)
            {
                SPOOK_EVIDENCE(radio_ev, (s_radio == RADIO_CSI) ? "FIELD MOVED" : "NEW SIGNALS");
            }
            if (knock_ev > 0.0f)
            {
                SPOOK_EVIDENCE(knock_ev, "KNOCKS");
                knock_ev = 0.0f;
            }
            if (s_confirm_boost > 0.0f)
            {
                SPOOK_EVIDENCE(s_confirm_boost, "SENSES AGREE");
                s_confirm_boost = 0.0f;
            }
            if (armed && physical)
            {
                SPOOK_EVIDENCE((float)arrivals * 2.5f, "NEW SIGNAL");
                SPOOK_EVIDENCE(kick * 0.03f, "SIGNAL WAVER");
                SPOOK_EVIDENCE(known_jump * 0.02f, "A SHADOW");   /* something passed in front of a known signal */
            }
            if ((breath_bpm > 0) && physical)
            {
                SPOOK_EVIDENCE(0.03f, "BREATHING");     /* levels off near 80%: one more clue sets it off */
            }
            if (watching && ((now - s_handled_us) < 500000LL) && (now > still_ev_ready_us))
            {
                SPOOK_EVIDENCE(1.5f, "IT MOVED POOM");
                still_ev_ready_us = now + 2000000LL;
            }
            if (temp_ok && (fabsf(s_temp_dev) > s_temp_thr))
            {
                SPOOK_EVIDENCE(0.012f, (s_temp_dev < 0.0f) ? "COLD SPOT" : "HOT SPOT");
            }
            if (quiet_on && ((vib > move_thr) || (physical && ((arrivals > 0) || (radio_ev >= 0.06f)))))
            {
                SPOOK_EVIDENCE(1.0f, "QUIET HIT");
                spook_log_(EV_NOTE, "QUIET HIT");
                s_hunt_quiet_hits++;
                quiet_on = false;
                quiet_at_us = now + 30000000LL;
            }
            else if ((question >= 0) && ((vib > move_thr) || (physical && ((arrivals > 0) || (radio_ev >= 0.06f)))))
            {
                SPOOK_EVIDENCE(2.0f, "IT ANSWERED");
                spook_log_(EV_ANSWER, "SOMETHING");
                question = -1;
            }
            #undef SPOOK_EVIDENCE
            if (s_learning)
            {
                ev = 0.0f;               /* learning: nothing counts, and the meter waits at rest */
                belief_l = prior_l;
            }
            if (s_human_active)
            {
                ev = 0.0f;   /* a living person is the likely cause: let the engine settle back */
                belief_l = prior_l + (belief_l - prior_l) * 0.95f;
            }
            belief_l = prior_l + (belief_l - prior_l) * 0.993f + ev;
            belief_l = (belief_l < -6.0f) ? -6.0f : ((belief_l > 8.0f) ? 8.0f : belief_l);
            belief = 1.0f / (1.0f + expf(-belief_l));
            if (stake_state == 3)
            {
                /* every sense, every tick, onto the hunt's recording (graph + spreadsheet) */
                const float rest_r = 1.0f / (1.0f + expf(-prior_l));
                const float shown_r = (now < learn_end_us) ? 0.0f : (belief - rest_r) / (1.0f - rest_r);
                const float move_r = (move_thr > 0.0f) ? (vib / (move_thr * 2.0f)) : 0.0f;
                spook_rec_feed_((uint32_t)((now - s_start_us) / 1000), shown_r, (temp_ok && (s_temp_state == 2)) ? s_temp_dev : 0.0f,
                                s_ed_excess, move_r, ((dist_state == 1) && csi_st.calibrated) ? (int)csi_st.score : 0);
            }
            if ((stake_state == 3) && (now >= learn_end_us))
            {
                /* the hunt's peak, measured the way the bar shows it (0 at rest) */
                const float rest = 1.0f / (1.0f + expf(-prior_l));
                const float shown = (belief - rest) / (1.0f - rest);
                if (shown > s_hunt_peak)
                {
                    s_hunt_peak = shown;
                    s_hunt_peak_ms = (uint32_t)((now - s_start_us) / 1000);
                }
                if (shown >= 0.5f)
                {
                    s_hunt_hot_ms += SPOOK_TICK_MS;
                }
                if ((s_temp_state == 2) && (fabsf(s_temp_dev) > s_hunt_max_temp))
                {
                    s_hunt_max_temp = fabsf(s_temp_dev);
                    s_hunt_max_temp_signed = s_temp_dev;
                }
                s_hunt_max_rf_db = (s_ed_excess > s_hunt_max_rf_db) ? s_ed_excess : s_hunt_max_rf_db;
                s_hunt_max_act = ((int)sense.act > s_hunt_max_act) ? (int)sense.act : s_hunt_max_act;
            }
            /* The alarm goes off at 85% sure and lasts as long as the presence does: while it stays
               70% or more it keeps going, and it ends 3 seconds after it fades (at least 5 s in all).
               A person turning out to be the cause ends it straight away. */
            if (armed && !s_human_active && (belief >= 0.85f) && (now >= alarm_until_us) && (now > alarm_ready_us))
            {
                alarm_until_us = now + 5000000LL;
                if (stake_state == 3)
                {
                    s_hunt_alarms++;
                }
                alarm_ready_us = 0;
                alarm_why = why_now;
                char t[14];
                (void)snprintf(t, sizeof(t), "%d%%", (int)(belief * 100.0f + 0.5f));
                spook_log_(EV_PRESENCE, t);
                buzzer_set_volume(100U);
            }
        }
        if (now < alarm_until_us)
        {
            if (s_human_active || s_learning)
            {
                alarm_until_us = now;   /* it was a person, or a new calibration has begun */
            }
            else if (belief >= 0.70f)
            {
                alarm_until_us = (now + 3000000LL > alarm_until_us) ? (now + 3000000LL) : alarm_until_us;   /* still here */
            }
        }
        const bool alarm = (now < alarm_until_us);
        if (!alarm && (alarm_until_us != 0) && (now >= alarm_until_us))
        {
            alarm_until_us = 0;   /* the presence faded: back to normal volume and lights */
            alarm_ready_us = now + 10000000LL;   /* and a short rest before it can go off again */
            buzzer_set_volume(60U);
            if (s_strip_ok)
            {
                ws2812_set_brightness(&s_strip, SPOOK_LED_BRIGHT);
            }
        }

        /* a hunt ends by itself after 4 hours of watching, so its report and graph are always
           saved before the battery runs out */
        if ((stake_state == 3) && (now - watch_start_us >= SPOOK_HUNT_MAX_US))
        {
            spook_log_(EV_NOTE, "4 HOURS: DONE");
            spook_hunt_close_();
            hunt_report = true;
            have_results = true;
            results_page = 0;
            stake_state = 0;
            stake_no_wifi = false;
            question = -1;
            if (s_sweeping && (sweep_state != 1))
            {
                portENTER_CRITICAL(&s_lock);
                s_sweeping = false;
                s_baseline_set = true;
                portEXIT_CRITICAL(&s_lock);
            }
            in_menu = false;
            screen = s_items[LI_HUNT].screen;   /* the results are waiting when you come back */
            howto_tool = -1;
            spook_tone_(1400U, 30U);
        }

        /* questions, during a stakeout: if anything happens while one is up, it "answered" */
        if ((stake_state == 3) && (now >= learn_end_us) && !quiet_on && (quiet_at_us != 0) &&
            (now >= quiet_at_us) && (question < 0) && !alarm)
        {
            quiet_on = true;
            quiet_until_us = now + 8000000LL;
            s_hunt_questions++;
            spook_log_(EV_NOTE, "QUIET WINDOW");
        }
        if (quiet_on && (now >= quiet_until_us))
        {
            quiet_on = false;
            quiet_at_us = now + 30000000LL + (int64_t)(esp_random() % 30000U) * 1000LL;
        }
        if ((stake_state == 3) && (now >= learn_end_us) && (question < 0) && (now >= next_question_us) && !alarm)
        {
            question = (int)(esp_random() % (uint32_t)SPOOK_QUESTION_COUNT);
            if (question == last_question) question = (question + 1) % SPOOK_QUESTION_COUNT;
            last_question = question;
            s_hunt_questions++;
            question_until_us = now + 8000000LL;
            next_question_us = now + 40000000LL + (int64_t)(esp_random() % 50U) * 1000000LL;
            quiet_at_us = question_until_us + 8000000LL + (int64_t)(esp_random() % 12000U) * 1000LL;
            s_chirp_class = 5;   /* the question's own three-note call */
        }
        if ((question >= 0) && (now > question_until_us))
        {
            question = -1;
        }

        /* ---- spirit box: the letters received say what they spell ---- */
        if ((frame % 10U) == 0U)
        {
            sb_frags = (sb_frags > 0) ? sb_frags - 1 : 0;
        }
        if (sbd.finish)
        {
            char heard[12];
            char found[16];
            (void)snprintf(heard, sizeof(heard), "%s", sbd.let);
            sbd.finish = false;
            sbd.nlet = 0;
            sbd.let[0] = '\0';
            const int q = spook_sb_match_(heard, found, sizeof(found));
            char odds_log[10] = {0};
            sb_odds[0] = '\0';
            if ((q < 2) || (q == 3))
            {
                float pn = 0.0f;
                const int hl = (int)strlen(heard);
                if (q == 3)
                {
                    /* the chance that some stretch of noise this long holds a word of 3 letters or more */
                    for (int k = 3; k < hl; ++k)
                    {
                        pn += (float)(hl - k + 1) * spook_sb_chance_(0, k, 0);
                    }
                    pn = (pn > 1.0f) ? 1.0f : pn;
                }
                else
                {
                    pn = spook_sb_chance_(0, hl, q);
                }
                spook_sb_odds_txt_(pn, false, sb_odds, sizeof(sb_odds));
                spook_sb_odds_txt_(pn, true, odds_log, sizeof(odds_log));
            }
            if ((q == 0) || (q == 3))
            {
                (void)snprintf(word, sizeof(word), "%s", found);              /* spelled exactly, or inside */
            }
            else if (q == 1)
            {
                (void)snprintf(word, sizeof(word), "%.9s?", found);           /* one letter off */
            }
            else
            {
                (void)snprintf(word, sizeof(word), "%.9s", heard);            /* no word: as it came */
            }
            word_until_us = now + (int64_t)SPOOK_WORD_SHOW_MS * 1000LL;
            word_ready_us = now + (int64_t)SPOOK_WORD_COOLDOWN_MS * 1000LL;
            if ((q < 2) || (strlen(heard) >= 2U))
            {
                char entry[14];
                if (q == 2)
                {
                    (void)snprintf(entry, sizeof(entry), "~%.12s", word);
                }
                else if ((strlen(word) + 1U + strlen(odds_log)) <= 13U)
                {
                    (void)snprintf(entry, sizeof(entry), "%s %s", word, odds_log);   /* e.g. HELLO 1/24K */
                }
                else
                {
                    (void)snprintf(entry, sizeof(entry), "%.13s", word);
                }
                spook_log_(EV_WORD, entry);
            }
            if ((screen == SCR_SPIRIT) && (sb_dir != 2))
            {
                sb_voice_ticks = 6;                               /* the word "says" itself: a falling glide */
                sb_voice_f = 260U + (uint32_t)strlen(word) * 15U;
            }
        }
        /* an EMF spike: like an Ovilus, the reading itself picks the word, so the same reading
           always gives the same word. Once per spike: the field has to settle before the next. */
        if (emf < 1.2f)
        {
            emf_word_armed = true;
            emf_peak = 0.0f;
        }
        if (emf_word_armed && (emf > 1.6f))
        {
            emf_peak = (emf > emf_peak) ? emf : emf_peak;   /* follow the spike up to its top */
        }
        if (emf_word_armed && (emf_peak > 1.6f) && (emf < emf_peak * 0.92f) && (now > word_ready_us) &&
            (screen != SCR_SPIRIT))
        {
            /* the spike has peaked: its height picks the word */
            emf_word_armed = false;
            const int idx = (int)(emf_peak * 1000.0f) % SPOOK_VOCAB_COUNT;
            spook_vocab_(idx, word, sizeof(word));
            sb_odds[0] = '\0';
            word_until_us = now + (int64_t)SPOOK_WORD_SHOW_MS * 1000LL;
            word_ready_us = now + (int64_t)SPOOK_WORD_COOLDOWN_MS * 1000LL;
            spook_log_(EV_WORD, word);
        }
        if (now > word_until_us)
        {
            word[0] = '\0';
            sb_odds[0] = '\0';
        }

        /* ---- HUMAN LIKELY: the signs of a living person lining up ----
           A phone or watch that wasn't here at calibration arriving, the Wi-Fi field showing someone
           walking, footstep tremors through the floor, a breathing rhythm. One alone proves nothing;
           a new phone plus any other sign, walking plus footsteps, or breathing plus footsteps, and
           it's put down to a person (or a pet) for 30 seconds after the last sign. */
        {
            const uint16_t ev_new = s_everyday_new;
            if (ev_new != human_phones_seen)
            {
                human_phones_seen = ev_new;
                human_sign_us[0] = now;
            }
            if ((dist_state == 1) && csi_st.calibrated && (sense.act == ACT_WALK))
            {
                human_sign_us[1] = now;
            }
            if (breath_bpm > 0)
            {
                human_sign_us[2] = now;
            }
            const bool in30[4] = {(now - human_sign_us[0]) < 30000000LL, (now - human_sign_us[1]) < 30000000LL,
                                  (now - human_sign_us[2]) < 30000000LL, (now - human_sign_us[3]) < 30000000LL};
            const bool lined_up = (stake_state == 3) && (now >= learn_end_us) &&
                                  ((in30[0] && (in30[1] || in30[2] || in30[3])) || (in30[1] && in30[3]) || (in30[2] && in30[3]));
            if (lined_up)
            {
                if (!s_human_active)
                {
                    spook_log_(EV_HUMAN, "HUMAN LIKELY");
                    s_hunt_human++;
                    s_confirm_boost = 0.0f;
                    belief_l = prior_l;   /* what led up to it was probably them too */
                }
                s_human_active = true;
                human_until_us = now + 30000000LL;
            }
            else if (s_human_active && (now >= human_until_us))
            {
                s_human_active = false;
            }
            if (stake_state != 3)
            {
                s_human_active = false;
            }
        }

        /* ---- temperature alarm ---- */
        {
            const float swing = fabsf(s_temp_dev);
            if (temp_ok && (s_temp_state == 2) && !temp_alarm && (swing >= SPOOK_TEMP_ALARM_C) && (now > temp_alarm_ready_us))
            {
                temp_alarm = true;
                temp_alarm_start_us = now;
                temp_alarm_ref = temp_fast - s_temp_dev;   /* hold the "before" reading */
                char t[14];
                (void)snprintf(t, sizeof(t), "%s %+.1fC", (s_temp_dev < 0.0f) ? "COLD" : "HOT", (double)s_temp_dev);
                spook_log_(EV_COLD, t);
                temp_next_beep_us = now;
            }
            if (temp_alarm && ((swing < SPOOK_TEMP_ALARM_C * 0.7f) || (s_temp_state != 2) || ((now - temp_alarm_start_us) > 120000000LL)))
            {
                /* back near normal, picked up, or it held for 2 minutes: that's the room's new normal
                   (heating, a door left open), so stop pointing at it */
                temp_alarm = false;   /* back near normal, or someone picked the POOM up */
                temp_alarm_ready_us = now + 5000000LL;
                buzzer_set_volume(60U);
            }
        }

        /* ---- sounds ---- */
        /* each detection during a hunt gets its own short sound, so you can hear it working:
           radio = two quick high blips, temp = a falling pair, moved = a low double thud,
           field = a wobble, knock = (its tock already played) */
        if ((s_chirp_class >= 0) && !alarm && !temp_alarm && (chirp_step < 0))
        {
            chirp_kind = s_chirp_class;
            s_chirp_class = -1;
            chirp_step = 0;
            chirp_next_us = now;
            chirp_glow_until_us = now + 1500000LL;
            {
                static const uint8_t ripple_col[6] = {5U, 3U, 1U, 2U, 6U, 7U};
                spook_lights_ripple_((chirp_kind == 1) ? ((s_temp_dev > 0.0f) ? 4U : 3U) : ripple_col[(chirp_kind >= 0) && (chirp_kind < 6) ? chirp_kind : 2]);
            }
        }
        if ((chirp_step >= 0) && (now >= chirp_next_us) && !alarm && !temp_alarm)
        {
            static const uint16_t motif[6][3] = {{2093U, 2637U, 0U}, {988U, 740U, 0U}, {196U, 147U, 0U},
                                                 {330U, 392U, 330U}, {0U, 0U, 0U}, {523U, 784U, 622U}};
            const uint16_t f = (chirp_step < 3) ? motif[chirp_kind][chirp_step] : 0U;
            if (f != 0U)
            {
                spook_tone_(f, 70U);
                chirp_step++;
                chirp_next_us = now + 110000LL;
            }
            else
            {
                chirp_step = -1;
            }
        }
        if (temp_alarm && !alarm && (now >= temp_next_beep_us) && ((now - temp_alarm_start_us) < 20000000LL))
        {
            /* the temperature alarm: colder = falling tones, hotter = rising; a bigger swing beeps
               faster and louder (2 C = every 0.7 s, 5 C or more = every 0.15 s at full volume) */
            const float k = (fabsf(s_temp_dev) - SPOOK_TEMP_ALARM_C) / 3.0f;
            const float kk = (k < 0.0f) ? 0.0f : ((k > 1.0f) ? 1.0f : k);
            buzzer_set_volume((uint8_t)(60.0f + 40.0f * kk));
            const bool cold = (s_temp_dev < 0.0f);
            const uint32_t f0 = cold ? 900U : 600U, f1 = cold ? 600U : 900U;
            spook_tone_(((temp_next_beep_us / 1000LL) % 2LL) ? f0 : f1, 90U);
            temp_next_beep_us = now + (int64_t)((700.0f - 550.0f * kk) * 1000.0f);
        }
        else if (alarm)
        {
            /* the siren: a rising whoop, once a second */
            const uint32_t ms = (uint32_t)((now / 1000LL) % 1000LL);
            spook_tone_(480U + ms * 7U / 10U, 60U);
        }
        else if (!in_menu && (now > next_tick_sound_us))
        {
            if (screen == SCR_EMF && lamps > 0)
            {
                /* the meter clicks faster the higher it reads */
                spook_tone_(2400U, 6U);
                next_tick_sound_us = now + (int64_t)(900 - lamps * 160) * 1000LL;
            }
            else if ((screen == SCR_SPIRIT) && (sb_dir != 2))
            {
                if (sb_voice_ticks > 0)
                {
                    /* a voice fragment: a wavering, falling tone in the range of speech */
                    const uint32_t wobble = (frame & 1U) ? 9U : 0U;
                    spook_tone_(sb_voice_f + wobble, SPOOK_TICK_MS + 5U);
                    sb_voice_f = (sb_voice_f > 120U) ? sb_voice_f - 12U : sb_voice_f;
                    sb_voice_ticks--;
                    next_tick_sound_us = now;
                }
                else if ((now - sb_step_start_us) < 25000LL)
                {
                    spook_tone_(3200U, 4U);   /* the click of the sweep landing on a new channel */
                    next_tick_sound_us = now;
                }
                else
                {
                    /* the hiss between stations */
                    spook_tone_(1200U + (esp_random() % 3600U), 9U);
                    next_tick_sound_us = now;
                }
            }
            else if (screen == SCR_DISTURB && now < disturbed_until_us)
            {
                spook_tone_(140U, 120U);   /* a low rumble while the field is moving */
                next_tick_sound_us = now + 600000LL;
            }
            else if (screen == SCR_RADAR && n > 0 && sweep < 0.4f)
            {
                spook_tone_(1500U, 12U);   /* one ping per sweep */
                next_tick_sound_us = now + 500000LL;
            }
        }

        /* ---- LEDs: always follow the strength of what's being picked up ----
           Every sense gives a strength from 0 to 1; the strongest one wins. More strength = more
           LEDs lit AND brighter LEDs; the colour says which sense it is. */
        float strength = 0.0f;
        uint8_t tint = 0U;
        /* radio is cyan, except on the RF METER, whose lights climb green to red like a K-II */
        const uint8_t radio_tint = ((screen == SCR_EMF) && !in_menu) ? 0U : 5U;
        {
            float st;
            /* the nearest unexplained presence */
            if ((n > 0) && s_baseline_set)   /* before calibrating, everything nearby looks "new" */
            {
                st = (float)(nearest - SPOOK_RSSI_FAR) / (float)(SPOOK_RSSI_NEAR - SPOOK_RSSI_FAR);
                if (st > strength) { strength = st; tint = radio_tint; }
            }
            /* the RF meter */
            st = s_baseline_set ? emf / 5.0f : 0.0f;
            if (st > strength) { strength = st; tint = radio_tint; }
            /* the presence engine (0 at rest) */
            st = (belief - 0.0474f) / (1.0f - 0.0474f);
            if (st > strength) { strength = st; tint = 0U; }
            /* temperature: 3 C away from normal = full strength */
            if (temp_ok && (fabsf(s_temp_dev) > s_temp_thr))
            {
                st = fabsf(s_temp_dev) / 3.0f;
                if (st > strength) { strength = st; tint = (s_temp_dev < 0.0f) ? 3U : 4U; }
            }
            /* the POOM being moved (only counts when it should be still) */
            if ((stake_state == 3) || trap_armed)
            {
                st = (vib > move_thr) ? (vib - move_thr) / 150.0f + 0.3f : 0.0f;
                if (st > strength) { strength = st; tint = 1U; }
            }
            if (((stake_state == 3) || trap_armed) && (now < moving_until_us) && (strength < 0.4f))
            {
                strength = 0.4f;   /* it was just moved: the purple lingers a moment */
                tint = 1U;
            }
            if (trap_tripped) { strength = 1.0f; tint = 1U; }
            if ((now < knock_glow_until_us) && (strength < 0.6f)) { strength = 0.6f; tint = 6U; }
            if ((now < chirp_glow_until_us) && (strength < 0.45f) && (chirp_kind != 5))
            {
                /* the detection's own colour: radio, temp (cold or hot), moved, field, knocks */
                const uint8_t chirp_tint[5] = {5U, (s_temp_dev > 0.0f) ? 4U : 3U, 1U, 2U, 6U};
                strength = 0.45f;
                tint = chirp_tint[(chirp_kind >= 0) && (chirp_kind < 5) ? chirp_kind : 0];
            }
            if ((now < mark_glow_until_us) && (strength < 0.5f)) { strength = 0.5f; tint = 7U; }
            /* a radio energy spike */
            st = (float)s_ed_excess / 25.0f;
            if ((s_ed_excess >= SPOOK_ED_SPIKE_DB) && (st > strength)) { strength = st; tint = radio_tint; }
            /* RuvSense presence: someone in the field, even standing still */
            if ((s_radio == RADIO_CSI) && (sense.presence >= SPOOK_PRESENCE_LINE))
            {
                st = sense.presence;
                if (st > strength) { strength = st; tint = 2U; }
            }
            /* the Wi-Fi field moving: white */
            if (now < disturbed_until_us)
            {
                st = (float)csi_st.score / 100.0f;
                if (st > strength) { strength = st; tint = 2U; }
            }
        }
        strength = (strength < 0.0f) ? 0.0f : ((strength > 1.0f) ? 1.0f : strength);
        led_strength = (strength > led_strength) ? spook_ease_(led_strength, strength, 0.5f) : spook_ease_(led_strength, strength, 0.06f);
        /* ---- countdowns: a hunt's start, the motion trap arming, calibrating, a hunt learning the room ---- */
        int64_t cd_left_us = -1;
        if (stake_state == 2)
        {
            cd_left_us = countdown_end_us - now;
        }
        else if (trap_armed && !trap_tripped && (now < trap_arm_at_us))
        {
            cd_left_us = trap_arm_at_us - now;
        }
        else if (sweep_state == 1)
        {
            cd_left_us = sweep_end_us - now;
        }
        else if ((stake_state == 3) && (now < learn_end_us))
        {
            cd_left_us = learn_end_us - now;
        }
        if (cd_left_us > 0)
        {
            spook_countdown_beep_((int)((cd_left_us + 999999LL) / 1000000LL));
        }
        else
        {
            s_cd_shown = -1;
        }

        /* ---- the lights: one scene at a time, most important first ---- */
        {
            const float tsec = (float)((now - s_start_us) / 1000LL) / 1000.0f;
            const float mid = (float)(PIN_NUM_LEDS - 1) / 2.0f;
            float boost = 0.0f;   /* how bright: 0 soft glow .. 1 full */
            bool ripples = true;
            spook_lights_clear_();
            if (alarm)
            {
                /* a definite presence: the only time the lights flash, about twice a second (well
                   under the 3-a-second safety line), between turns of a red comet swirling round */
                if (fmodf(tsec, 0.5f) < 0.18f)
                {
                    for (int i = 0; i < PIN_NUM_LEDS; ++i)
                    {
                        spook_lights_add_(i, 1.0f, 0.3f, 0.25f, 1.0f);
                    }
                }
                else
                {
                    spook_lights_comet_(tsec, 1.0f, 0.25f, 0.0f);
                }
                boost = 1.0f;   /* a definite presence: full brightness */
                ripples = false;
            }
            else if (temp_alarm)
            {
                /* the cold (or heat) creeps along the lights in a slow wave */
                const uint8_t c = (s_temp_dev < 0.0f) ? 3U : 4U;
                for (int i = 0; i < PIN_NUM_LEDS; ++i)
                {
                    spook_lights_add_col_(i, c, 0.5f + 0.5f * sinf(tsec * 2.2f - (float)i * 0.7f));
                }
                boost = fminf(1.0f, 0.4f + (fabsf(s_temp_dev) - SPOOK_TEMP_ALARM_C) / 3.0f * 0.6f);   /* bigger swing, brighter */
            }
            else if (stake_state == 2)
            {
                /* the countdown: the lights drain away, sliding from green to red, the last one fading */
                const float rem = (float)(countdown_end_us - now) / (float)SPOOK_COUNTDOWN_US;
                const float lit = fmaxf(0.0f, rem) * (float)PIN_NUM_LEDS;
                for (int i = 0; i < PIN_NUM_LEDS; ++i)
                {
                    spook_lights_add_(i, 1.0f - fminf(1.0f, rem * 1.5f), fminf(1.0f, rem * 1.5f), 0.1f, fminf(1.0f, fmaxf(0.0f, lit - (float)i)));
                }
            }
            else if ((stake_state == 3) || trap_armed || trap_tripped)
            {
                if (trap_armed && !trap_tripped && (stake_state != 3) && (led_strength < 0.05f))
                {
                    /* the motion trap, armed and waiting: a slow orange breath */
                    spook_lights_glow_(mid, 2.0f, 1.0f, 0.35f, 0.0f, 0.15f + 0.15f * sinf(tsec * 1.6f));
                }
                else
                {
                    spook_lights_meter_(led_strength, tint, stake_state == 3, tsec);
                    boost = led_strength;   /* the stronger the reading, the brighter */
                }
            }
            else if (sweep_state == 1)
            {
                spook_lights_scanner_(tsec, 0.0f, 0.85f, 1.0f);   /* calibrating: listening, end to end */
            }
            else if (in_menu)
            {
                /* the tool you're on breathes in its own colour */
                static const float tool_col[LI_COUNT][3] = {
                    {0.0f, 1.0f, 0.3f}, {0.65f, 0.0f, 1.0f}, {1.0f, 0.35f, 0.0f}, {1.0f, 0.55f, 0.0f}, {1.0f, 0.7f, 0.0f}, {1.0f, 0.7f, 0.0f},
                    {0.0f, 0.85f, 1.0f}, {0.0f, 0.85f, 1.0f}, {1.0f, 1.0f, 1.0f}, {1.0f, 0.75f, 0.0f}, {0.8f, 0.8f, 1.0f}, {0.0f, 0.85f, 1.0f}};
                const int t = (menu_sel >= 0) && (menu_sel < LI_COUNT) ? menu_sel : 0;
                spook_lights_glow_(mid, 2.2f, tool_col[t][0], tool_col[t][1], tool_col[t][2], 0.22f + 0.13f * sinf(tsec * 1.5f));
            }
            else if (hunt_report && (screen == SCR_STAKEOUT))
            {
                /* the verdict: a slow red heartbeat for a presence, amber for possible, green for quiet */
                spook_score_t sc;
                spook_encounter_score_(&sc);
                if ((sc.total >= 50) || (s_hunt_alarms > 0))
                {
                    const float ph = fmodf(tsec, 1.6f);
                    const float beat = expf(-powf((ph - 0.2f) / 0.1f, 2.0f)) + 0.7f * expf(-powf((ph - 0.5f) / 0.1f, 2.0f));
                    spook_lights_glow_(mid, 2.5f, 1.0f, 0.0f, 0.0f, 0.15f + 0.6f * beat);
                }
                else if (sc.total >= 25)
                {
                    spook_lights_glow_(mid, 2.5f, 1.0f, 0.55f, 0.0f, 0.25f + 0.2f * sinf(tsec * 1.4f));
                }
                else
                {
                    spook_lights_glow_(mid, 2.0f, 0.0f, 1.0f, 0.3f, 0.18f);
                }
            }
            else
            {
                switch (screen)
                {
                    case SCR_CLOCK:
                    {
                        /* a soft glow moves round like a clock hand: violet for hours, cyan for minutes */
                        const float f = (clk_field == 0) ? (float)(clk_h % 12) / 12.0f : (float)clk_m / 60.0f;
                        const bool hrs = (clk_field == 0);
                        spook_lights_glow_(f * (float)(PIN_NUM_LEDS - 1), 0.7f, hrs ? 0.65f : 0.0f, hrs ? 0.0f : 0.85f, 1.0f,
                                           0.55f + 0.15f * sinf(tsec * 2.0f));
                        break;
                    }
                    case SCR_SPIRIT:
                        /* a violet light rides the sweep and flares when a voice breaks through */
                        spook_lights_glow_(sb_light_pos * (float)(PIN_NUM_LEDS - 1), 0.7f, 0.65f, 0.0f, 1.0f, (sb_voice_ticks > 0) ? 1.0f : 0.45f);
                        if (sb_voice_ticks > 0)
                        {
                            spook_lights_glow_(sb_light_pos * (float)(PIN_NUM_LEDS - 1), 2.2f, 0.65f, 0.0f, 1.0f, 0.35f);
                        }
                        if (now < word_until_us)
                        {
                            for (int i = 0; i < PIN_NUM_LEDS; ++i)
                            {
                                spook_lights_add_(i, 0.65f, 0.0f, 1.0f, 0.4f + 0.4f * sinf(tsec * 4.0f - (float)i * 0.8f));
                            }
                        }
                        break;
                    case SCR_RFSWEEP:
                        /* a mini spectrum: the 16 channels squeezed onto the lights, cyan, white-hot at a spike */
                        for (int i = 0; i < PIN_NUM_LEDS; ++i)
                        {
                            float best = 0.0f;
                            for (int ch = i * SPOOK_ED_N / PIN_NUM_LEDS; ch < (i + 1) * SPOOK_ED_N / PIN_NUM_LEDS + 1 && ch < SPOOK_ED_N; ++ch)
                            {
                                if (s_ed_now[ch] > -127)
                                {
                                    best = fmaxf(best, ((float)s_ed_now[ch] - s_ed_base[ch]) / 15.0f);
                                }
                            }
                            best = fminf(1.0f, fmaxf(0.0f, best));
                            spook_lights_add_(i, best > 0.66f ? 1.0f : 0.0f, 0.85f, 1.0f, 0.06f + 0.94f * best);
                        }
                        break;
                    case SCR_LOG:
                        spook_lights_glow_(mid, 1.6f, 1.0f, 0.75f, 0.0f, 0.2f + 0.1f * sinf(tsec * 1.2f));   /* a lamp to read by */
                        break;
                    case SCR_SWEEP:
                        spook_lights_glow_(mid, 1.5f, 0.0f, 0.85f, 1.0f, 0.15f);
                        break;
                    default:
                        /* the meters and the field: the presence meter itself */
                        spook_lights_meter_(led_strength, tint, false, tsec);
                        boost = led_strength;
                        break;
                }
            }
            if (ripples)
            {
                spook_lights_draw_ripples_(now);
            }
            if ((cd_left_us > 0) && !alarm && ((cd_left_us % 1000000LL) < 500000LL))
            {
                spook_lights_clear_();   /* a countdown: on for the first half of each second, off for the rest */
            }
            spook_lights_show_(boost);
        }

        /* ---- draw ---- */
        const bool showing_results = (stake_state == 0) && hunt_report;
        const char *const hunt_title = showing_results ? ((results_page == 0) ? "RESULTS: SUMMARY" :
                                       ((results_page == 1) ? spook_graph_title_() : "RESULTS: EVENTS")) : "HUNT";
        const char *const titles[SCR_COUNT] = {"CALIBRATE", hunt_title, "RF METER", "SPIRIT BOX", "DISTANCE", "SIGNALS", "WI-FI FIELD",
                                               "RF SWEEP", "MOTION TRAP", "EVIDENCE", "SET CLOCK"};
        if (temp_alarm && !alarm)
        {
            spook_draw_temp_alarm_(s_temp_dev, temp_c);
            poom_arduboy_draw_rect(0, 0, ARDUBOY_WIDTH, ARDUBOY_HEIGHT, WHITE);
            poom_arduboy_display();
            vTaskDelay(pdMS_TO_TICKS(SPOOK_TICK_MS));
            continue;
        }
        if (alarm)
        {
            spook_draw_alarm_(belief, alarm_why);
            poom_arduboy_display();
            sweep += 0.12f;
            vTaskDelay(pdMS_TO_TICKS(SPOOK_TICK_MS));
            continue;
        }
        /* a long hunt: after 2 minutes without a button, the screen rests (saves the battery and
           the screen) and Poom drifts slowly about the dark with the time watched. The lights and
           sounds carry on; any button, or an alarm, wakes it. */
        resting = (stake_state == 3) && ((now - s_button_us) > 120000000LL);
        if (resting)
        {
            poom_arduboy_clear();
            const float t = (float)frame * 0.006f;
            const int16_t gx = (int16_t)(64.0f + 48.0f * sinf(t * 1.3f));
            const int16_t gy = (int16_t)(16.0f + 14.0f * sinf(t * 0.9f + 1.0f));
            const float rest_l = 1.0f / (1.0f + expf(-prior_l));
            const float shown = (belief - rest_l) / (1.0f - rest_l);
            spook_ghost_(gx, gy, (shown >= 0.6f) ? GHOST_SPOOKED : ((shown >= 0.3f) ? GHOST_LISTEN : GHOST_SLEEPY), frame);
            char rb[16];
            const uint32_t ws = (uint32_t)((now - watch_start_us) / 1000000LL);
            (void)snprintf(rb, sizeof(rb), "%lu:%02lu:%02lu", (unsigned long)(ws / 3600U), (unsigned long)((ws / 60U) % 60U),
                           (unsigned long)(ws % 60U));
            const int16_t tw = spook_htext_width_(rb);
            int16_t tx = (int16_t)(gx - tw / 2);
            tx = (tx < 3) ? 3 : ((tx + tw > 124) ? (int16_t)(124 - tw) : tx);
            spook_htext_(tx, (int16_t)(gy + 23), rb, WHITE);
            poom_arduboy_display();
            vTaskDelay(pdMS_TO_TICKS(SPOOK_TICK_MS));
            continue;
        }
        poom_arduboy_clear();
        if (in_menu)
        {
            char status[24];
            if (stake_state >= 1)
            {
                /* a hunt carries on while you look around: say so, with how long it's watched */
                const int w = (stake_state == 3) ? (int)((now - watch_start_us) / 1000000LL) : 0;
                (void)snprintf(status, sizeof(status), "HUNTING %d:%02d", w / 60, w % 60);
            }
            else
            {
                status[0] = '\0';   /* nothing calibrates on the list, so nothing to say here */
            }
            if (now < s_saved_until_us)
            {
                (void)snprintf(status, sizeof(status), "%s", s_saved_msg);   /* e.g. NO HUNT YET */
            }
            spook_draw_menu_(menu_sel, status, stake_state >= 1);
            spook_controls_("CHOOSE", "OPEN", "EXIT");
        }
        else
        {
        spook_header_((howto_tool >= 0) ? s_tool_howto_title_[howto_tool] : (((recover_cnt > 0) && (screen == SCR_CLOCK)) ? "HUNT SAVED" :
                       ((screen == SCR_SWEEP) && cal_done) ? "CALIBRATED" :
                       ((screen == SCR_SWEEP) && (sweep_state == 1)) ? "CALIBRATING" :
                       ((screen == SCR_SWEEP) && (cal_for >= 0) && (cal_for != LI_CAL)) ? s_items[cal_for].name : titles[screen]));
        if ((howto_tool < 0) && (screen == SCR_STAKEOUT) && showing_results)
        {
            poom_ui_frame_page(&s_ui, results_page, 3);
        }
        if (howto_tool >= 0)
        {
            spook_draw_howto_(howto_tool);
            spook_controls_(NULL, ((howto_tool == 9) && (stake_state == 0)) ? "START" : "GOT IT", "BACK");
        }
        else switch (screen)
        {
            case SCR_STAKEOUT:
            {
                const int remaining = (int)((countdown_end_us - now + 999999LL) / 1000000LL);
                const float rest = 1.0f / (1.0f + expf(-prior_l));
                float shown = (belief - rest) / (1.0f - rest);
                shown = (shown < 0.02f) ? 0.0f : shown;
                if (showing_results)
                {
                    if (results_page == 0)
                    {
                        spook_draw_report_();
                    }
                    else if (results_page == 1)
                    {
                        spook_draw_rec_graph_();
                    }
                    else
                    {
                        spook_draw_log_(log_scroll);
                    }
                    spook_controls_("<PAGES", "DONE", "BACK");
                }
                else
                {
                    spook_draw_stakeout_(stake_state, remaining, shown, now - watch_start_us, now < learn_end_us,
                                         (int)((learn_end_us - now + 999999LL) / 1000000LL),
                                         (s_radio == RADIO_CSI) ? 1 : 0, csi_st.calibrated ? 100 : (int)csi_st.calibration,
                                         breath_bpm, (question >= 0) ? s_questions[question] : (quiet_on ? "LISTENING..." : NULL));
                    spook_controls_((stake_state == 3) ? "MARK" : NULL, (stake_state == 0) ? "START" : ((stake_state == 3) ? "END HUNT" : "CANCEL"), "BACK");
                }
                break;
            }
            case SCR_EMF:
                spook_draw_emf_(emf, lamps, temp_c, temp_ok, n, near_lo, near_hi);
                spook_controls_(NULL, "ZERO", "BACK");
                break;
            case SCR_SPIRIT:
                spook_draw_spirit_(sb_ch, sb_idx, wifi_count_for_draw, s_sweep_ms[sb_speed], sb_dir, sb_trace, sb_trace_head, word, sb_radio,
                                   sbd.let, sb_odds);
                if (s_sb_gave_up && !sb_radio)
                {
                    spook_controls_(NULL, "RETRY", "BACK");
                }
                else
                {
                    spook_controls_("SPEED", (sb_dir == 0) ? "REVERSE" : ((sb_dir == 1) ? "MUTE" : "PLAY"), "BACK");
                }
                break;
            case SCR_RADAR:
                spook_draw_radar_(s_dev_snapshot, n, sweep, near_lo, near_hi);
                spook_controls_(NULL, NULL, "BACK");
                break;
            case SCR_SWEEP:
            {
                int pct = 0;
                if (sweep_state == 1)
                {
                    pct = (int)((now - sweep_start_us) * 100 / (sweep_end_us - sweep_start_us));
                    pct = (pct > 100) ? 100 : pct;
                }
                const int secs_left = (sweep_state == 1) ? (int)((sweep_end_us - now + 999999LL) / 1000000LL) : 0;
                if (cal_done)
                {
                    spook_draw_cal_done_((cal_for >= 0) && (cal_for != LI_CAL) ? s_items[cal_for].name : NULL);
                    spook_controls_(NULL, (cal_for != LI_CAL) ? "OPEN" : "DONE", "LIST");
                }
                else
                {
                    spook_draw_sweep_(sweep_state, pct, (s_radio == RADIO_BLE) ? "BT" : (s_radio == RADIO_WIFI) ? "WIFI" : "ZIG",
                                      sweep_bt, wifi_base, zb_base, secs_left < 0 ? 0 : secs_left,
                                      (int)((sweep_end_us - sweep_start_us) / 1000000LL),
                                      (cal_for >= 0) && (cal_for != LI_CAL));
                    spook_controls_(NULL, (sweep_state == 0) ? "START" : ((sweep_state == 1) ? NULL : "REDO"), "BACK");
                }
                break;
            }
            case SCR_SIGNALS:
                if (s_baseline_set)
                {
                    spook_draw_signals_(n, wifi_excess, zb_excess, spook_count_everyday_(now), s_radio, true);
                }
                else
                {
                    spook_draw_signals_(n, wifi_rate, zb_rate, wifi_rssi, s_radio, false);
                }
                spook_controls_(NULL, NULL, "BACK");
                break;
            case SCR_DISTURB:
                spook_draw_disturb_(dist_state, &csi_st, ap_rssi, ap_ch, &sense);
                spook_controls_((stake_state == 3) ? "MARK" : NULL,
                                (dist_state == 2) ? "RETRY" : ((dist_state == 3) ? "CANCEL" : "RECALIBRATE"),
                                "BACK");
                break;
            case SCR_CLOCK:
                if (recover_cnt > 0)
                {
                    /* a hunt stopped before END HUNT (most likely a flat battery) and was just finished */
                    char l1[24];
                    (void)snprintf(l1, sizeof(l1), "HUNT %d ENDED EARLY", recover_last);
                    spook_text_c_(14, l1);
                    spook_text_c_(24, "(A FLAT BATTERY?)");
                    spook_text_c_(36, "ITS REPORT AND GRAPH");
                    spook_text_c_(45, "ARE NOW SAVED.");
                    spook_controls_(NULL, "OK", "OK");
                }
                else
                {
                    spook_draw_clock_(clk_h, clk_m, clk_field, clk_setup);
                    spook_controls_((clk_field == 0) ? "HOUR" : "MINUTE", "DONE", clk_setup ? "SKIP" : "BACK");
                }
                break;
            case SCR_RFSWEEP:
                spook_draw_rfsweep_(s_radio == RADIO_ED);
                spook_controls_(NULL, NULL, "BACK");
                break;
            case SCR_MOTION:
            {
                spook_draw_motion_(trace, trace_head, (int)sizeof(trace), trap_armed, trap_arm_at_us, trap_tripped, now);
                spook_controls_((stake_state == 3) ? "MARK" : NULL, trap_armed ? "DISARM" : "ARM", "BACK");
                break;
            }
            case SCR_LOG:
            default:
                spook_draw_log_(log_scroll);
                spook_controls_((s_log_count > 5) ? "SCROLL" : NULL, NULL, "BACK");
                break;
        }
        }
        spook_header_finish_();
        if ((frame - slide_start) < 6U)
        {
            spook_slide_compose_((float)(frame - slide_start + 1U) / 6.0f, slide_dir);
        }
        poom_arduboy_display();

        sweep += 0.12f;
        if (sweep > 2.0f * (float)M_PI)
        {
            sweep -= 2.0f * (float)M_PI;
        }
        vTaskDelay(pdMS_TO_TICKS(SPOOK_TICK_MS));
    }

    /* ---- teardown: reject new callback work before anything can block ---- */
    QueueHandle_t input_queue = NULL;
    portENTER_CRITICAL(&s_lock);
    s_input_enabled = false;
    if (s_session != NULL)
    {
        s_session->active = false;
        input_queue = s_session->input_queue;
        s_session->input_queue = NULL;
    }
    portEXIT_CRITICAL(&s_lock);

    /* ---- teardown: every radio off, every buffer back, the SD card as it was found ---- */
    spook_csi_worker_cancel_wait_();
    spook_radio_stop_();
    spook_sb_hist_free_();
    spook_fifo_end_();
    if (!sd_was_mounted && sd_card_is_mounted())
    {
        (void)sd_card_unmount();
    }
    spook_tone_(0U, 0U);
    buzzer_set_volume(100U);
    spook_leds_end_();
    if (s_buttons_subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", spook_button_cb_, "menu_polterpoom");
        s_buttons_subscribed = false;
    }
    if (input_queue != NULL)
    {
        vQueueDelete(input_queue);
    }
    portENTER_CRITICAL(&s_lock);
    (void)memset(s_dev, 0, sizeof(*s_dev) * SPOOK_MAX_DEV);
    portEXIT_CRITICAL(&s_lock);
    s_task = NULL;
    spook_session_free_();

    SPOOK_PRINT(SPOOK_TAG, "hunt ended");
    const uint8_t token = 1U;
    (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
    vTaskDelete(NULL);
#undef sbd
}

static void spook_button_cb_(const poom_sbus_msg_t *msg, void *user_ctx)
{
    button_event_msg_t ev;
    (void)user_ctx;
    if ((msg == NULL) || (msg->len < sizeof(ev)))
    {
        return;
    }
    (void)memcpy(&ev, msg->data, sizeof(ev));
    const spook_input_event_t input = {.button = ev.button, .event = ev.event};
    portENTER_CRITICAL(&s_lock);
    const bool input_enabled = s_input_enabled;
    if (!input_enabled || (s_session == NULL) || !s_session->active || (s_session->input_queue == NULL))
    {
        portEXIT_CRITICAL(&s_lock);
        if (((input.button == BUTTON_A) || (input.button == BUTTON_B)) &&
            ((input.event == BUTTON_SINGLE_CLICK) || (input.event == BUTTON_PRESS_DOWN)))
        {
            SPOOK_PRINT(SPOOK_TAG, "WARN: button dropped enabled=%d button=%d event=%d", input_enabled,
                     (int)input.button, (int)input.event);
        }
        return;
    }
    const BaseType_t queued = xQueueSend(s_session->input_queue, &input, 0U);
    portEXIT_CRITICAL(&s_lock);
    if (queued != pdPASS)
    {
        SPOOK_PRINT(SPOOK_TAG, "WARN: button queue full button=%d event=%d", (int)input.button, (int)input.event);
    }
    else if ((input.event == BUTTON_SINGLE_CLICK) ||
             (((input.button == BUTTON_A) || (input.button == BUTTON_B)) &&
              (input.event == BUTTON_PRESS_DOWN)))
    {
        SPOOK_PRINT(SPOOK_TAG, "button queued button=%d event=%d", (int)input.button, (int)input.event);
    }
}

void menu_polterpoom_show(void)
{
    if (s_session != NULL)
    {
        SPOOK_PRINT(SPOOK_TAG, "WARN: show ignored: session already active");
        return;
    }
    SPOOK_PRINT(SPOOK_TAG, "show begin");
    if (!spook_session_alloc_())
    {
        SPOOK_PRINT(SPOOK_TAG, "ERROR: not enough PSRAM for session buffers");
        const uint8_t token = 1U;
        (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
        return;
    }
    s_active = true;
    s_input_enabled = false;
    s_nav_delta = 0;
    s_updown_delta = 0;
    s_a_pressed = false;
    s_back_pressed = false;
    s_ble_kick = 0.0f;
    s_arrivals = 0;

    s_session->input_queue = xQueueCreate(16U, sizeof(spook_input_event_t));
    if (s_session->input_queue == NULL)
    {
        SPOOK_PRINT(SPOOK_TAG, "ERROR: button queue create failed");
        s_active = false;
        spook_session_free_();
        const uint8_t token = 1U;
        (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
        return;
    }

    if (!s_buttons_subscribed)
    {
        if (poom_sbus_subscribe_cb("input/button", spook_button_cb_, "menu_polterpoom"))
        {
            s_buttons_subscribed = true;
            SPOOK_PRINT(SPOOK_TAG, "button subscription ready");
        }
        else
        {
            SPOOK_PRINT(SPOOK_TAG, "ERROR: button subscription failed");
            s_active = false;
            s_input_enabled = false;
            vQueueDelete(s_session->input_queue);
            s_session->input_queue = NULL;
            spook_session_free_();
            const uint8_t token = 1U;
            (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
            return;
        }
    }

    if (xTaskCreate(spook_task_, "polterpoom", SPOOK_STACK, NULL, SPOOK_PRIO, &s_task) != pdPASS)
    {
        SPOOK_PRINT(SPOOK_TAG, "ERROR: UI task create failed");
        s_task = NULL;
        s_active = false;
        s_input_enabled = false;
        (void)poom_sbus_unsubscribe_cb("input/button", spook_button_cb_, "menu_polterpoom");
        s_buttons_subscribed = false;
        vQueueDelete(s_session->input_queue);
        s_session->input_queue = NULL;
        spook_session_free_();
        const uint8_t token = 1U;
        (void)poom_sbus_publish(POOM_MENU_RESUME_TOPIC, &token, sizeof(token), 0);
    }
    else
    {
        portENTER_CRITICAL(&s_lock);
        s_input_enabled = true;
        portEXIT_CRITICAL(&s_lock);
        SPOOK_PRINT(SPOOK_TAG, "show complete task=%p", (void *)s_task);
    }
}
