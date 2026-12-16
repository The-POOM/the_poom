#include "poom_menu.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "sdkconfig.h"

#include "Arduboy2.h"
#include "Sprites.h"

#include "button_driver.h"
#include "input_events.h"
#include "poom_menu_assets.h"
#include "poom_sbus.h"


#include "buzzer.h"
#include "poom_ble_keyboard.h"
#include "poom_button_sound.h"
#include "poom_led_rainbow.h"

#include "menu_air_ble.h"
#include "menu_ble_control.h"
#include "menu_ble_detector.h"
#include "menu_ble_scan.h"
#include "menu_ble_spam.h"
#include "menu_captive.h"
#include "menu_cli_nfc.h"
#if CONFIG_ZB_ENABLED
#include "menu_cli_zigbee.h"
#endif
#if CONFIG_OPENTHREAD_ENABLED && CONFIG_OPENTHREAD_CLI
#include "menu_cli_ot.h"
#endif
#include "menu_cli_web.h"
#include "menu_handshake_crack.h"
#include "menu_security_audit.h"
#include "menu_handshake_vault.h"
#include "menu_control_music.h"
#include "menu_deauth.h"
#include "menu_deauth_detector.h"
#include "menu_dfu.h"
#include "menu_edge_impulse.h"
#include "menu_fox_hunt.h"
#include "menu_http_load_test.h"
#include "menu_fw_info.h"
#include "menu_i2c_scan.h"
#include "menu_ir_universal.h"
#include "menu_imu_monitor.h"
#include "menu_ws2812_color.h"
#include "menu_lua.h"
#include "menu_karma.h"
#include "menu_midi.h"
#include "menu_midi_harmony.h"
#include "menu_nfc.h"
#include "menu_picopass.h"
#include "menu_poom_boot_policy.h"
#include "menu_poom_game_store.h"
#include "menu_nfc_tuning.h"
#include "menu_plot.h"
#include "menu_poom_pcap.h"
#include "menu_poomgotchi.h"
#include "menu_poom_droneid.h"
#include "menu_poom_drone_scan.h"
#include "menu_poom_drone_emul.h"
#include "menu_poom_wifi_arp.h"
#include "menu_poom_wifi_scan.h"
#include "menu_wifi_profiles.h"
#include "menu_scanner_core.h"
#include "menu_spectrum.h"
#include "menu_device_inspector.h"
#include "menu_wifi_guard.h"
#include "menu_wifi_csi.h"
#include "menu_wifi_action.h"
#include "menu_findmy_beep.h"
#include "menu_wardrive_node.h"
#include "menu_sd_browser.h"
#include "menu_sniffer_rt.h"
#include "menu_sniffer_device.h"
#include "menu_ssid_spam.h"
#include "menu_tone.h"
#include "menu_tv_off.h"
#include "menu_ir_identify.h"
#include "menu_remote_suite.h"
#include "menu_wifi_detector.h"
#include "menu_zigbee_isolation.h"
#include "menu_zigbee_recon.h"
#include "poom_breakout.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_system.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "soc/soc_caps.h"
#include "driver/gpio.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "sd_card.h"

#ifndef BUTTON_SINGLE_CLICK
#define BUTTON_SINGLE_CLICK 4
#endif

#ifndef BUTTON_DOUBLE_CLICK
#define BUTTON_DOUBLE_CLICK 5
#endif

/* Two LEFT clicks this close together open the full list with hidden apps. The button
 * driver only reports its own double click when the gap is under 60 ms, so the menu
 * times ordinary clicks itself. */
#ifndef POOM_MENU_DOUBLE_TAP_MS
#define POOM_MENU_DOUBLE_TAP_MS 400
#endif

#ifndef POOM_MENU_ANIM_SHIFT
#define POOM_MENU_ANIM_SHIFT 0
#endif

#ifndef POOM_MENU_FLASH_FRAMES
#define POOM_MENU_FLASH_FRAMES 6
#endif

#ifndef POOM_MENU_SUB_VISIBLE_ROWS
#define POOM_MENU_SUB_VISIBLE_ROWS 4
#endif

#ifndef POOM_MENU_SUB_LIST_Y0
#define POOM_MENU_SUB_LIST_Y0 16
#endif

#ifndef POOM_MENU_SUB_ROW_STEP
#define POOM_MENU_SUB_ROW_STEP 10
#endif

#ifndef POOM_MENU_SUB_HILITE_H
#define POOM_MENU_SUB_HILITE_H 9
#endif

// Animation timing note: the OLED flush is I2C-bound (default bus is 100kHz),
// so the effective FPS is limited even if we loop faster.
static const TickType_t k_yield_delay = 1;

extern const uint8_t poom_arduboy_font5x7[];

typedef enum
{
    POOM_MENU_SCREEN_MAIN = 0,
    POOM_MENU_SCREEN_SUBMENU,
    POOM_MENU_SCREEN_REORDER_PICK,
    POOM_MENU_SCREEN_RESET_CONFIRM,
    POOM_MENU_SCREEN_POWER_ERROR,
    POOM_MENU_SCREEN_SLEEP_TIME,
} poom_menu_screen_t;

typedef void (*poom_menu_action_fn)(void);

typedef struct
{
    const char *label;
    poom_menu_action_fn on_select;
} poom_menu_item_t;

typedef struct
{
    const char *header;
    const poom_menu_item_t *items;
    uint8_t count;
} poom_menu_submenu_t;

static TaskHandle_t s_menu_task = NULL;
static bool s_detached = false;
static bool s_input_subscribed = false;

static volatile poom_menu_screen_t s_screen = POOM_MENU_SCREEN_MAIN;

static volatile uint8_t s_arrow_tick = 0;
static volatile uint8_t s_mode_index = 0;
static volatile uint8_t s_flash_timer = 0;

static volatile uint8_t s_sub_mode = 0;
static volatile uint8_t s_sub_selected = 0;
static volatile uint8_t s_sub_scroll = 0;
static volatile uint8_t s_reorder_pick = 0;
static bool s_reorder_from_settings = false;

#if CONFIG_IDF_TARGET_ESP32C5
#define POOM_MENU_SLEEP_NVS_NAMESPACE "poom_power"
#define POOM_MENU_SLEEP_NVS_KEY       "sleep_secs"
static uint32_t s_sleep_timeout_seconds = 0U;
static uint32_t s_last_menu_activity_ms = 0U;
#endif

static void on_button_any_(const poom_sbus_msg_t *msg, void *user);
static void on_menu_resume_(const poom_sbus_msg_t *msg, void *user);

static char s_btn_sound_label[20] = "BTN SOUND OFF";
static void action_open_reorder_picker_(void);
static void action_confirm_reset_menu_order_(void);
#if CONFIG_IDF_TARGET_ESP32C5
static void action_sleep_(void);
#endif

/**
 * @brief Returns the display label for the current state.
 *
 * @return void
 */
static void update_btn_sound_label_(void)
{
    const bool enabled = poom_button_sound_get_enabled_setting();
    (void)snprintf(s_btn_sound_label, sizeof(s_btn_sound_label), "BTN SOUND %s", enabled ? "ON" : "OFF");
}

#if CONFIG_IDF_TARGET_ESP32C5
static uint32_t power_now_ms_(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000LL);
}

static void power_reset_idle_(void)
{
    s_last_menu_activity_ms = power_now_ms_();
}

static void power_load_timeout_(void)
{
    nvs_handle_t handle = 0;
    uint32_t timeout = 0U;

    if((nvs_open(POOM_MENU_SLEEP_NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) &&
       (nvs_get_u32(handle, POOM_MENU_SLEEP_NVS_KEY, &timeout) == ESP_OK))
    {
        /* Only supported choices are accepted if stale NVS data is present. */
        if((timeout == 60U) || (timeout == 300U) || (timeout == 900U) ||
           (timeout == 1800U))
        {
            s_sleep_timeout_seconds = timeout;
        }
    }
    if(handle != 0)
    {
        nvs_close(handle);
    }
    power_reset_idle_();
}

static void power_save_timeout_(void)
{
    nvs_handle_t handle;
    if(nvs_open(POOM_MENU_SLEEP_NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK)
    {
        (void)nvs_set_u32(handle, POOM_MENU_SLEEP_NVS_KEY, s_sleep_timeout_seconds);
        (void)nvs_commit(handle);
        nvs_close(handle);
    }
    power_reset_idle_();
}

static const char *power_timeout_label_(uint32_t timeout_seconds)
{
    switch(timeout_seconds)
    {
        case 60U: return "1 MIN";
        case 300U: return "5 MIN";
        case 900U: return "15 MIN";
        case 1800U: return "30 MIN";
        default: return "OFF";
    }
}

static uint8_t power_timeout_index_(uint32_t timeout_seconds)
{
    static const uint32_t choices[] = {0U, 60U, 300U, 900U, 1800U};
    uint8_t index = 0U;

    while((index + 1U < (sizeof(choices) / sizeof(choices[0]))) &&
          (choices[index] != timeout_seconds))
    {
        ++index;
    }
    return (choices[index] == timeout_seconds) ? index : 0U;
}

static uint32_t power_timeout_from_index_(uint8_t index)
{
    static const uint32_t choices[] = {0U, 60U, 300U, 900U, 1800U};
    if(index >= (sizeof(choices) / sizeof(choices[0])))
    {
        return 0U;
    }
    return choices[index];
}
#endif

/**
 * @brief Internal helper for `detach_menu`.
 *
 * @return void
 */
static void detach_menu_(void)
{
    if (s_detached)
    {
        return;
    }
    s_detached = true;

    if (s_input_subscribed)
    {
        (void)poom_sbus_unsubscribe_cb("input/button", on_button_any_, NULL);
        s_input_subscribed = false;
    }

    poom_button_sound_suspend();
}

/**
 * @brief Internal helper for `on_menu_resume`.
 *
 * @param[in] msg Parameter passed to the function.
 * @param[in] user Parameter passed to the function.
 * @return void
 */
static void on_menu_resume_(const poom_sbus_msg_t *msg, void *user)
{
    (void)msg;
    (void)user;

    if (!s_detached)
    {
        return;
    }

    s_detached = false;
    if (!s_input_subscribed)
    {
        (void)poom_sbus_subscribe_cb("input/button", on_button_any_, NULL);
        s_input_subscribed = true;
    }

    poom_button_sound_resume();
#if CONFIG_IDF_TARGET_ESP32C5
    power_reset_idle_();
#endif
}

/**
 * @brief Draws the current module state.
 *
 * @param[in] x Parameter passed to the function.
 * @param[in] y Parameter passed to the function.
 * @param[in] c Parameter passed to the function.
 * @param[in] color Parameter passed to the function.
 * @param[in] bg Parameter passed to the function.
 * @return void
 */
static void draw_char_(int16_t x, int16_t y, char c, uint8_t color, uint8_t bg)
{
    if (c < 0x20 || c > 0x7E)
    {
        c = '?';
    }

    const uint16_t base = (uint16_t)(c - 0x20) * 5u;

    for (int16_t col = 0; col < 5; col++)
    {
        const uint8_t line = poom_arduboy_font5x7[base + (uint16_t)col];
        for (int16_t row = 0; row < 7; row++)
        {
            const bool on = ((line & (uint8_t)(1u << row)) != 0u);
            poom_arduboy_draw_pixel((int16_t)(x + col), (int16_t)(y + row), on ? color : bg);
        }
    }

    for (int16_t row = 0; row < 7; row++)
    {
        poom_arduboy_draw_pixel((int16_t)(x + 5), (int16_t)(y + row), bg);
    }
}

/**
 * @brief Draws the current module state.
 *
 * @param[in] x Parameter passed to the function.
 * @param[in] y Parameter passed to the function.
 * @param[in] text Parameter passed to the function.
 * @param[in] color Parameter passed to the function.
 * @param[in] bg Parameter passed to the function.
 * @return void
 */
static void draw_text_(int16_t x, int16_t y, const char *text, uint8_t color, uint8_t bg)
{
    if (text == NULL)
    {
        return;
    }

    for (const char *p = text; *p; ++p)
    {
        draw_char_(x, y, *p, color, bg);
        x = (int16_t)(x + 6);
    }
}

/**
 * @brief Draws the module header.
 *
 * @param[in] title Parameter passed to the function.
 * @return void
 */
static void draw_header_(const char *title)
{
    poom_arduboy_fill_rect(0, 0, ARDUBOY_WIDTH, 11, WHITE);
    draw_text_(2, 2, title ? title : "MENU", BLACK, WHITE);
}

/**
 * @brief Draws the current module state.
 *
 * @param[in] left Parameter passed to the function.
 * @param[in] right Parameter passed to the function.
 * @return void
 */
static void draw_footer_(const char *left, const char *right)
{
    poom_arduboy_fill_rect(0, 54, ARDUBOY_WIDTH, 10, BLACK);
    if (left)
    {
        draw_text_(0, 56, left, WHITE, BLACK);
    }
    if (right)
    {
        draw_text_(80, 56, right, WHITE, BLACK);
    }
}

// ==============================================================
// Actions (migrated from the legacy app-pack submenu wrappers)
// ==============================================================

__attribute__((weak)) void poom_menu_launch_app(uint8_t mode, uint8_t app)
{
    poom_menu_launch_msg_t msg = {.mode = mode, .app = app};
    (void)poom_sbus_publish(POOM_MENU_LAUNCH_TOPIC, &msg, sizeof(msg), 0);
}


/**
 * @brief Internal helper for `action_deauth`.
 *
 * @return void
 */
static void action_deauth_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    app_deauth();
}

static void action_wifi_(poom_wifi_action_t action)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_wifi_action_show(action);
}
static void action_bad_msg_(void) { action_wifi_(POOM_WIFI_ACTION_BAD_MSG); }
static void action_assoc_sleep_(void) { action_wifi_(POOM_WIFI_ACTION_ASSOC_SLEEP); }
static void action_quiet_time_(void) { action_wifi_(POOM_WIFI_ACTION_QUIET); }
static void action_channel_switch_(void) { action_wifi_(POOM_WIFI_ACTION_CHANNEL_SWITCH); }
static void action_sae_commit_(void) { action_wifi_(POOM_WIFI_ACTION_SAE_COMMIT); }
static void action_probe_flood_(void) { action_wifi_(POOM_WIFI_ACTION_PROBE_REQUEST); }
static void action_ap_clone_spam_(void) { action_wifi_(POOM_WIFI_ACTION_AP_CLONE); }
static void action_findmy_beep_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_findmy_beep_show();
}

/**
 * @brief Internal helper for `action_deauth_detector`.
 *
 * @return void
 */
static void action_deauth_detector_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    app_deauth_detector();
}

/**
 * @brief Internal helper for `action_fox_hunt`.
 *
 * @return void
 */
static void action_fox_hunt_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    app_fox_hunt();
}



/**
 * @brief Internal helper for `action_karma`.
 *
 * @return void
 */
static void action_karma_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_karma_init();
}

/**
 * @brief Internal helper for `action_spam_wifi`.
 *
 * @return void
 */
static void action_spam_wifi_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_ssid_spam_init();
}

/**
 * @brief Internal helper for `action_captive`.
 *
 * @return void
 */
static void action_captive_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_captive_display();
}

/**
 * @brief Internal helper for `action_ble_spam`.
 *
 * @return void
 */
static void action_ble_spam_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_ble_spam_display();
}

/**
 * @brief Internal helper for `action_tracker`.
 *
 * @return void
 */
static void action_ble_detector_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_ble_detector_show();
}

/**
 * @brief Opens the Wi-Fi device detector.
 *
 * @return void
 */
static void action_wifi_detector_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_wifi_detector_show();
}

static void action_handshake_vault_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_handshake_vault_show();
}

static void action_poomgotchi_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_poomgotchi_show();
}

#if CONFIG_SOC_IEEE802154_SUPPORTED && CONFIG_IEEE802154_ENABLED
/** @brief Open the authorized Zigbee reconnaissance and testing application. */
static void action_zigbee_pentest_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_zigbee_recon_show();
}

/** @brief Open the bounded Zigbee ACK laboratory test. */
static void action_zigbee_isolation_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_zigbee_isolation_show();
}
#endif

/**
 * @brief Internal helper for `action_pcap_snf`.
 *
 * @return void
 */
static void action_pcap_snf_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_poom_pcap_show();
}

/**
 * @brief Internal helper for `action_sniffer_rt`.
 *
 * @return void
 */
static void action_sniffer_rt_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_sniffer_rt_show();
}

/**
 * @brief Internal helper for `action_security_audit`.
 *
 * @return void
 */
static void action_security_audit_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_security_audit_show();
}

/**
 * @brief Internal helper for `action_arp`.
 *
 * @return void
 */
static void action_arp_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_poom_wifi_arp_show();
}

/**
 * @brief Internal helper for `action_cli_nfc`.
 *
 * @return void
 */
static void action_cli_nfc_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_cli_nfc();
}

#if CONFIG_OPENTHREAD_ENABLED && CONFIG_OPENTHREAD_CLI

/**
 * @brief Internal helper for `action_cli_ot`.
 *
 * @return void
 */
static void action_cli_ot_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_cli_ot();
}
#endif

#if CONFIG_ZB_ENABLED

/**
 * @brief Internal helper for `action_cli_zigbee`.
 *
 * @return void
 */
static void action_cli_zigbee_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_cli_zigbee();
}
#endif

/**
 * @brief Internal helper for `action_cli_web`.
 *
 * @return void
 */
static void action_cli_web_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_cli_web_show();
}

/**
 * @brief Loads internal data used by this module.
 *
 * @return void
 */
static void action_http_load_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_http_load_test_show();
}

/**
 * @brief Internal helper for `action_sniffer`.
 *
 * @return void
 */
static void action_sniffer_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_sniffer_device_show();
}

/**
 * @brief Internal helper for `action_midi`.
 *
 * @return void
 */
static void action_midi_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_midi_init();
}

/**
 * @brief Internal helper for `action_midi_harmony`.
 *
 * @return void
 */
static void action_midi_harmony_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_midi_harmony_init();
}

/**
 * @brief Internal helper for `action_tone`.
 *
 * @return void
 */
static void action_tone_(void)
{
    detach_menu_();
    buzzer_init(PIN_NUM_BUZZER);
    vTaskDelay(pdMS_TO_TICKS(180U));
    app_buzzer_menu();
}

/**
 * @brief Toggles the current runtime state.
 *
 * @return void
 */
static void action_btn_sound_toggle_(void)
{
    const bool cur = poom_button_sound_get_enabled_setting();
    (void)poom_button_sound_set_enabled_setting(!cur);
    update_btn_sound_label_();
}

#if CONFIG_IDF_TARGET_ESP32C5
/** Opens the combined timeout and manual deep-sleep controls. */
static void action_sleep_(void)
{
    power_reset_idle_();
    s_reorder_pick = 0U;
    s_sub_selected = power_timeout_index_(s_sleep_timeout_seconds);
    s_screen = POOM_MENU_SCREEN_SLEEP_TIME;
}

/**
 * @brief Stops local peripherals and enters C5 deep sleep.
 *
 * This runs only from Settings, after applications have returned to the main
 * menu. Deep sleep resets POOM on wake; it does not preserve an app session.
 */
static void power_off_enter_deep_sleep_(void)
{
    const gpio_num_t wake_pin = (gpio_num_t)LEFT_BUTTON_PIN;
    const uint64_t wake_mask = (1ULL << (uint32_t)wake_pin);
    gpio_config_t wake_cfg = {
        .pin_bit_mask = wake_mask,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    /* Leave no visible or audible peripheral active while the CPU is off. */
    poom_button_sound_suspend();
    poom_led_rainbow_deinit();
    buzzer_tone(0U, 0U);
    poom_arduboy_set_display_enabled(false);

    /* Flush FAT state and release the SD SPI bus when a card is in use. */
    if (sd_card_is_mounted())
    {
        (void)sd_card_unmount();
    }

    const bool wake_ok =
        (gpio_config(&wake_cfg) == ESP_OK) &&
        (esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL) == ESP_OK) &&
#if SOC_GPIO_SUPPORT_HP_PERIPH_PD_SLEEP_WAKEUP
        (esp_sleep_enable_gpio_wakeup_on_hp_periph_powerdown(wake_mask, ESP_GPIO_WAKEUP_GPIO_LOW) == ESP_OK);
#else
        /* The POOM release SDK snapshot predates the API rename. */
        (esp_deep_sleep_enable_gpio_wakeup(wake_mask, ESP_GPIO_WAKEUP_GPIO_LOW) == ESP_OK);
#endif
    if (!wake_ok)
    {
        /* Re-enable the screen so a configuration failure is visible. */
        poom_arduboy_set_display_enabled(true);
        poom_led_rainbow_init();
        poom_button_sound_resume();
        power_reset_idle_();
        s_screen = POOM_MENU_SCREEN_POWER_ERROR;
        return;
    }

    esp_deep_sleep_start();
}
#endif

/**
 * @brief Internal helper for `action_control_music`.
 *
 * @return void
 */
static void action_control_music_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_control_init();
}

/**
 * @brief Internal helper for `action_nfc`.
 *
 * @return void
 */
static void action_nfc_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_nfc_show();
}

static void action_picopass_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_picopass_show();
}

/**
 * @brief Internal helper for `action_wii`.
 *
 * @return void
 */
static void action_wii_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_air_ble_display();
}

/**
 * @brief Internal helper for `action_breakout`.
 *
 * @return void
 */
static void action_breakout_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    app_breakout_menu();
}

/**
 * @brief Internal helper for `action_game_slot`.
 *
 * @return void
 */
static void action_game_slot_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_poom_boot_policy_show();
}

/** Opens the HTTPS game catalog and SD downloader. */
static void action_game_store_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_poom_game_store_show();
}

/**
 * @brief Internal helper for `action_tiny_control`.
 *
 * @return void
 */
static void action_tiny_control_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    poom_ble_keyboard_set_keyboard_mode(true);
    menu_control_display();
    poom_ble_keyboard_start();
}

/**
 * @brief Internal helper for `action_plot`.
 *
 * @return void
 */
static void action_plot_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_plot_init();
}

/**
 * @brief Internal helper for `action_ble_scan`.
 *
 * @return void
 */
static void action_ble_scan_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    app_ble_scan();
}

/**
 * @brief Internal helper for `action_edge_ai`.
 *
 * @return void
 */
static void action_edge_ai_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_edge_impulse_show();
}

/**
 * @brief Internal helper for `action_files`.
 *
 * @return void
 */
static void action_files_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    app_sd_browser_menu();
}

/**
 * @brief Internal helper for `action_ir_universal`.
 *
 * @return void
 */
static void action_ir_universal_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_ir_universal_show();
}

static void action_remote_suite_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_remote_suite_show();
}

static void action_ir_identify_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_ir_identify_show();
}

/**
 * @brief Internal helper for `action_tv_off`.
 *
 * @return void
 */
static void action_tv_off_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_tv_off_show();
}


/**
 * @brief Internal helper for `action_dfu`.
 *
 * @return void
 */
static void action_dfu_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    dfu_start_task();
}

/**
 * @brief Internal helper for `action_fw_info`.
 *
 * @return void
 */
static void action_fw_info_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_fw_info_show();
}

/**
 * @brief Internal helper for `action_wifi_scan`.
 *
 * @return void
 */
static void action_wifi_scan_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_poom_wifi_scan_show();
}

static void action_wifi_profiles_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_wifi_profiles_show();
}

/**
 * @brief Internal helper for `action_nfc_tune`.
 *
 * @return void
 */
static void action_nfc_tune_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_nfc_tuning_show();
}

/**
 * @brief Internal helper for `action_scanner_core`.
 *
 * @return void
 */
static void action_scanner_core_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_scanner_core_show();
}

/** Opens the live Wi-Fi channel spectrum instrument. */
static void action_spectrum_(void)
{
    printf("[SPECTRUM] menu action\n");
    ESP_LOGI("poom_menu", "Opening BEAST > SPECTRUM");
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_spectrum_show();
}

/** Opens the passive multi-radio IoT observation summary. */
static void action_device_inspector_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_device_inspector_show();
}

/** Opens the passive Wi-Fi beacon consistency monitor. */
static void action_wifi_guard_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_wifi_guard_show();
}

static void action_wifi_recon_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_wifi_recon_show();
}

#if CONFIG_IDF_TARGET_ESP32C5 && CONFIG_ESP_WIFI_CSI_ENABLED
static void action_wifi_csi_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_wifi_csi_show();
}
#endif

/** Opens the ESP-NOW wardriving node for a Biscuit or JCMK core. */
static void action_wardrive_node_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_wardrive_node_show();
}

/**
 * @brief Internal helper for `action_imu_monitor`.
 *
 * @return void
 */
static void action_imu_monitor_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_imu_monitor_show();
}

/**
 * @brief Internal helper for `action_led_rgb`.
 *
 * @return void
 */
static void action_led_rgb_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_ws2812_color_show();
}

/**
 * @brief Internal helper for `action_reboot`.
 *
 * @return void
 */
static void action_reboot_(void)
{
    detach_menu_();

    poom_arduboy_clear();
    draw_text_(52, 28, "BOOT", WHITE, BLACK);
    poom_arduboy_display();

    vTaskDelay(pdMS_TO_TICKS(250U));
    esp_restart();
}

/**
 * @brief Internal helper for `action_droneid`.
 *
 * @return void
 */
static void action_droneid_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_poom_droneid_show();
}

/**
 * @brief Internal helper for `action_drone_scan`.
 *
 * @return void
 */
static void action_drone_scan_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_poom_drone_scan_show();
}

/**
 * @brief Internal helper for `action_drone_emul`.
 *
 * @return void
 */
static void action_drone_emul_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_poom_drone_emul_show();
}

/**
 * @brief Internal helper for `action_i2c_scan`.
 *
 * @return void
 */
static void action_i2c_scan_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_i2c_scan_show();
}

/**
 * @brief Internal helper for `action_lua`.
 *
 * @return void
 */
static void action_lua_(void)
{
    detach_menu_();
    vTaskDelay(pdMS_TO_TICKS(180U));
    menu_lua_show();
}

// ==============================================================
// Menu model (mirrors the app-pack categories)
// ==============================================================

static const poom_menu_item_t s_apps_beast[] = {
    {"CLI", action_cli_nfc_},
#if CONFIG_OPENTHREAD_ENABLED && CONFIG_OPENTHREAD_CLI
    {"OPENTHREAD CLI", action_cli_ot_},
#endif
    {"DEAUTH", action_deauth_},
    {"BAD MSG", action_bad_msg_},
    {"ASSOC SLEEP", action_assoc_sleep_},
    {"QUIET TIME", action_quiet_time_},
    {"CHANNEL SWITCH", action_channel_switch_},
    {"SAE COMMIT FLOOD", action_sae_commit_},
    {"PROBE REQUEST FLOOD", action_probe_flood_},
    {"AP CLONE SPAM", action_ap_clone_spam_},
    {"DEAUTH DET", action_deauth_detector_},
    {"FOX HUNT", action_fox_hunt_},
    {"KARMA", action_karma_},
    {"SPAM WIFI", action_spam_wifi_},
    {"SPAM BLE", action_ble_spam_},
    {"CAPTIVE PORTAL", action_captive_},
    {"TV OFF", action_tv_off_},
    {"BLE DETECT", action_ble_detector_},
    {"FIND MY BEEP", action_findmy_beep_},
    {"WIFI DETECT", action_wifi_detector_},
    {"HANDSHAKE VAULT", action_handshake_vault_},
    {"POOMGOTCHI", action_poomgotchi_},
    {"SNIFFER", action_pcap_snf_},
    {"SNNIFER RT", action_sniffer_rt_},
    {"SCAN CHANNELS", action_scanner_core_},
    {"SPECTRUM", action_spectrum_},
    {"DEVICE INSPECTOR", action_device_inspector_},
    {"WIFI GUARD", action_wifi_guard_},
    {"WIFI RECON", action_wifi_recon_},
#if CONFIG_IDF_TARGET_ESP32C5 && CONFIG_ESP_WIFI_CSI_ENABLED
    {"CSI RF MOTION", action_wifi_csi_},
#endif
    {"WARDRIVING NODE", action_wardrive_node_},
    {"SCAN NET", action_arp_},
    {"SECURITY AUDIT", action_security_audit_},
#if CONFIG_SOC_IEEE802154_SUPPORTED && CONFIG_IEEE802154_ENABLED
    {"ZB PENTEST", action_zigbee_pentest_},
    {"ZB ACK TEST", action_zigbee_isolation_},
#endif

#if CONFIG_ZB_ENABLED
    {"CLI ZIGBEE", action_cli_zigbee_},
#endif
    {"HTTP LOAD", action_http_load_},
    {"PROBE REQ", action_sniffer_},
};

static const poom_menu_item_t s_apps_zen[] = {
    {"MIDI", action_midi_},
//    {"HARMONY", action_midi_harmony_},
//    {"TONE", action_tone_},
    {"CONTROL", action_control_music_},
    {"NFC", action_nfc_},
    {"PICOPASS", action_picopass_},
    {"IR UNIV", action_ir_universal_},
    {"IR DISCOVERY", action_ir_identify_},
    {"REMOTE SUITE", action_remote_suite_},
    {"POOM WEB", action_cli_web_},
};

static const poom_menu_item_t s_apps_gamer[] = {
    {"GAME SLOT", action_game_slot_},
    {"GAME STORE", action_game_store_},
    //{"BREAKOUT", action_breakout_},
    {"TINY CONTROL", action_tiny_control_},
    {"WII", action_wii_},
};

static const poom_menu_item_t s_apps_maker[] = {
    {"PLOT", action_plot_},
    //{"BLE SCAN", action_ble_scan_},
    {"DRONE SCAN", action_drone_scan_},
    {"DRONE EMUL", action_drone_emul_},
    //{"DRONE ID", action_droneid_},
    {"I2C", action_i2c_scan_},
    {"LUA", action_lua_},
    {"EDGE AI", action_edge_ai_},
};

static const poom_menu_item_t s_apps_settings[] = {
    {s_btn_sound_label, action_btn_sound_toggle_},
    {"DFU", action_dfu_},
    {"FW INFO", action_fw_info_},
    {"MOVE MENU", action_open_reorder_picker_},
    {"RESET ORDER", action_confirm_reset_menu_order_},
//    {"IMU", action_imu_monitor_},
//    {"LED RGB", action_led_rgb_},
    //{"BOOT", action_reboot_},
    {"WI-FI", action_wifi_scan_},
    {"WIFI PROFILES", action_wifi_profiles_},
    //{"NFC TUNE", action_nfc_tune_},
    {"SD", action_files_},
#if CONFIG_IDF_TARGET_ESP32C5
    {"SLEEP", action_sleep_},
#endif
};

static const poom_menu_submenu_t s_submenus[] = {
    {.header = "THE BEAST", .items = s_apps_beast, .count = (uint8_t)(sizeof(s_apps_beast) / sizeof(s_apps_beast[0]))},
    {.header = "THE ZEN", .items = s_apps_zen, .count = (uint8_t)(sizeof(s_apps_zen) / sizeof(s_apps_zen[0]))},
    {.header = "THE GAMER", .items = s_apps_gamer, .count = (uint8_t)(sizeof(s_apps_gamer) / sizeof(s_apps_gamer[0]))},
    {.header = "THE MAKER", .items = s_apps_maker, .count = (uint8_t)(sizeof(s_apps_maker) / sizeof(s_apps_maker[0]))},
    {.header = "SETTINGS", .items = s_apps_settings, .count = (uint8_t)(sizeof(s_apps_settings) / sizeof(s_apps_settings[0]))},
};

/* Persist independent permutations, never application data or targets. */
#define MENU_MAX_ITEMS 48
#define MENU_ORDER_MODES 5
static uint8_t s_order[MENU_ORDER_MODES][MENU_MAX_ITEMS];
static bool s_reordering = false;
static uint8_t s_original[MENU_MAX_ITEMS];
static const char *s_order_keys[MENU_ORDER_MODES] = {"beast", "zen", "gamer", "maker", "settings"};

/*
 * Hidden apps, one bit per item index. Only the four app menus can hide items; SETTINGS
 * is left out so MOVE MENU, RESET ORDER and the rest can never disappear. Double-tap LEFT
 * in a list opens the full list, where LEFT hides or shows the selected app and A or B
 * closes it. Stored next to the order: NVS key "hide_<menu>" plus the SD backup.
 */
#define MENU_HIDE_MODES 4
_Static_assert(MENU_MAX_ITEMS <= 64, "hidden flags use a 64-bit mask");
static uint64_t s_hidden[MENU_HIDE_MODES];
static const char *s_hidden_keys[MENU_HIDE_MODES] = {"hide_beast", "hide_zen", "hide_gamer", "hide_maker"};
static volatile bool s_show_hidden = false;
static bool s_hidden_dirty = false;
static int64_t s_left_tap_us = 0;

static void menu_order_defaults_(uint8_t mode)
{
    const uint8_t n = s_submenus[mode].count < MENU_MAX_ITEMS ? s_submenus[mode].count : MENU_MAX_ITEMS;
    for (uint8_t i = 0; i < n; ++i) s_order[mode][i] = i;
}
static bool menu_order_valid_(uint8_t mode)
{
    uint64_t seen = 0;
    const uint8_t n = s_submenus[mode].count;
    if (n > MENU_MAX_ITEMS) return false;
    for (uint8_t i = 0; i < n; ++i) {
        uint8_t v = s_order[mode][i];
        if (v >= n || (seen & (1ULL << v))) return false;
        seen |= 1ULL << v;
    }
    return true;
}
/*
 * SD card backup of the menu order. NVS stays the primary copy so the menu never waits
 * for the card; the text file brings the order back after an NVS erase or a full flash,
 * and matches items by label so a firmware that adds or removes apps keeps the order of
 * the items that remain.
 */
#define MENU_ORDER_SD_DIR  "/sdcard/poom"
#define MENU_ORDER_SD_FILE MENU_ORDER_SD_DIR "/menu_order.txt"
#define MENU_ORDER_SD_TMP  MENU_ORDER_SD_DIR "/menu_order.tmp"
#define MENU_ORDER_LABEL_MAX 32

/* Mounts the SD card for a short settings access; unmount only if mounted here. */
static bool menu_order_sd_begin_(bool *mounted_here)
{
    *mounted_here = false;
    if (sd_card_is_mounted()) return true;
    if (sd_card_mount_lean() != ESP_OK) return false;
    *mounted_here = true;
    return true;
}
static void menu_order_sd_end_(bool mounted_here)
{
    if (mounted_here) (void)sd_card_unmount();
}
/* Label used in the file, without a trailing state word such as "BTN SOUND ON". */
static void menu_order_label_key_(const char *label, char *out)
{
    size_t len;
    (void)snprintf(out, MENU_ORDER_LABEL_MAX, "%s", label ? label : "");
    len = strlen(out);
    if (len > 3 && strcmp(&out[len - 3], " ON") == 0) out[len - 3] = '\0';
    else if (len > 4 && strcmp(&out[len - 4], " OFF") == 0) out[len - 4] = '\0';
}
/* Writes every menu's current order to the SD card. Failures only cost the backup. */
static void menu_order_backup_to_sd_(void)
{
    bool mounted_here;
    bool ok = true;
    struct stat st;
    char key[MENU_ORDER_LABEL_MAX];

    if (!menu_order_sd_begin_(&mounted_here)) {
        ESP_LOGW("poom_menu", "Menu order SD backup skipped: no SD card");
        return;
    }
    if (stat(MENU_ORDER_SD_DIR, &st) != 0) (void)mkdir(MENU_ORDER_SD_DIR, 0775);
    FILE *f = fopen(MENU_ORDER_SD_TMP, "w");
    if (f == NULL) {
        ok = false;
    } else {
        ok = fputs("# POOM menu order backup, restored when the order in NVS is lost.\n", f) >= 0;
        for (uint8_t mode = 0; ok && mode < MENU_ORDER_MODES; ++mode) {
            if (s_submenus[mode].count > MENU_MAX_ITEMS || !menu_order_valid_(mode)) continue;
            ok = fprintf(f, "[%s]\n", s_order_keys[mode]) >= 0;
            for (uint8_t pos = 0; ok && pos < s_submenus[mode].count; ++pos) {
                menu_order_label_key_(s_submenus[mode].items[s_order[mode][pos]].label, key);
                ok = fprintf(f, "%s\n", key) >= 0;
            }
        }
        /* Hidden apps get their own sections, which firmware without this feature skips. */
        for (uint8_t mode = 0; ok && mode < MENU_HIDE_MODES; ++mode) {
            if (s_hidden[mode] == 0 || s_submenus[mode].count > MENU_MAX_ITEMS) continue;
            ok = fprintf(f, "[%s]\n", s_hidden_keys[mode]) >= 0;
            for (uint8_t i = 0; ok && i < s_submenus[mode].count; ++i) {
                if (!(s_hidden[mode] & (1ULL << i))) continue;
                menu_order_label_key_(s_submenus[mode].items[i].label, key);
                ok = fprintf(f, "%s\n", key) >= 0;
            }
        }
        if (fclose(f) != 0) ok = false;
        if (ok) {
            /* FAT cannot rename over an existing file. */
            (void)remove(MENU_ORDER_SD_FILE);
            ok = rename(MENU_ORDER_SD_TMP, MENU_ORDER_SD_FILE) == 0;
        } else {
            (void)remove(MENU_ORDER_SD_TMP);
        }
    }
    if (!ok) ESP_LOGW("poom_menu", "Menu order SD backup failed");
    menu_order_sd_end_(mounted_here);
}
/*
 * Restores the modes flagged in `wanted` from the SD backup. Items found in the file keep
 * their saved position; items the file does not name are appended in default order.
 * Returns a mask of the restored modes and sets *sd_ok when the card could be read.
 */
static uint8_t menu_order_restore_from_sd_(uint8_t wanted, uint8_t hide_wanted, bool *sd_ok)
{
    bool mounted_here;
    uint64_t used[MENU_ORDER_MODES] = {0};
    uint8_t pos[MENU_ORDER_MODES] = {0};
    uint8_t found = 0;
    int mode = -1;
    int hmode = -1;
    char line[MENU_ORDER_LABEL_MAX + 8];
    char key[MENU_ORDER_LABEL_MAX];

    *sd_ok = false;
    if (!menu_order_sd_begin_(&mounted_here)) return 0;
    *sd_ok = true;
    /* A readable card without a hidden section means nothing was hidden. */
    for (uint8_t m = 0; m < MENU_HIDE_MODES; ++m)
        if (hide_wanted & (1U << m)) s_hidden[m] = 0;

    FILE *f = fopen(MENU_ORDER_SD_FILE, "r");
    if (f == NULL) f = fopen(MENU_ORDER_SD_TMP, "r");
    if (f != NULL) {
        while (fgets(line, sizeof(line), f) != NULL) {
            size_t len = strlen(line);
            while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' || line[len - 1] == ' '))
                line[--len] = '\0';
            if (len == 0 || line[0] == '#') continue;
            if (line[0] == '[' && line[len - 1] == ']') {
                line[len - 1] = '\0';
                mode = -1;
                hmode = -1;
                for (uint8_t m = 0; m < MENU_ORDER_MODES; ++m) {
                    if ((wanted & (1U << m)) && s_submenus[m].count <= MENU_MAX_ITEMS &&
                        strcmp(&line[1], s_order_keys[m]) == 0) {
                        mode = m;
                        found |= (uint8_t)(1U << m);
                    }
                }
                for (uint8_t m = 0; m < MENU_HIDE_MODES; ++m) {
                    if ((hide_wanted & (1U << m)) && s_submenus[m].count <= MENU_MAX_ITEMS &&
                        strcmp(&line[1], s_hidden_keys[m]) == 0) {
                        hmode = m;
                    }
                }
                continue;
            }
            if (hmode >= 0) {
                for (uint8_t i = 0; i < s_submenus[hmode].count; ++i) {
                    menu_order_label_key_(s_submenus[hmode].items[i].label, key);
                    if (strcmp(key, line) == 0) {
                        s_hidden[hmode] |= 1ULL << i;
                        break;
                    }
                }
                continue;
            }
            if (mode < 0) continue;
            for (uint8_t i = 0; i < s_submenus[mode].count; ++i) {
                if (used[mode] & (1ULL << i)) continue;
                menu_order_label_key_(s_submenus[mode].items[i].label, key);
                if (strcmp(key, line) == 0) {
                    s_order[mode][pos[mode]++] = i;
                    used[mode] |= 1ULL << i;
                    break;
                }
            }
        }
        (void)fclose(f);
    }
    menu_order_sd_end_(mounted_here);

    for (uint8_t m = 0; m < MENU_ORDER_MODES; ++m) {
        if (!(found & (1U << m))) continue;
        for (uint8_t i = 0; i < s_submenus[m].count; ++i)
            if (!(used[m] & (1ULL << i))) s_order[m][pos[m]++] = i;
        if (!menu_order_valid_(m)) {
            menu_order_defaults_(m);
            found &= (uint8_t)~(1U << m);
        }
    }
    return found;
}
static void menu_order_save_nvs_(uint8_t mode);
static void menu_hidden_save_nvs_(uint8_t mode);
static void menu_order_load_(void)
{
    const esp_err_t init_err = nvs_flash_init();
    if (init_err != ESP_OK) {
        ESP_LOGE("poom_menu", "Menu order NVS init failed: %s", esp_err_to_name(init_err));
        for (uint8_t mode = 0; mode < MENU_ORDER_MODES; ++mode) menu_order_defaults_(mode);
        return;
    }
    nvs_handle_t h;
    uint8_t missing = 0;
    uint8_t hide_missing = 0;
    esp_err_t open_err = nvs_open("menu_order", NVS_READONLY, &h);
    bool ok = open_err == ESP_OK;
    if (!ok && open_err != ESP_ERR_NVS_NOT_FOUND)
        ESP_LOGW("poom_menu", "Menu order load unavailable: %s", esp_err_to_name(open_err));
    for (uint8_t mode = 0; mode < MENU_ORDER_MODES; ++mode) {
        menu_order_defaults_(mode);
        if (ok && s_submenus[mode].count <= MENU_MAX_ITEMS) {
            size_t n = s_submenus[mode].count;
            if (nvs_get_blob(h, s_order_keys[mode], s_order[mode], &n) != ESP_OK ||
                n != s_submenus[mode].count || !menu_order_valid_(mode)) {
                menu_order_defaults_(mode);
                missing |= (uint8_t)(1U << mode);
            }
        } else {
            missing |= (uint8_t)(1U << mode);
        }
        if (mode < MENU_HIDE_MODES) {
            /* One byte per item; a length that no longer matches the app list means a
             * firmware with other apps, so the SD backup (matched by label) decides. */
            uint8_t flags[MENU_MAX_ITEMS];
            size_t hn = s_submenus[mode].count;
            s_hidden[mode] = 0;
            if (ok && s_submenus[mode].count <= MENU_MAX_ITEMS &&
                nvs_get_blob(h, s_hidden_keys[mode], flags, &hn) == ESP_OK &&
                hn == s_submenus[mode].count) {
                for (uint8_t i = 0; i < hn; ++i)
                    if (flags[i] != 0) s_hidden[mode] |= 1ULL << i;
            } else {
                hide_missing |= (uint8_t)(1U << mode);
            }
        }
    }
    if (ok) nvs_close(h);

    if (missing != 0 || hide_missing != 0) {
        bool sd_ok = false;
        const uint8_t restored = menu_order_restore_from_sd_(missing, hide_missing, &sd_ok);
        /* Once the card has been read, store the result in NVS so later boots skip the SD. */
        if (sd_ok) {
            for (uint8_t mode = 0; mode < MENU_ORDER_MODES; ++mode)
                if (missing & (1U << mode)) menu_order_save_nvs_(mode);
            for (uint8_t mode = 0; mode < MENU_HIDE_MODES; ++mode)
                if (hide_missing & (1U << mode)) menu_hidden_save_nvs_(mode);
        }
        if (restored != 0) ESP_LOGI("poom_menu", "Menu order restored from SD backup");
    }
}
static void menu_order_save_nvs_(uint8_t mode)
{
    nvs_handle_t h;
    if (mode >= MENU_ORDER_MODES || !menu_order_valid_(mode)) return;
    esp_err_t err = nvs_open("menu_order", NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, s_order_keys[mode], s_order[mode], s_submenus[mode].count);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK)
        ESP_LOGE("poom_menu", "Menu order save failed (%s): %s", s_order_keys[mode], esp_err_to_name(err));
}
static void menu_hidden_save_nvs_(uint8_t mode)
{
    nvs_handle_t h;
    uint8_t flags[MENU_MAX_ITEMS];
    const uint8_t n = mode < MENU_HIDE_MODES ? s_submenus[mode].count : 0;
    if (n == 0 || n > MENU_MAX_ITEMS) return;
    for (uint8_t i = 0; i < n; ++i) flags[i] = (s_hidden[mode] & (1ULL << i)) ? 1U : 0U;
    esp_err_t err = nvs_open("menu_order", NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, s_hidden_keys[mode], flags, n);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK)
        ESP_LOGE("poom_menu", "Hidden apps save failed (%s): %s", s_hidden_keys[mode], esp_err_to_name(err));
}
static void menu_order_save_(uint8_t mode)
{
    menu_order_save_nvs_(mode);
    menu_order_backup_to_sd_();
}
static void action_open_reorder_picker_(void)
{
    s_reorder_pick = 0;
    s_reorder_from_settings = false;
    s_screen = POOM_MENU_SCREEN_REORDER_PICK;
    s_flash_timer = 0;
}
/* Destructive reset occurs only after an explicit confirmation. */
static void action_confirm_reset_menu_order_(void)
{
    s_screen = POOM_MENU_SCREEN_RESET_CONFIRM;
    s_flash_timer = 0;
}

static void menu_order_reset_all_(void)
{
    for (uint8_t mode = 0; mode < MENU_ORDER_MODES; ++mode)
    {
        menu_order_defaults_(mode);
        menu_order_save_nvs_(mode);
    }
    menu_order_backup_to_sd_();
}

static uint8_t menu_order_index_(uint8_t mode, uint8_t position)
{
    return mode < MENU_ORDER_MODES && menu_order_valid_(mode) ? s_order[mode][position] : position;
}
static void menu_order_swap_(uint8_t mode, uint8_t from, uint8_t to)
{
    uint8_t v = s_order[mode][from];
    s_order[mode][from] = s_order[mode][to];
    s_order[mode][to] = v;
}

/*
 * List rows. While the full list is open every item has a row; otherwise hidden items are
 * skipped. s_sub_selected and s_sub_scroll count rows, s_order counts positions.
 */
static bool menu_item_hidden_(uint8_t mode, uint8_t item)
{
    return mode < MENU_HIDE_MODES && item < 64U && (s_hidden[mode] & (1ULL << item)) != 0;
}
static bool menu_pos_shown_(uint8_t mode, uint8_t pos)
{
    return s_show_hidden || !menu_item_hidden_(mode, menu_order_index_(mode, pos));
}
static uint8_t menu_row_count_(uint8_t mode)
{
    const uint8_t total = s_submenus[mode % MENU_ORDER_MODES].count;
    uint8_t rows = 0;
    for (uint8_t pos = 0; pos < total; ++pos)
        if (menu_pos_shown_(mode, pos)) rows++;
    return rows;
}
/* Position of a row in s_order, or the item count when there is no such row. */
static uint8_t menu_row_pos_(uint8_t mode, uint8_t row)
{
    const uint8_t total = s_submenus[mode % MENU_ORDER_MODES].count;
    for (uint8_t pos = 0; pos < total; ++pos) {
        if (!menu_pos_shown_(mode, pos)) continue;
        if (row == 0) return pos;
        row--;
    }
    return total;
}
static uint8_t menu_pos_row_(uint8_t mode, uint8_t pos)
{
    uint8_t row = 0;
    for (uint8_t p = 0; p < pos; ++p)
        if (menu_pos_shown_(mode, p)) row++;
    return row;
}

/* Opens the full list with the same app still selected. */
static void menu_hide_open_(void)
{
    const uint8_t mode = s_sub_mode;
    const uint8_t pos = menu_row_count_(mode) ? menu_row_pos_(mode, s_sub_selected) : 0U;
    s_left_tap_us = 0;
    s_hidden_dirty = false;
    s_flash_timer = 0;
    s_sub_selected = pos < s_submenus[mode].count ? pos : 0U;
    s_show_hidden = true;
}
static void menu_hide_toggle_(void)
{
    const uint8_t mode = s_sub_mode;
    if (mode >= MENU_HIDE_MODES || s_sub_selected >= s_submenus[mode].count) return;
    const uint8_t item = menu_order_index_(mode, s_sub_selected);
    if (item >= 64U) return;
    s_hidden[mode] ^= 1ULL << item;
    s_hidden_dirty = true;
}
/* Closes the full list, saves any change and selects the nearest app still shown. */
static void menu_hide_close_(void)
{
    const uint8_t mode = s_sub_mode;
    const uint8_t total = s_submenus[mode].count;
    uint8_t pos = s_sub_selected;
    uint8_t row = 0;

    s_show_hidden = false;
    s_left_tap_us = 0;
    if (s_hidden_dirty) {
        s_hidden_dirty = false;
        menu_hidden_save_nvs_(mode);
        menu_order_backup_to_sd_();
    }
    if (pos >= total) pos = 0;
    while (pos < total && !menu_pos_shown_(mode, pos)) pos++;
    if (pos >= total) {
        pos = s_sub_selected < total ? s_sub_selected : total;
        while (pos > 0 && !menu_pos_shown_(mode, (uint8_t)(pos - 1U))) pos--;
        pos = pos > 0 ? (uint8_t)(pos - 1U) : 0U;
    }
    if (total > 0 && menu_pos_shown_(mode, pos)) row = menu_pos_row_(mode, pos);
    s_sub_scroll = 0;
    s_sub_selected = row;
}

/**
 * @brief Internal helper for `submenu_for_mode`.
 *
 * @param[in] mode Parameter passed to the function.
 * @return const poom_menu_submenu_t *
 */
static const poom_menu_submenu_t *submenu_for_mode_(uint8_t mode)
{
    const uint8_t count = poom_menu_mode_count();
    if (count == 0u)
    {
        return &s_submenus[0];
    }
    return &s_submenus[mode % count];
}

// ==============================================================
// Renderers
// ==============================================================

/**
 * @brief Draws the current module state.
 *
 * @param[in] anim_tick Parameter passed to the function.
 * @return void
 */
static void draw_bottom_mini_arrows_main_(uint8_t anim_tick)
{
    const int16_t nudge = (int16_t)(anim_tick & 1u);
    const int16_t y = 56;

    const int16_t lx = (int16_t)(2 - nudge);
    poom_arduboy_fill_triangle((int16_t)(lx + 4), (int16_t)(y + 3), lx, y, lx, (int16_t)(y + 6), WHITE);

    const int16_t rx = (int16_t)(118 + nudge);
    poom_arduboy_fill_triangle((int16_t)(rx + 4), (int16_t)(y + 3), rx, y, rx, (int16_t)(y + 6), WHITE);
}

/**
 * @brief Draws the current module state.
 *
 * @param[in] count Parameter passed to the function.
 * @param[in] current_index Parameter passed to the function.
 * @return void
 */
static void draw_bottom_pager_main_(uint8_t count, uint8_t current_index)
{
    const int16_t spacing = 9;
    const int16_t span = (count > 0u) ? (int16_t)((count - 1u) * (uint8_t)spacing) : 0;
    const int16_t start_x = (int16_t)(28 - (span / 2));
    const int16_t y = 60;

    for (uint8_t i = 0; i < count; ++i)
    {
        const int16_t x = (int16_t)(start_x + (int16_t)spacing * (int16_t)i);
        if (i == current_index)
        {
            poom_arduboy_fill_rect(x, (int16_t)(y - 1), 3, 3, WHITE);
        }
        else
        {
            poom_arduboy_draw_pixel((int16_t)(x + 1), y, WHITE);
        }
    }
}

/**
 * @brief Renders the current module state.
 *
 * @return void
 */
static void render_main_(void)
{
    const int16_t top_y = 8;
    const int16_t bottom_y = 55;
    const int16_t split_x = 63;

    const uint8_t anim_tick = (uint8_t)(s_arrow_tick >> POOM_MENU_ANIM_SHIFT);

    const uint8_t *title = poom_menu_mode_title(s_mode_index);
    const uint8_t *icon = poom_menu_mode_icon(s_mode_index);
    static const int8_t icon_hover_offset[8] = {0, 1, 2, 1, 0, 1, 2, 1};
    const int16_t icon_y = (int16_t)icon_hover_offset[anim_tick & 0x07u];

    poom_arduboy_clear();

    poom_arduboy_fill_rect(0, (int16_t)(top_y + 1), split_x, (int16_t)(bottom_y - top_y - 1), BLACK);
    poom_arduboy_fill_rect((int16_t)(split_x + 1),
                           (int16_t)(top_y + 1),
                           (int16_t)(ARDUBOY_WIDTH - split_x - 2),
                           (int16_t)(bottom_y - top_y - 1),
                           BLACK);

    Sprites_drawOverwrite(0, (int16_t)(top_y + 1), title, 0);

    poom_arduboy_draw_fast_hline(0, top_y, ARDUBOY_WIDTH, WHITE);
    poom_arduboy_draw_fast_hline(0, bottom_y, ARDUBOY_WIDTH, WHITE);
    poom_arduboy_draw_fast_vline(0, top_y, (int16_t)(bottom_y - top_y + 1), WHITE);
    poom_arduboy_draw_fast_vline(split_x, top_y, (int16_t)(bottom_y - top_y + 1), WHITE);
    poom_arduboy_draw_fast_vline((int16_t)(ARDUBOY_WIDTH - 1), top_y, (int16_t)(bottom_y - top_y + 1), WHITE);

    poom_arduboy_draw_rect((int16_t)(split_x + 1),
                           (int16_t)(top_y + 1),
                           (int16_t)(ARDUBOY_WIDTH - split_x - 2),
                           (int16_t)(bottom_y - top_y - 1),
                           WHITE);

    poom_arduboy_fill_rect(0, 0, ARDUBOY_WIDTH, top_y, BLACK);
    poom_arduboy_set_cursor(2, 1);
    (void)poom_arduboy_print("<<");

    poom_arduboy_fill_rect(0, (int16_t)(bottom_y + 1), ARDUBOY_WIDTH,
                           (int16_t)(ARDUBOY_HEIGHT - (bottom_y + 1)), BLACK);
    draw_bottom_pager_main_(poom_menu_mode_count(), s_mode_index);
    draw_bottom_mini_arrows_main_(anim_tick);
    poom_arduboy_set_cursor(84, 57);
    (void)poom_arduboy_print("SELECT");

    Sprites_drawOverwrite(split_x, icon_y, icon, 0);

    poom_arduboy_set_cursor(84, 57);
    (void)poom_arduboy_print("SELECT");

    poom_arduboy_display();
}

/**
 * @brief Renders the current module state.
 *
 * @return void
 */
static void render_submenu_(void)
{
    const uint8_t anim_tick = (uint8_t)(s_arrow_tick >> POOM_MENU_ANIM_SHIFT);
    const bool flash_sel = (s_flash_timer > 0u) && ((anim_tick & 1u) != 0u);

    const poom_menu_submenu_t *sub = submenu_for_mode_(s_sub_mode);
    const bool show_hidden = s_show_hidden;
    const uint8_t total = menu_row_count_(s_sub_mode);

    uint8_t selected = s_sub_selected;
    uint8_t scroll = s_sub_scroll;

    if (total == 0u)
    {
        selected = 0;
        scroll = 0;
    }
    else
    {
        if (selected >= total)
        {
            selected = (uint8_t)(total - 1u);
        }

        const uint8_t visible = POOM_MENU_SUB_VISIBLE_ROWS;
        if (selected < scroll)
        {
            scroll = selected;
        }
        else if (selected >= (uint8_t)(scroll + visible))
        {
            scroll = (uint8_t)(selected - (visible - 1u));
        }

        const uint8_t max_scroll = (total > visible) ? (uint8_t)(total - visible) : 0u;
        if (scroll > max_scroll)
        {
            scroll = max_scroll;
        }
    }

    s_sub_selected = selected;
    s_sub_scroll = scroll;

    poom_arduboy_clear();
    if (show_hidden)
    {
        char header[24];
        (void)snprintf(header, sizeof(header), "HIDE: %s", sub->header);
        draw_header_(header);
    }
    else
    {
        draw_header_(sub->header);
    }

    for (uint8_t row = 0; row < POOM_MENU_SUB_VISIBLE_ROWS; ++row)
    {
        const uint8_t idx = (uint8_t)(scroll + row);
        if (idx >= total)
        {
            break;
        }

        const int16_t y = (int16_t)(POOM_MENU_SUB_LIST_Y0 + (int16_t)row * POOM_MENU_SUB_ROW_STEP);
        const bool sel = (idx == selected);

        const bool pulse_off = sel && flash_sel;
        if (sel && !pulse_off)
        {
            poom_arduboy_fill_rect(0, (int16_t)(y - 1), 128, POOM_MENU_SUB_HILITE_H, WHITE);
        }

        const uint8_t fg = (sel && !pulse_off) ? BLACK : WHITE;
        const uint8_t bg = (sel && !pulse_off) ? WHITE : BLACK;

        const uint8_t item = menu_order_index_(s_sub_mode, menu_row_pos_(s_sub_mode, idx));
        if (item >= sub->count)
        {
            break;
        }
        if (sel && s_reordering) draw_text_(2, y, ">", fg, bg);
        if (menu_item_hidden_(s_sub_mode, item))
        {
            char hidden_label[MENU_ORDER_LABEL_MAX + 3];
            (void)snprintf(hidden_label, sizeof(hidden_label), "[%s]", sub->items[item].label);
            draw_text_(2, y, hidden_label, fg, bg);
        }
        else
        {
            draw_text_((sel && s_reordering) ? 10 : 2, y, sub->items[item].label, fg, bg);
        }
    }

    if (total == 0u)
    {
        draw_text_(2, 24, "ALL APPS HIDDEN", WHITE, BLACK);
        draw_text_(2, 36, "TAP L TWICE: SHOW", WHITE, BLACK);
    }

    if (show_hidden)
    {
        const uint8_t sel_item = menu_order_index_(s_sub_mode, selected);
        draw_footer_(menu_item_hidden_(s_sub_mode, sel_item) ? "L SHOW" : "L HIDE", "B DONE");
    }
    else
    {
        if (total == 0u && !s_reordering)
        {
            draw_footer_("", "B BACK");
        }
        else
        {
            draw_footer_(s_reordering ? "A SAVE" : "A SEL", s_reordering ? "B CANCEL" : (s_sub_mode < MENU_ORDER_MODES ? "R MOVE" : "B BACK"));
        }
    }
    poom_arduboy_display();
}

/**
 * @brief Internal helper for `enter_submenu`.
 *
 * @return void
 */
static void render_reset_confirmation_(void)
{
    poom_arduboy_clear();
    draw_header_("RESET ORDER?");
    draw_text_(2, 15, "RESET ALL MENU", WHITE, BLACK);
    draw_text_(2, 26, "ORDERS TO DEFAULT?", WHITE, BLACK);
    draw_text_(2, 38, "CANNOT BE UNDONE", WHITE, BLACK);
    draw_footer_("A YES", "B NO");
    poom_arduboy_display();
}

#if CONFIG_IDF_TARGET_ESP32C5
/** Shows the only possible failure before returning to Settings. */
static void render_power_error_(void)
{
    poom_arduboy_clear();
    draw_header_("DEEP SLEEP");
    draw_text_(2, 20, "WAKE PIN ERROR", WHITE, BLACK);
    draw_text_(2, 31, "COULD NOT SLEEP", WHITE, BLACK);
    draw_footer_("", "B BACK");
    poom_arduboy_display();
}

/** Draws the combined deep-sleep settings screen. */
static void render_sleep_time_(void)
{
    char time_line[22];
    const bool time_selected = (s_reorder_pick == 0U);
    const bool sleep_selected = !time_selected;

    if(s_sub_selected > 4U)
    {
        s_sub_selected = 0U;
    }
    if(s_reorder_pick > 1U)
    {
        s_reorder_pick = 0U;
    }
    (void)snprintf(time_line, sizeof(time_line), "TIME  %s",
                   power_timeout_label_(power_timeout_from_index_(s_sub_selected)));

    poom_arduboy_clear();
    draw_header_("SLEEP");
    if(time_selected)
    {
        poom_arduboy_fill_rect(0, 15, ARDUBOY_WIDTH, POOM_MENU_SUB_HILITE_H, WHITE);
    }
    draw_text_(2, 16, time_line, time_selected ? BLACK : WHITE,
               time_selected ? WHITE : BLACK);
    if(sleep_selected)
    {
        poom_arduboy_fill_rect(0, 25, ARDUBOY_WIDTH, POOM_MENU_SUB_HILITE_H, WHITE);
    }
    draw_text_(2, 26, "SLEEP NOW", sleep_selected ? BLACK : WHITE,
               sleep_selected ? WHITE : BLACK);
    draw_footer_("A SELECT", "B BACK");
    poom_arduboy_display();
}
#endif

static void render_reorder_picker_(void)
{
    static const char *const categories[4] = {"THE BEAST", "THE ZEN", "THE GAMER", "THE MAKER"};
    poom_arduboy_clear();
    draw_header_("MOVE MENU");
    for (uint8_t i = 0; i < 4; ++i)
    {
        const int16_t y = (int16_t)(POOM_MENU_SUB_LIST_Y0 + i * POOM_MENU_SUB_ROW_STEP);
        const bool selected = (i == s_reorder_pick);
        if (selected) poom_arduboy_fill_rect(0, (int16_t)(y - 1), 128, POOM_MENU_SUB_HILITE_H, WHITE);
        draw_text_(2, y, categories[i], selected ? BLACK : WHITE, selected ? WHITE : BLACK);
    }
    draw_footer_("A SEL", "B BACK");
    poom_arduboy_display();
}

static void enter_submenu_(void)
{
    s_reordering = false;
    s_show_hidden = false;
    s_left_tap_us = 0;
    s_sub_mode = s_mode_index;
    s_sub_selected = 0;
    s_sub_scroll = 0;
    s_flash_timer = 0;
    s_screen = POOM_MENU_SCREEN_SUBMENU;
}

/**
 * @brief Internal helper for `back_to_main`.
 *
 * @return void
 */
static void back_to_main_(void)
{
    s_reordering = false;
    s_left_tap_us = 0;
    s_screen = POOM_MENU_SCREEN_MAIN;
    s_flash_timer = 0;
}

/**
 * @brief Internal helper for `wrap_index`.
 *
 * @param[in] current Parameter passed to the function.
 * @param[in] delta Parameter passed to the function.
 * @param[in] total Parameter passed to the function.
 * @return uint8_t
 */
static uint8_t wrap_index_(uint8_t current, int delta, uint8_t total)
{
    int next;

    if (total == 0u)
    {
        return 0u;
    }

    next = ((int)current + delta) % (int)total;
    if (next < 0)
    {
        next += (int)total;
    }

    return (uint8_t)next;
}

/**
 * @brief Internal helper for `main_move`.
 *
 * @param[in] delta Parameter passed to the function.
 * @return void
 */
static void main_move_(int delta)
{
    const uint8_t count = poom_menu_mode_count();

    if (count == 0u)
    {
        return;
    }

    s_mode_index = wrap_index_(s_mode_index, delta, count);
}

/**
 * @brief Internal helper for `submenu_move`.
 *
 * @param[in] delta Parameter passed to the function.
 * @return void
 */
static void submenu_move_(int delta)
{
    const uint8_t total = menu_row_count_(s_sub_mode);
    if (total == 0u)
    {
        return;
    }

    uint8_t previous = s_sub_selected;
    if (s_reordering) {
        /* Do not wrap a picked item from the first row to the last. */
        if ((delta < 0 && previous == 0) || (delta > 0 && previous == total - 1u)) return;
        s_sub_selected = (uint8_t)((int)previous + delta);
        /* Swap the two shown rows; hidden apps between them keep their place. */
        menu_order_swap_(s_sub_mode, menu_row_pos_(s_sub_mode, previous), menu_row_pos_(s_sub_mode, s_sub_selected));
    } else {
        s_sub_selected = wrap_index_(s_sub_selected, delta, total);
    }
}

/**
 * @brief Handles the current module action.
 *
 * @return void
 */
static void submenu_select_(void)
{
    const poom_menu_submenu_t *sub = submenu_for_mode_(s_sub_mode);
    if (menu_row_count_(s_sub_mode) == 0u)
    {
        return;
    }

    const uint8_t idx = menu_row_pos_(s_sub_mode, s_sub_selected);
    if (idx >= sub->count)
    {
        return;
    }

    const uint8_t app_index = menu_order_index_(s_sub_mode, idx);
    poom_menu_launch_app(s_sub_mode, app_index);

    poom_menu_action_fn fn = sub->items[app_index].on_select;
    if (fn != NULL)
    {
        fn();
    }

    s_flash_timer = POOM_MENU_FLASH_FRAMES;
}

/**
 * @brief Handles button events for this module.
 *
 * @param[in] msg Parameter passed to the function.
 * @param[in] user Parameter passed to the function.
 * @return void
 */
static void on_button_any_(const poom_sbus_msg_t *msg, void *user)
{
    (void)user;
    if (msg == NULL || msg->len < sizeof(button_event_msg_t))
    {
        return;
    }

    button_event_msg_t ev;
    memcpy(&ev, msg->data, sizeof(ev));

    /* The driver's own double click (gap under 60 ms) also opens the full list. */
    const bool left_double = (ev.button == BUTTON_LEFT) && (ev.event == BUTTON_DOUBLE_CLICK) &&
                             (s_screen == POOM_MENU_SCREEN_SUBMENU);
    if (ev.event != BUTTON_SINGLE_CLICK && !left_double)
    {
        return;
    }

#if CONFIG_IDF_TARGET_ESP32C5
    power_reset_idle_();

    if (s_screen == POOM_MENU_SCREEN_SLEEP_TIME)
    {
        if (ev.button == BUTTON_B)
        {
            s_screen = POOM_MENU_SCREEN_SUBMENU;
        }
        else if (ev.button == BUTTON_UP)
        {
            s_reorder_pick = 0U;
        }
        else if (ev.button == BUTTON_DOWN)
        {
            s_reorder_pick = 1U;
        }
        else if((ev.button == BUTTON_A) && (s_reorder_pick == 1U))
        {
            power_off_enter_deep_sleep_();
        }
        else if((ev.button == BUTTON_A) && (s_reorder_pick == 0U))
        {
            s_sub_selected = (uint8_t)((s_sub_selected + 1U) % 5U);
            s_sleep_timeout_seconds = power_timeout_from_index_(s_sub_selected);
            power_save_timeout_();
        }
        return;
    }

    if (s_screen == POOM_MENU_SCREEN_POWER_ERROR)
    {
        if (ev.button == BUTTON_B)
        {
            s_screen = POOM_MENU_SCREEN_SLEEP_TIME;
        }
        return;
    }
#endif

    if (s_screen == POOM_MENU_SCREEN_RESET_CONFIRM)
    {
        if (ev.button == BUTTON_A)
        {
            menu_order_reset_all_();
            s_screen = POOM_MENU_SCREEN_SUBMENU;
        }
        else if (ev.button == BUTTON_B)
        {
            s_screen = POOM_MENU_SCREEN_SUBMENU;
        }
        return;
    }

    if (s_screen == POOM_MENU_SCREEN_REORDER_PICK)
    {
        if (ev.button == BUTTON_B) { s_screen = POOM_MENU_SCREEN_SUBMENU; return; }
        if (ev.button == BUTTON_UP) s_reorder_pick = (uint8_t)((s_reorder_pick + 3U) % 4U);
        else if (ev.button == BUTTON_DOWN) s_reorder_pick = (uint8_t)((s_reorder_pick + 1U) % 4U);
        else if (ev.button == BUTTON_A)
        {
            s_sub_mode = s_reorder_pick;
            s_sub_selected = 0;
            s_sub_scroll = 0;
            s_flash_timer = 0;
            memcpy(s_original, s_order[s_sub_mode], s_submenus[s_sub_mode].count);
            s_reordering = true;
            s_reorder_from_settings = true;
            s_screen = POOM_MENU_SCREEN_SUBMENU;
        }
        return;
    }

    if (s_screen == POOM_MENU_SCREEN_MAIN)
    {
        const uint8_t count = poom_menu_mode_count();
        if (count == 0u)
        {
            return;
        }

        if (ev.button == BUTTON_RIGHT)
        {
            main_move_(+1);
        }
        else if (ev.button == BUTTON_LEFT)
        {
            main_move_(-1);
        }
        else if (ev.button == BUTTON_A)
        {
            enter_submenu_();
        }

        return;
    }

    /* Full list open: LEFT hides or shows the selected app, A or B closes the list. */
    if (s_show_hidden)
    {
        if (ev.button == BUTTON_LEFT && !left_double) menu_hide_toggle_();
        else if (ev.button == BUTTON_UP) submenu_move_(-1);
        else if (ev.button == BUTTON_DOWN) submenu_move_(+1);
        else if (ev.button == BUTTON_A || ev.button == BUTTON_B) menu_hide_close_();
        return;
    }

    if (ev.button == BUTTON_LEFT)
    {
        if (s_reordering || s_sub_mode >= MENU_HIDE_MODES)
        {
            return;
        }
        const int64_t now_us = esp_timer_get_time();
        if (left_double ||
            (s_left_tap_us != 0 && (now_us - s_left_tap_us) <= (int64_t)POOM_MENU_DOUBLE_TAP_MS * 1000))
        {
            menu_hide_open_();
        }
        else
        {
            s_left_tap_us = now_us;
        }
        return;
    }
    s_left_tap_us = 0;

    if (ev.button == BUTTON_B)
    {
        if (s_reordering) {
            memcpy(s_order[s_sub_mode], s_original, s_submenus[s_sub_mode].count);
            s_reordering = false;
            if (s_reorder_from_settings) {
                s_reorder_from_settings = false;
                s_sub_mode = 4;
                s_sub_selected = 0;
                for (uint8_t pos = 0; pos < s_submenus[4].count; ++pos)
                {
                    if (menu_order_index_(4, pos) == 3U) { s_sub_selected = pos; break; }
                }
                s_sub_scroll = 0;
            }
            return;
        }
        back_to_main_();
        return;
    }

    if (ev.button == BUTTON_UP)
    {
        submenu_move_(-1);
    }
    else if (ev.button == BUTTON_DOWN)
    {
        submenu_move_(+1);
    }
    else if (ev.button == BUTTON_RIGHT && s_sub_mode < MENU_ORDER_MODES && menu_row_count_(s_sub_mode) > 0u)
    {
        if (!s_reordering) {
            memcpy(s_original, s_order[s_sub_mode], s_submenus[s_sub_mode].count);
            s_reordering = true;
        }
    }
    else if (ev.button == BUTTON_A)
    {
        if (s_reordering) {
            menu_order_save_(s_sub_mode);
            s_reordering = false;
            if (s_reorder_from_settings) {
                s_reorder_from_settings = false;
                s_sub_mode = 4;
                s_sub_selected = 0;
                for (uint8_t pos = 0; pos < s_submenus[4].count; ++pos)
                {
                    if (menu_order_index_(4, pos) == 3U) { s_sub_selected = pos; break; }
                }
                s_sub_scroll = 0;
            }
        } else submenu_select_();
    }
}

// ==============================================================
// Task
// ==============================================================

/**
 * @brief Runs the internal task for this module.
 *
 * @param[in] arg Parameter passed to the function.
 * @return void
 */
static void menu_task_(void *arg)
{
    (void)arg;

    for (;;)
    {
        s_arrow_tick++;

        if (s_detached)
        {
            vTaskDelay(k_yield_delay);
            continue;
        }

#if CONFIG_IDF_TARGET_ESP32C5
        if((s_sleep_timeout_seconds != 0U) &&
           ((uint32_t)(power_now_ms_() - s_last_menu_activity_ms) >=
            (s_sleep_timeout_seconds * 1000U)))
        {
            power_off_enter_deep_sleep_();
        }
#endif

        if (s_screen == POOM_MENU_SCREEN_SUBMENU)
        {
            render_submenu_();
        }
        else if (s_screen == POOM_MENU_SCREEN_REORDER_PICK)
        {
            render_reorder_picker_();
        }
        else if (s_screen == POOM_MENU_SCREEN_RESET_CONFIRM)
        {
            render_reset_confirmation_();
        }
#if CONFIG_IDF_TARGET_ESP32C5
        else if (s_screen == POOM_MENU_SCREEN_POWER_ERROR)
        {
            render_power_error_();
        }
        else if (s_screen == POOM_MENU_SCREEN_SLEEP_TIME)
        {
            render_sleep_time_();
        }
#endif
        else
        {
            render_main_();
        }

        if (s_flash_timer > 0u)
        {
            s_flash_timer--;
        }

        vTaskDelay(k_yield_delay);
    }
}

void app_poom_menu_principal(void)
{
    static bool started = false;
    if (started)
    {
        return;
    }
    started = true;

    poom_arduboy_begin();

    poom_led_rainbow_init();

    poom_button_sound_init();
    menu_order_load_();
    update_btn_sound_label_();
#if CONFIG_IDF_TARGET_ESP32C5
    power_load_timeout_();
#endif

    (void)xTaskCreate(menu_task_, "poom_menu", 4096, NULL, 5, &s_menu_task);

    (void)poom_sbus_register_topic(POOM_MENU_RESUME_TOPIC);
    (void)poom_sbus_subscribe_cb(POOM_MENU_RESUME_TOPIC, on_menu_resume_, NULL);

    (void)poom_sbus_subscribe_cb("input/button", on_button_any_, NULL);
    s_input_subscribed = true;
}
