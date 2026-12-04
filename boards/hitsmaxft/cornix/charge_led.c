/*
 * Copyright (c) 2026 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 *
 * USB charging indicator for the Cornix WS2812 LEDs.
 *
 * - USB unplugged: LEDs off
 * - USB plugged in, battery not full: red
 * - USB plugged in, battery full: green
 *
 * VBUS is read straight from the nRF52840 POWER peripheral so this works on
 * halves that don't run the ZMK USB stack. The battery is sampled here rather
 * than relying on ZMK's battery reporting, because ZMK stops sampling once the
 * keyboard goes idle (which is exactly what happens while it sits charging).
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/init.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/logging/log.h>
#include <hal/nrf_power.h>

#include <zmk/workqueue.h>

LOG_MODULE_REGISTER(cornix_charge_led, CONFIG_ZMK_LOG_LEVEL);

#define STRIP_NODE DT_NODELABEL(led_strip)

#if !DT_NODE_HAS_STATUS(STRIP_NODE, okay)
#error "CONFIG_CORNIX_CHARGE_LED requires an enabled led_strip node (cornix_indicator shield)"
#endif

#if !DT_HAS_CHOSEN(zmk_battery)
#error "CONFIG_CORNIX_CHARGE_LED requires a zmk,battery chosen node"
#endif

#define NUM_PIXELS DT_PROP(STRIP_NODE, chain_length)
#define POLL_INTERVAL K_SECONDS(1)
#define BATTERY_SAMPLE_TICKS CONFIG_CORNIX_CHARGE_LED_BATTERY_INTERVAL
#define FULL_PCT CONFIG_CORNIX_CHARGE_LED_FULL_PERCENT
#define HYSTERESIS_PCT 5
#define BRIGHTNESS CONFIG_CORNIX_CHARGE_LED_BRIGHTNESS

enum charge_led_state {
    CHARGE_LED_UNKNOWN,
    CHARGE_LED_OFF,
    CHARGE_LED_CHARGING,
    CHARGE_LED_CHARGED,
};

static const struct device *const strip = DEVICE_DT_GET(STRIP_NODE);
static const struct device *const battery = DEVICE_DT_GET(DT_CHOSEN(zmk_battery));

static enum charge_led_state shown = CHARGE_LED_UNKNOWN;
static bool was_powered;
static bool is_full;
static int ticks_since_sample;

static void charge_led_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(charge_led_work, charge_led_work_handler);

static bool usb_powered(void) { return nrf_power_usbregstatus_vbusdet_get(NRF_POWER); }

static int read_battery_pct(void) {
    struct sensor_value soc;
    int rc = sensor_sample_fetch_chan(battery, SENSOR_CHAN_GAUGE_STATE_OF_CHARGE);

    if (rc == 0) {
        rc = sensor_channel_get(battery, SENSOR_CHAN_GAUGE_STATE_OF_CHARGE, &soc);
    }
    if (rc != 0) {
        LOG_WRN("Battery read failed: %d", rc);
        return rc;
    }
    return soc.val1;
}

static void show(enum charge_led_state state) {
    if (state == shown) {
        return;
    }

    // led_strip_update_rgb may scribble on the buffer, so rebuild it each time.
    struct led_rgb pixels[NUM_PIXELS];
    struct led_rgb color = {0};

    if (state == CHARGE_LED_CHARGING) {
        color.r = BRIGHTNESS;
    } else if (state == CHARGE_LED_CHARGED) {
        color.g = BRIGHTNESS;
    }

    for (int i = 0; i < NUM_PIXELS; i++) {
        pixels[i] = color;
    }

    int rc = led_strip_update_rgb(strip, pixels, NUM_PIXELS);
    if (rc != 0) {
        LOG_ERR("LED strip update failed: %d", rc);
        return;
    }

    LOG_DBG("Charge LED state %d -> %d", shown, state);
    shown = state;
}

static void update_full_state(void) {
    int pct = read_battery_pct();

    if (pct < 0) {
        return;
    }

    // Hysteresis keeps the LED from flickering between red and green when the
    // voltage hovers right around the threshold.
    if (pct >= FULL_PCT) {
        is_full = true;
    } else if (pct < FULL_PCT - HYSTERESIS_PCT) {
        is_full = false;
    }
}

static void charge_led_work_handler(struct k_work *work) {
    bool powered = usb_powered();

    if (powered) {
        if (!was_powered || ++ticks_since_sample >= BATTERY_SAMPLE_TICKS) {
            ticks_since_sample = 0;
            update_full_state();
        }
        show(is_full ? CHARGE_LED_CHARGED : CHARGE_LED_CHARGING);
    } else {
        is_full = false;
        show(CHARGE_LED_OFF);
    }

    was_powered = powered;
    k_work_schedule_for_queue(zmk_workqueue_lowprio_work_q(), &charge_led_work, POLL_INTERVAL);
}

static int charge_led_init(void) {
    if (!device_is_ready(strip)) {
        LOG_ERR("LED strip device not ready");
        return -ENODEV;
    }
    if (!device_is_ready(battery)) {
        LOG_ERR("Battery device not ready");
        return -ENODEV;
    }

    // Run on the same low-priority queue ZMK uses for battery sampling so the
    // two never hit the ADC at the same time.
    k_work_schedule_for_queue(zmk_workqueue_lowprio_work_q(), &charge_led_work, K_SECONDS(1));
    return 0;
}

SYS_INIT(charge_led_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
