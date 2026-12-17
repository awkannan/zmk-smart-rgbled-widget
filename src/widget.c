#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/led.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>

#include <zmk/battery.h>
#include <zmk/ble.h>
#include <zmk/endpoints.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/ble_active_profile_changed.h>
#include <zmk/events/endpoint_changed.h>
#include <zmk/events/layer_state_changed.h>
#include <zmk/events/split_peripheral_status_changed.h>
#include <zmk/events/activity_state_changed.h>
#include <zmk/keymap.h>
#include <zmk/split/bluetooth/peripheral.h>
#include <zmk/rgb_underglow.h>

#include <zmk/split/central.h>

#include <zephyr/logging/log.h>

#include <zmk_smart_rgbled_widget/widget.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#if !DT_HAS_CHOSEN(zmk_underglow)

#error "A zmk,underglow chosen node must be declared"

#endif

#define COLOR_RESET -1

BUILD_ASSERT(!(SHOW_LAYER_CHANGE && SHOW_LAYER_COLORS),
             "CONFIG_SMART_RGBLED_WIDGET_SHOW_LAYER_CHANGE and CONFIG_SMART_RGBLED_WIDGET_SHOW_LAYER_COLORS "
             "are mutually exclusive");

// map from color values to names, for logging
static const char *color_names[] = {"black", "red",     "green", "yellow",
                                    "blue",  "magenta", "cyan",  "white"};

static const struct zmk_led_hsb color_def[8] = {
    {0,0,0},
    {0,100,100},
    {120,100,100},
    {60,100,100},
    {240,100,100},
    {300,100,100},
    {180,100,100},
    {0,0,100}
};

#if SHOW_LAYER_COLORS
static const uint8_t layer_color_idx[] = {
    CONFIG_SMART_RGBLED_WIDGET_LAYER_0_COLOR,  CONFIG_SMART_RGBLED_WIDGET_LAYER_1_COLOR,
    CONFIG_SMART_RGBLED_WIDGET_LAYER_2_COLOR,  CONFIG_SMART_RGBLED_WIDGET_LAYER_3_COLOR,
    CONFIG_SMART_RGBLED_WIDGET_LAYER_4_COLOR,  CONFIG_SMART_RGBLED_WIDGET_LAYER_5_COLOR,
    CONFIG_SMART_RGBLED_WIDGET_LAYER_6_COLOR,  CONFIG_SMART_RGBLED_WIDGET_LAYER_7_COLOR,
    CONFIG_SMART_RGBLED_WIDGET_LAYER_8_COLOR,  CONFIG_SMART_RGBLED_WIDGET_LAYER_9_COLOR,
    CONFIG_SMART_RGBLED_WIDGET_LAYER_10_COLOR, CONFIG_SMART_RGBLED_WIDGET_LAYER_11_COLOR,
    CONFIG_SMART_RGBLED_WIDGET_LAYER_12_COLOR, CONFIG_SMART_RGBLED_WIDGET_LAYER_13_COLOR,
    CONFIG_SMART_RGBLED_WIDGET_LAYER_14_COLOR, CONFIG_SMART_RGBLED_WIDGET_LAYER_15_COLOR,
    CONFIG_SMART_RGBLED_WIDGET_LAYER_16_COLOR, CONFIG_SMART_RGBLED_WIDGET_LAYER_17_COLOR,
    CONFIG_SMART_RGBLED_WIDGET_LAYER_18_COLOR, CONFIG_SMART_RGBLED_WIDGET_LAYER_19_COLOR,
    CONFIG_SMART_RGBLED_WIDGET_LAYER_20_COLOR, CONFIG_SMART_RGBLED_WIDGET_LAYER_21_COLOR,
    CONFIG_SMART_RGBLED_WIDGET_LAYER_22_COLOR, CONFIG_SMART_RGBLED_WIDGET_LAYER_23_COLOR,
    CONFIG_SMART_RGBLED_WIDGET_LAYER_24_COLOR, CONFIG_SMART_RGBLED_WIDGET_LAYER_25_COLOR,
    CONFIG_SMART_RGBLED_WIDGET_LAYER_26_COLOR, CONFIG_SMART_RGBLED_WIDGET_LAYER_27_COLOR,
    CONFIG_SMART_RGBLED_WIDGET_LAYER_28_COLOR, CONFIG_SMART_RGBLED_WIDGET_LAYER_29_COLOR,
    CONFIG_SMART_RGBLED_WIDGET_LAYER_30_COLOR, CONFIG_SMART_RGBLED_WIDGET_LAYER_31_COLOR,
};
#endif

// log shorthands
#define LOG_CONN_CENTRAL(index, status, color_label)                                               \
    LOG_INF("Profile %d %s, blinking %s", index, status,                                           \
            color_names[CONFIG_SMART_RGBLED_WIDGET_CONN_COLOR_##color_label])
#define LOG_CONN_PERIPHERAL(status, color_label)                                                   \
    LOG_INF("Peripheral %s, blinking %s", status,                                                  \
            color_names[CONFIG_SMART_RGBLED_WIDGET_CONN_COLOR_##color_label])
#define LOG_BATTERY(battery_level, color_label)                                                    \
    LOG_INF("Battery level %d, blinking %s", battery_level,                                        \
            color_names[CONFIG_SMART_RGBLED_WIDGET_BATTERY_COLOR_##color_label])

// a blink work item as specified by the color and duration
struct blink_item {
    uint8_t color;
    uint32_t duration_ms;
    uint32_t sleep_ms;
};

// flag to indicate whether the initial boot up sequence is complete
static bool initialized = false;

// ZMK's underglow effect enum is private to rgb_underglow.c; "solid" is effect 0.
#define SMART_RGBLED_UNDERGLOW_EFFECT_SOLID 0

// The user's underglow state, saved before showing an indicator and restored afterwards.
// Only what the widget changes is saved: color, effect and on/off (it never touches speed).
struct underglow_snapshot {
    struct zmk_led_hsb color;
    int effect;
    bool on;
};
static struct underglow_snapshot cached_state;

// Read the current underglow state using only ZMK's public API: calc_hue(0) and
// calc_effect(0) return the current color / effect without changing anything.
static void save_underglow_state(struct underglow_snapshot *snap) {
    bool on = false;
    if (zmk_rgb_underglow_get_state(&on) != 0) {
        on = false; // no underglow device
    }
    snap->on = on;
    snap->color = zmk_rgb_underglow_calc_hue(0);
    snap->effect = zmk_rgb_underglow_calc_effect(0);
}

int8_t led_current_color = COLOR_RESET;

static void set_rgb_leds(int8_t color, uint32_t duration_ms) {
    LOG_DBG("called color: %d, duration %d", color, duration_ms);
    if (led_current_color == COLOR_RESET && color != COLOR_RESET){
        //moving from reset state to non reset state -> save rgb state
        save_underglow_state(&cached_state);
        LOG_DBG("saving underglow state: on %d, effect: %d",
            cached_state.on, cached_state.effect);
    }

    //change state based on color now
    if(color == COLOR_RESET && led_current_color != COLOR_RESET){
        LOG_DBG("restoring underglow state: on %d, effect: %d",
            cached_state.on, cached_state.effect);

        zmk_rgb_underglow_set_hsb(cached_state.color);
        zmk_rgb_underglow_select_effect(cached_state.effect);
        if(cached_state.on){
            zmk_rgb_underglow_on();
        } else {
            zmk_rgb_underglow_off();
        }
    } else if(color != COLOR_RESET) {
        zmk_rgb_underglow_select_effect(SMART_RGBLED_UNDERGLOW_EFFECT_SOLID);
        zmk_rgb_underglow_set_hsb(color_def[color]);
        if(color != 0){
            zmk_rgb_underglow_on();
        } else {
            zmk_rgb_underglow_off();
        }
    }

    if (duration_ms > 0) {
        k_sleep(K_MSEC(duration_ms));
    }
    led_current_color = color;
}

// define message queue of blink work items, that will be processed by a
// separate thread
K_MSGQ_DEFINE(led_msgq, sizeof(struct blink_item), 16, 1);

static void indicate_connectivity_internal(void) {
    struct blink_item blink = {.duration_ms = CONFIG_SMART_RGBLED_WIDGET_CONN_BLINK_MS};

#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
#if IS_ENABLED(CONFIG_ZMK_BLE)
    uint8_t profile_index = zmk_ble_active_profile_index();
#endif

    switch (zmk_endpoint_get_selected().transport) {
    case ZMK_TRANSPORT_USB: // USB connected and selected
#if IS_ENABLED(CONFIG_SMART_RGBLED_WIDGET_CONN_SHOW_USB)
        LOG_INF("USB connected, blinking %s", color_names[CONFIG_SMART_RGBLED_WIDGET_CONN_COLOR_USB]);
        blink.color = CONFIG_SMART_RGBLED_WIDGET_CONN_COLOR_USB;
        break;
#endif
    case ZMK_TRANSPORT_BLE: // BLE connected and selected
#if IS_ENABLED(CONFIG_ZMK_BLE)
        LOG_CONN_CENTRAL(profile_index, "connected", CONNECTED);
        blink.color = CONFIG_SMART_RGBLED_WIDGET_CONN_COLOR_CONNECTED;
        break;
#endif
    default: // ZMK_TRANSPORT_NONE, neither BLE nor USB connected
#if IS_ENABLED(CONFIG_ZMK_BLE)
        if (zmk_endpoint_get_preferred_transport() != ZMK_TRANSPORT_NONE &&
            zmk_ble_active_profile_is_open()) {
            LOG_CONN_CENTRAL(profile_index, "open", ADVERTISING);
            blink.color = CONFIG_SMART_RGBLED_WIDGET_CONN_COLOR_ADVERTISING;
            break;
        }
#endif
        LOG_CONN_CENTRAL(-1, "no endpoints connected", DISCONNECTED);
        blink.color = CONFIG_SMART_RGBLED_WIDGET_CONN_COLOR_DISCONNECTED;
        break;
    }
#elif IS_ENABLED(CONFIG_ZMK_SPLIT_BLE)
    if (zmk_split_bt_peripheral_is_connected()) {
        LOG_CONN_PERIPHERAL("connected", CONNECTED);
        blink.color = CONFIG_SMART_RGBLED_WIDGET_CONN_COLOR_CONNECTED;
    } else {
        LOG_CONN_PERIPHERAL("not connected", DISCONNECTED);
        blink.color = CONFIG_SMART_RGBLED_WIDGET_CONN_COLOR_DISCONNECTED;
    }
#endif

    k_msgq_put(&led_msgq, &blink, K_NO_WAIT);
}

static int led_output_listener_cb(const zmk_event_t *eh) {
    if (initialized) {
        indicate_connectivity();
    }
    return 0;
}

// debouncing to ignore all but last connectivity event, to prevent repeat blinks
static struct k_work_delayable indicate_connectivity_work;
static void indicate_connectivity_cb(struct k_work *work) { indicate_connectivity_internal(); }
void indicate_connectivity() { k_work_reschedule(&indicate_connectivity_work, K_MSEC(16)); }

ZMK_LISTENER(led_output_listener, led_output_listener_cb);

#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
// run led_output_listener_cb on endpoint and BLE profile change (on central)
#if IS_ENABLED(CONFIG_SMART_RGBLED_WIDGET_CONN_SHOW_USB)
ZMK_SUBSCRIPTION(led_output_listener, zmk_endpoint_changed);
#endif
#if IS_ENABLED(CONFIG_ZMK_BLE)
ZMK_SUBSCRIPTION(led_output_listener, zmk_ble_active_profile_changed);
#endif // IS_ENABLED(CONFIG_ZMK_BLE)
#elif IS_ENABLED(CONFIG_ZMK_SPLIT_BLE)
// run led_output_listener_cb on peripheral status change event
ZMK_SUBSCRIPTION(led_output_listener, zmk_split_peripheral_status_changed);
#endif

#if IS_ENABLED(CONFIG_ZMK_BATTERY_REPORTING)
static inline uint8_t get_battery_color(uint8_t battery_level) {
    if (battery_level == 0) {
        LOG_INF("Battery level undetermined (zero), blinking %s",
                color_names[CONFIG_SMART_RGBLED_WIDGET_BATTERY_COLOR_MISSING]);
        return CONFIG_SMART_RGBLED_WIDGET_BATTERY_COLOR_MISSING;
    }
    if (battery_level >= CONFIG_SMART_RGBLED_WIDGET_BATTERY_LEVEL_HIGH) {
        LOG_BATTERY(battery_level, HIGH);
        return CONFIG_SMART_RGBLED_WIDGET_BATTERY_COLOR_HIGH;
    }
    if (battery_level >= CONFIG_SMART_RGBLED_WIDGET_BATTERY_LEVEL_LOW) {
        LOG_BATTERY(battery_level, MEDIUM);
        return CONFIG_SMART_RGBLED_WIDGET_BATTERY_COLOR_MEDIUM;
    }
    LOG_BATTERY(battery_level, LOW);
    return CONFIG_SMART_RGBLED_WIDGET_BATTERY_COLOR_LOW;
}

void indicate_battery(void) {
    struct blink_item blink = {.duration_ms = CONFIG_SMART_RGBLED_WIDGET_BATTERY_BLINK_MS};
    int retry = 0;

#if IS_ENABLED(CONFIG_SMART_RGBLED_WIDGET_BATTERY_SHOW_SELF) ||                                          \
    IS_ENABLED(CONFIG_SMART_RGBLED_WIDGET_BATTERY_SHOW_PERIPHERALS)
    uint8_t battery_level = zmk_battery_state_of_charge();
    while (battery_level == 0 && retry++ < 10) {
        k_sleep(K_MSEC(100));
        battery_level = zmk_battery_state_of_charge();
    };

    blink.color = get_battery_color(battery_level);
    k_msgq_put(&led_msgq, &blink, K_NO_WAIT);
#endif

#if IS_ENABLED(CONFIG_SMART_RGBLED_WIDGET_BATTERY_SHOW_PERIPHERALS) ||                                   \
    IS_ENABLED(CONFIG_SMART_RGBLED_WIDGET_BATTERY_SHOW_ONLY_PERIPHERALS)
    for (uint8_t i = 0; i < ZMK_SPLIT_BLE_PERIPHERAL_COUNT; i++) {
        uint8_t peripheral_level;
        int ret = zmk_split_central_get_peripheral_battery_level(i, &peripheral_level);
        if (ret == 0) {
            retry = 0;
            while (peripheral_level == 0 && retry++ < (CONFIG_SMART_RGBLED_WIDGET_BATTERY_BLINK_MS +
                                                       CONFIG_SMART_RGBLED_WIDGET_INTERVAL_MS) /
                                                          100) {
                k_sleep(K_MSEC(100));
                zmk_split_central_get_peripheral_battery_level(i, &peripheral_level);
            }

            LOG_INF("Got battery level for peripheral %d:", i);
            blink.color = get_battery_color(peripheral_level);
            k_msgq_put(&led_msgq, &blink, K_NO_WAIT);
        } else {
            LOG_ERR("Error looking up battery level for peripheral %d", i);
        }
    }
#endif
}

static int led_battery_listener_cb(const zmk_event_t *eh) {
    if (!initialized) {
        return 0;
    }

    // check if we are in critical battery levels at state change, blink if we are
    uint8_t battery_level = as_zmk_battery_state_changed(eh)->state_of_charge;

    if (battery_level > 0 && battery_level <= CONFIG_SMART_RGBLED_WIDGET_BATTERY_LEVEL_CRITICAL) {
        LOG_BATTERY(battery_level, CRITICAL);

        struct blink_item blink = {.duration_ms = CONFIG_SMART_RGBLED_WIDGET_BATTERY_BLINK_MS,
                                   .color = CONFIG_SMART_RGBLED_WIDGET_BATTERY_COLOR_CRITICAL};
        k_msgq_put(&led_msgq, &blink, K_NO_WAIT);
    }
    return 0;
}

// run led_battery_listener_cb on battery state change event
ZMK_LISTENER(led_battery_listener, led_battery_listener_cb);
ZMK_SUBSCRIPTION(led_battery_listener, zmk_battery_state_changed);
#endif // IS_ENABLED(CONFIG_ZMK_BATTERY_REPORTING)

int8_t led_layer_color = COLOR_RESET;
#if SHOW_LAYER_COLORS
void update_layer_color(void) {
    uint8_t index = zmk_keymap_highest_layer_active();

    if (led_layer_color != layer_color_idx[index]) {
        led_layer_color = layer_color_idx[index];
        struct blink_item color = {.color = led_layer_color};
        if(led_layer_color == COLOR_RESET){
            LOG_INF("Setting layer color to RESET for layer %d", index);
        } else {
            LOG_INF("Setting layer color to %s for layer %d", color_names[led_layer_color], index);
        }
        k_msgq_put(&led_msgq, &color, K_NO_WAIT);
    }
}

static int led_layer_color_listener_cb(const zmk_event_t *eh) {
    struct zmk_activity_state_changed *ev = as_zmk_activity_state_changed(eh);

    // check if this is indeed an activity state changed event
    if (ev != NULL) {
        switch (ev->state) {
        case ZMK_ACTIVITY_SLEEP:
            // smart LEDs drive the underglow strip: restore the user's underglow state
            // rather than forcing it off, so it is not persisted as "off" across sleep.
            // ZMK handles powering the strip down on sleep itself.
            LOG_INF("Detected sleep activity state, restoring underglow state");
            set_rgb_leds(COLOR_RESET, 0);
            break;
        default: // not handling IDLE and ACTIVE yet
            break;
        }
        return 0;
    }

    // it must be a layer change event instead
    if (initialized) {
        update_layer_color();
    }
    return 0;
}

// run layer_color_listener_cb on layer status change event and activity state event
ZMK_LISTENER(led_layer_color_listener, led_layer_color_listener_cb);
ZMK_SUBSCRIPTION(led_layer_color_listener, zmk_layer_state_changed);
ZMK_SUBSCRIPTION(led_layer_color_listener, zmk_activity_state_changed);
#endif // SHOW_LAYER_COLORS

#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
void indicate_layer(void) {
    uint8_t index = zmk_keymap_highest_layer_active();
    static const struct blink_item blink = {.duration_ms = CONFIG_SMART_RGBLED_WIDGET_LAYER_BLINK_MS,
                                            .color = CONFIG_SMART_RGBLED_WIDGET_LAYER_COLOR,
                                            .sleep_ms = CONFIG_SMART_RGBLED_WIDGET_LAYER_BLINK_MS};
    static const struct blink_item last_blink = {.duration_ms = CONFIG_SMART_RGBLED_WIDGET_LAYER_BLINK_MS,
                                                 .color = CONFIG_SMART_RGBLED_WIDGET_LAYER_COLOR};
    LOG_INF("Blinking %d times %s for layer change", index,
            color_names[CONFIG_SMART_RGBLED_WIDGET_LAYER_COLOR]);

    for (int i = 0; i < index; i++) {
        if (i < index - 1) {
            k_msgq_put(&led_msgq, &blink, K_NO_WAIT);
        } else {
            k_msgq_put(&led_msgq, &last_blink, K_NO_WAIT);
        }
    }
}
#endif // !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)

#if SHOW_LAYER_CHANGE
static struct k_work_delayable layer_indicate_work;

static int led_layer_listener_cb(const zmk_event_t *eh) {
    // ignore if not initialized yet or layer off events
    if (initialized && as_zmk_layer_state_changed(eh)->state) {
        k_work_reschedule(&layer_indicate_work, K_MSEC(CONFIG_SMART_RGBLED_WIDGET_LAYER_DEBOUNCE_MS));
    }
    return 0;
}

static void indicate_layer_cb(struct k_work *work) { indicate_layer(); }

ZMK_LISTENER(led_layer_listener, led_layer_listener_cb);
ZMK_SUBSCRIPTION(led_layer_listener, zmk_layer_state_changed);
#endif // SHOW_LAYER_CHANGE

extern void led_process_thread(void *d0, void *d1, void *d2) {
    ARG_UNUSED(d0);
    ARG_UNUSED(d1);
    ARG_UNUSED(d2);

    k_work_init_delayable(&indicate_connectivity_work, indicate_connectivity_cb);

#if SHOW_LAYER_CHANGE
    k_work_init_delayable(&layer_indicate_work, indicate_layer_cb);
#endif

    while (true) {
        // wait until a blink item is received and process it
        struct blink_item blink;
        k_msgq_get(&led_msgq, &blink, K_FOREVER);
        if (blink.duration_ms > 0) {
            LOG_DBG("Got a blink item from msgq, color %d, duration %d", blink.color,
                    blink.duration_ms);

            // Blink the leds, always using a separation blink
            // We don't know RGB state, so the separation blink is useful
            set_rgb_leds(0, CONFIG_SMART_RGBLED_WIDGET_INTERVAL_MS);
            set_rgb_leds(blink.color, blink.duration_ms);
            set_rgb_leds(0, CONFIG_SMART_RGBLED_WIDGET_INTERVAL_MS);

            // wait interval before processing another blink
            set_rgb_leds(led_layer_color,
                         blink.sleep_ms > 0 ? blink.sleep_ms : CONFIG_SMART_RGBLED_WIDGET_INTERVAL_MS);

        } else {
            LOG_DBG("Got a layer color item from msgq, color %d", blink.color);
            set_rgb_leds(blink.color, 0);
        }
    }
}

// define led_process_thread with stack size 1024, start running it 100 ms after
// boot
K_THREAD_DEFINE(led_process_tid, 1024, led_process_thread, NULL, NULL, NULL,
                K_LOWEST_APPLICATION_THREAD_PRIO, 0, 100);

extern void led_init_thread(void *d0, void *d1, void *d2) {
    ARG_UNUSED(d0);
    ARG_UNUSED(d1);
    ARG_UNUSED(d2);

#if IS_ENABLED(CONFIG_ZMK_BATTERY_REPORTING)
    // check and indicate battery level on thread start
    LOG_INF("Indicating initial battery status");

    indicate_battery();

    // wait until blink should be displayed for further checks
    k_sleep(K_MSEC(CONFIG_SMART_RGBLED_WIDGET_BATTERY_BLINK_MS + CONFIG_SMART_RGBLED_WIDGET_INTERVAL_MS));
#endif // IS_ENABLED(CONFIG_ZMK_BATTERY_REPORTING)

    // check and indicate current profile or peripheral connectivity status
    LOG_INF("Indicating initial connectivity status");
    indicate_connectivity();

#if SHOW_LAYER_COLORS
    LOG_INF("Setting initial layer color");
    update_layer_color();
#endif // SHOW_LAYER_COLORS

    initialized = true;
    LOG_INF("Finished initializing LED widget");
}

// run init thread on boot for initial battery+output checks
K_THREAD_DEFINE(led_init_tid, 1024, led_init_thread, NULL, NULL, NULL,
                K_LOWEST_APPLICATION_THREAD_PRIO, 0, 200);
