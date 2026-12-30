#include "board.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "board";

#if CONFIG_ZELLO_BOARD_TDISPLAY_P4 || CONFIG_ZELLO_BOARD_WIO_TRACKER_L2

// PCA9535-style 16-bit I/O expander: the P4's XL9535 and the Wio Tracker L2's
// PCA9555 share the register map. Pin n is bit n (IO0..IO7, then IO10..IO17).
#define EXP_REG_IN0  0x00
#define EXP_REG_OUT0 0x02
#define EXP_REG_CFG0 0x06  // 1 = input

static i2c_master_dev_handle_t s_exp;
static SemaphoreHandle_t s_exp_lock;
static uint16_t s_out, s_cfg;  // shadow registers

static esp_err_t exp_write16(uint8_t reg, uint16_t v)
{
    uint8_t buf[3] = {reg, v & 0xff, v >> 8};
    return i2c_master_transmit(s_exp, buf, sizeof(buf), 100);
}

static esp_err_t exp_read16(uint8_t reg, uint16_t *v)
{
    uint8_t b[2];
    ESP_RETURN_ON_ERROR(i2c_master_transmit_receive(s_exp, &reg, 1, b, 2, 100), TAG, "expander read");
    *v = b[0] | (b[1] << 8);
    return ESP_OK;
}

// Adds the expander at `addr` on `bus` and loads its shadow registers.
static esp_err_t exp_init(i2c_master_bus_handle_t bus, uint16_t addr, uint32_t scl_hz)
{
    s_exp_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_exp_lock, ESP_ERR_NO_MEM, TAG, "expander lock");
    i2c_device_config_t dev = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = scl_hz,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &dev, &s_exp), TAG, "expander add");
    ESP_RETURN_ON_ERROR(exp_read16(EXP_REG_OUT0, &s_out), TAG, "expander not responding");
    return exp_read16(EXP_REG_CFG0, &s_cfg);
}

// Drive an expander pin as an output at `level`. The output latch is written
// before the direction so the pin never glitches.
static esp_err_t exp_set(int pin, bool level)
{
    xSemaphoreTake(s_exp_lock, portMAX_DELAY);
    uint16_t out = level ? (s_out | (1u << pin)) : (s_out & ~(1u << pin));
    esp_err_t err = exp_write16(EXP_REG_OUT0, out);
    if (err == ESP_OK) {
        s_out = out;
        if (s_cfg & (1u << pin)) {
            uint16_t cfg = s_cfg & ~(1u << pin);
            err = exp_write16(EXP_REG_CFG0, cfg);
            if (err == ESP_OK) s_cfg = cfg;
        }
    }
    xSemaphoreGive(s_exp_lock);
    return err;
}

#endif

#if (CONFIG_IDF_TARGET_ESP32S3 && !CONFIG_ZELLO_BOARD_WAVESHARE_LR1121) || CONFIG_ZELLO_BOARD_TAB5

// Resting LiPo voltage (mV) against charge, from full down to empty.
static const struct {
    uint16_t mv;
    uint8_t percent;
} s_lipo[] = {
    {4200, 100}, {4100, 90}, {4000, 80}, {3920, 70}, {3850, 60}, {3800, 50},
    {3750, 40},  {3700, 30}, {3650, 20}, {3550, 10}, {3450, 5},  {3300, 0},
};

static uint8_t lipo_percent(int mv)
{
    const size_t n = sizeof(s_lipo) / sizeof(s_lipo[0]);
    if (mv >= s_lipo[0].mv) return 100;
    if (mv <= s_lipo[n - 1].mv) return 0;
    size_t i = 1;
    while (mv < s_lipo[i].mv) i++;
    // Linear between the two table points either side.
    int hi_mv = s_lipo[i - 1].mv, lo_mv = s_lipo[i].mv;
    int hi_p = s_lipo[i - 1].percent, lo_p = s_lipo[i].percent;
    return lo_p + (mv - lo_mv) * (hi_p - lo_p) / (hi_mv - lo_mv);
}

#endif

#if CONFIG_ZELLO_BOARD_TDISPLAY_P4 || CONFIG_ZELLO_BOARD_WAVESHARE_LR1121

// BQ27220 fuel gauge: 16-bit little-endian registers.
#define BQ27220_ADDR                    0x55
#define BQ27220_REG_AVERAGE_CURRENT     0x0c
#define BQ27220_REG_STATE_OF_CHARGE     0x2c

static i2c_master_dev_handle_t s_bq27220;

static esp_err_t bq27220_add(i2c_master_bus_handle_t bus, uint32_t scl_hz)
{
    i2c_device_config_t dev = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BQ27220_ADDR,
        .scl_speed_hz = scl_hz,
    };
    return i2c_master_bus_add_device(bus, &dev, &s_bq27220);
}

static esp_err_t bq27220_read(uint8_t reg, uint16_t *value)
{
    if (!s_bq27220) return ESP_ERR_INVALID_STATE;
    uint8_t data[2];
    ESP_RETURN_ON_ERROR(i2c_master_transmit_receive(s_bq27220, &reg, 1, data, sizeof(data), 100),
                        TAG, "bq27220 read 0x%02x", reg);
    *value = data[0] | (data[1] << 8);
    return ESP_OK;
}

esp_err_t board_battery_percent(uint8_t *percent)
{
    if (!percent) return ESP_ERR_INVALID_ARG;
    uint16_t value;
    ESP_RETURN_ON_ERROR(bq27220_read(BQ27220_REG_STATE_OF_CHARGE, &value), TAG, "bq27220 state of charge");
    if (value > 100) return ESP_ERR_INVALID_RESPONSE;
    *percent = value;
    return ESP_OK;
}

#endif

#if CONFIG_ZELLO_BOARD_TDISPLAY_P4

#define XL9535_ADDR     0x20

// Expander pin numbers: IO0..IO7 = 0..7, IO10..IO17 = 8..15.
#define XIO_POWER_EN_3V3  0
#define XIO_SKY13453_VCTL 1
#define XIO_SCREEN_RST    2
#define XIO_TOUCH_RST     3
#define XIO_ETH_RST       5
#define XIO_AUDIO_PWR_EN  6
#define XIO_USB_PHY_PWR   8   // IO10
#define XIO_C6_EN         12  // IO14
#define XIO_SD_PWR_N      13  // IO15, active low

static i2c_master_bus_handle_t s_i2c1, s_i2c2;

static esp_err_t new_bus(int port, int sda, int scl, i2c_master_bus_handle_t *out)
{
    i2c_master_bus_config_t cfg = {
        .i2c_port = port,
        .sda_io_num = sda,
        .scl_io_num = scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    return i2c_new_master_bus(&cfg, out);
}

esp_err_t board_init(void)
{
    ESP_RETURN_ON_ERROR(new_bus(0, BOARD_I2C1_SDA, BOARD_I2C1_SCL, &s_i2c1), TAG, "i2c1");
    ESP_RETURN_ON_ERROR(new_bus(1, BOARD_I2C2_SDA, BOARD_I2C2_SCL, &s_i2c2), TAG, "i2c2");

    ESP_RETURN_ON_ERROR(exp_init(s_i2c1, XL9535_ADDR, 400000), TAG, "xl9535");
    ESP_RETURN_ON_ERROR(bq27220_add(s_i2c1, 400000), TAG, "bq27220 add");

    // Same safe-state sequence as LilyGO's driver. POWER_EN_3V3 is held low
    // on V1.0 hardware; the vendor notes that changing it can lock the P4
    // into download mode.
    ESP_RETURN_ON_ERROR(exp_set(XIO_POWER_EN_3V3, 0), TAG, "3v3");
    ESP_RETURN_ON_ERROR(exp_set(XIO_SKY13453_VCTL, 1), TAG, "rf sw");
    ESP_RETURN_ON_ERROR(exp_set(XIO_SCREEN_RST, 0), TAG, "screen rst");
    ESP_RETURN_ON_ERROR(exp_set(XIO_TOUCH_RST, 0), TAG, "touch rst");
    ESP_RETURN_ON_ERROR(exp_set(XIO_ETH_RST, 0), TAG, "eth rst");
    ESP_RETURN_ON_ERROR(exp_set(XIO_C6_EN, 0), TAG, "c6 en");
    ESP_RETURN_ON_ERROR(exp_set(XIO_USB_PHY_PWR, 1), TAG, "usb phy");
    ESP_RETURN_ON_ERROR(exp_set(XIO_AUDIO_PWR_EN, 0), TAG, "audio pwr");
    ESP_RETURN_ON_ERROR(exp_set(XIO_SD_PWR_N, 1), TAG, "sd pwr");

    ESP_LOGI(TAG, "XL9535 ready (out=0x%04x cfg=0x%04x)", s_out, s_cfg);
    return ESP_OK;
}

esp_err_t board_audio_power(bool on)
{
    esp_err_t err = exp_set(XIO_AUDIO_PWR_EN, on);
    if (err == ESP_OK && on) vTaskDelay(pdMS_TO_TICKS(20));  // let AD_3V3 settle
    return err;
}

esp_err_t board_c6_enable(bool on)
{
    return exp_set(XIO_C6_EN, on);
}

esp_err_t board_sd_power(bool on)
{
    esp_err_t err = exp_set(XIO_SD_PWR_N, !on);
    if (err == ESP_OK && on) vTaskDelay(pdMS_TO_TICKS(10));
    return err;
}

esp_err_t board_screen_reset_release(bool released)
{
    return exp_set(XIO_SCREEN_RST, released);
}

esp_err_t board_touch_reset_release(bool released)
{
    return exp_set(XIO_TOUCH_RST, released);
}

i2c_master_bus_handle_t board_main_i2c_bus(void)
{
    return s_i2c1;
}

i2c_master_bus_handle_t board_codec_i2c_bus(void)
{
    return s_i2c2;
}

#elif CONFIG_ZELLO_BOARD_TANMATSU

#include "bsp/audio.h"
#include "bsp/device.h"
#include "bsp/i2c.h"
#include "bsp/power.h"

esp_err_t board_init(void)
{
    // The I2C bus, the coprocessor (keyboard, backlight, power, radio power,
    // amplifier), the display, input, the RTC, the ES8156 DAC and its I2S
    // channel, in the order the BSP needs them.
    const bsp_configuration_t cfg = {
        .display = {
            .requested_color_format = BSP_DISPLAY_COLOR_FORMAT_16_565RGB,
            .num_fbs = 1,
        },
    };
    ESP_RETURN_ON_ERROR(bsp_device_initialize(&cfg), TAG, "bsp");
    if (bsp_device_get_initialized_without_coprocessor()) {
        ESP_LOGE(TAG, "coprocessor not answering: no keyboard, backlight or radio power");
    }
    ESP_LOGI(TAG, "Tanmatsu ready");
    return ESP_OK;
}

esp_err_t board_audio_power(bool on)
{
    return bsp_audio_set_amplifier(on);
}

esp_err_t board_sd_power(bool on)
{
    return ESP_OK;
}

esp_err_t board_battery_percent(uint8_t *percent)
{
    if (!percent) return ESP_ERR_INVALID_ARG;
    bsp_power_battery_information_t info;
    ESP_RETURN_ON_ERROR(bsp_power_get_battery_information(&info), TAG, "battery");
    if (!info.battery_available) return ESP_ERR_NOT_FOUND;
    double p = info.remaining_percentage;
    *percent = p < 0 ? 0 : p > 100 ? 100 : (uint8_t)(p + 0.5);
    return ESP_OK;
}

i2c_master_bus_handle_t board_main_i2c_bus(void)
{
    i2c_master_bus_handle_t bus = NULL;
    bsp_i2c_primary_bus_get_handle(&bus);
    return bus;
}

i2c_master_bus_handle_t board_codec_i2c_bus(void)
{
    return board_main_i2c_bus();
}

#elif CONFIG_ZELLO_BOARD_TAB5

#include "driver/gpio.h"
#include "esp_system.h"
#include "hal/wdt_hal.h"

#define I2C_HZ 100000  // as M5Stack's factory firmware

// PI4IOE5V6408 8-bit I/O expanders. Pin n is bit n.
#define PI4_REG_DIR      0x03  // 1 = output
#define PI4_REG_OUT      0x05
#define PI4_REG_HIZ      0x07
#define PI4_REG_PULL_EN  0x0B
#define PI4_REG_PULL_SEL 0x0D  // 1 = pull-up

#define EXP1_ADDR 0x43
#define EXP2_ADDR 0x44
#define EXP1_SPK_AMP  1
#define EXP1_LCD_RST  4
#define EXP1_TP_RST   5
#define EXP2_C6_POWER 0

// INA226 on the 2S battery pack: bus voltage, 1.25 mV per bit.
#define INA226_ADDR        0x41
#define INA226_REG_BUS_MV  0x02

static const struct {
    uint8_t addr, out, hiz, pull, dir;
} s_exp_init[] = {
    // 0x43: antenna internal, amplifier off, 5 V out on, LCD_RST an input with
    // a pull-up (it must never be driven high), touch and camera out of reset.
    {EXP1_ADDR, 0x74, 0x08, 0x10, 0x67},
    // 0x44: C6 powered, USB-A 5 V on, charge current 1 A, charger on.
    {EXP2_ADDR, 0x89, 0x06, 0x00, 0xB9},
};

static i2c_master_bus_handle_t s_i2c;
static i2c_master_dev_handle_t s_exp_dev[2], s_ina226;
static uint8_t s_exp_out[2];
static SemaphoreHandle_t s_exp_lock;

static esp_err_t pi4_write(int i, uint8_t reg, uint8_t v)
{
    uint8_t buf[2] = {reg, v};
    return i2c_master_transmit(s_exp_dev[i], buf, sizeof(buf), 100);
}

static esp_err_t pi4_set(int i, int pin, bool level)
{
    xSemaphoreTake(s_exp_lock, portMAX_DELAY);
    uint8_t v = level ? (s_exp_out[i] | (1u << pin)) : (s_exp_out[i] & ~(1u << pin));
    esp_err_t err = pi4_write(i, PI4_REG_OUT, v);
    if (err == ESP_OK) s_exp_out[i] = v;
    xSemaphoreGive(s_exp_lock);
    return err;
}

// esp_restart() on the P4 is a CPU reset that leaves the MIPI-DSI host half set
// up, and the panel then stays dark. As in monster-cyberspace, every software
// restart becomes a full system reset through the RTC watchdog.
static void full_restart(void)
{
    wdt_hal_context_t rwdt = RWDT_HAL_CONTEXT_DEFAULT();
    wdt_hal_write_protect_disable(&rwdt);
    wdt_hal_config_stage(&rwdt, WDT_STAGE0, 20000, WDT_STAGE_ACTION_RESET_SYSTEM);
    wdt_hal_enable(&rwdt);
    wdt_hal_write_protect_enable(&rwdt);
    for (;;) {
    }
}

esp_err_t board_init(void)
{
    esp_register_shutdown_handler(full_restart);
    s_exp_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_exp_lock, ESP_ERR_NO_MEM, TAG, "expander lock");

    i2c_master_bus_config_t i2c = {
        .i2c_port = 0,
        .sda_io_num = BOARD_I2C_SDA,
        .scl_io_num = BOARD_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&i2c, &s_i2c), TAG, "i2c");
    for (int i = 0; i < 2; i++) {
        i2c_device_config_t dev = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = s_exp_init[i].addr,
            .scl_speed_hz = I2C_HZ,
        };
        ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_i2c, &dev, &s_exp_dev[i]), TAG, "expander add");
    }

    // M5Stack's bring-up (bsp_reset_tp): the panel and touch held in reset for
    // 100 ms with TP_INT pulled high, then 100 ms for the controller to start.
    // Without it the ST7121's touch reports one stuck point.
    gpio_config_t tp_int = {
        .pin_bit_mask = 1ULL << BOARD_TOUCH_INT,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&tp_int);
    const uint8_t resets = (1u << EXP1_LCD_RST) | (1u << EXP1_TP_RST);
    for (int i = 0; i < 2; i++) {
        uint8_t out = s_exp_init[i].out, dir = s_exp_init[i].dir;
        if (i == 0) {
            out &= ~resets;
            dir |= resets;
        }
        // Levels first, then the direction, so no output starts at the wrong one.
        ESP_RETURN_ON_ERROR(pi4_write(i, PI4_REG_OUT, out), TAG, "expander 0x%02x not responding",
                            s_exp_init[i].addr);
        ESP_RETURN_ON_ERROR(pi4_write(i, PI4_REG_HIZ, s_exp_init[i].hiz), TAG, "expander hi-z");
        ESP_RETURN_ON_ERROR(pi4_write(i, PI4_REG_PULL_SEL, s_exp_init[i].pull), TAG, "expander pull");
        ESP_RETURN_ON_ERROR(pi4_write(i, PI4_REG_PULL_EN, s_exp_init[i].pull), TAG, "expander pull");
        ESP_RETURN_ON_ERROR(pi4_write(i, PI4_REG_DIR, dir), TAG, "expander dir");
        s_exp_out[i] = out;
    }
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_RETURN_ON_ERROR(pi4_write(0, PI4_REG_DIR, s_exp_init[0].dir), TAG, "expander dir");
    ESP_RETURN_ON_ERROR(pi4_write(0, PI4_REG_OUT, s_exp_init[0].out), TAG, "expander out");
    s_exp_out[0] = s_exp_init[0].out;
    vTaskDelay(pdMS_TO_TICKS(100));
    gpio_set_pull_mode(BOARD_TOUCH_INT, GPIO_FLOATING);

    i2c_device_config_t ina = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = INA226_ADDR,
        .scl_speed_hz = I2C_HZ,
    };
    if (i2c_master_bus_add_device(s_i2c, &ina, &s_ina226) != ESP_OK) s_ina226 = NULL;

    ESP_LOGI(TAG, "Tab5 expanders ready");
    return ESP_OK;
}

esp_err_t board_audio_power(bool on)
{
    esp_err_t err = pi4_set(0, EXP1_SPK_AMP, on);
    if (err == ESP_OK && on) vTaskDelay(pdMS_TO_TICKS(20));
    return err;
}

esp_err_t board_c6_power(bool on)
{
    return pi4_set(1, EXP2_C6_POWER, on);
}

esp_err_t board_sd_power(bool on)
{
    return ESP_OK;
}

esp_err_t board_battery_percent(uint8_t *percent)
{
    if (!percent) return ESP_ERR_INVALID_ARG;
    if (!s_ina226) return ESP_ERR_INVALID_STATE;

    uint8_t reg = INA226_REG_BUS_MV, raw[2];
    ESP_RETURN_ON_ERROR(i2c_master_transmit_receive(s_ina226, &reg, 1, raw, sizeof(raw), 100), TAG, "ina226");
    int mv = ((raw[0] << 8) | raw[1]) * 5 / 4;
    if (mv < 4000) return ESP_ERR_NOT_FOUND;  // no pack fitted, running on USB
    // Two cells in series (NP-F550 pack): judge one.
    *percent = lipo_percent(mv / 2);
    return ESP_OK;
}

i2c_master_bus_handle_t board_main_i2c_bus(void)
{
    return s_i2c;
}

i2c_master_bus_handle_t board_codec_i2c_bus(void)
{
    return s_i2c;
}

#elif CONFIG_ZELLO_BOARD_WIO_TRACKER_L2

#include "driver/gpio.h"
#include "driver/spi_master.h"

#define PCA9555_ADDR 0x21
#define I2C_HZ       100000  // what camillia-mt and Tactility run this bus at

// ADS1115: VBAT through a 2:1 divider on AIN0.
#define ADS1115_ADDR       0x48
#define ADS1115_REG_CONV   0x00
#define ADS1115_REG_CONFIG 0x01
// Start a single conversion of AIN0 against ground, +-4.096 V, 128 samples/s.
#define ADS1115_SINGLE_AIN0 0xC383
#define ADS1115_FSR_MV      4096

// Expander pins, as camillia-mt's hal/hw_wio_tracker_l2.h.
#define XIO_TOUCH_INT   3   // driven low through reset: GT911 at 0x5D
#define XIO_LCD_CS_CTRL 4   // must be high, or the audio codecs don't answer after a cold boot
#define XIO_LCD_POWER   5
#define XIO_LCD_RST     6   // active low
#define XIO_GROVE_POWER 7
#define XIO_TOUCH_RST   8   // active low
#define XIO_GNSS_RST    9   // active high
#define XIO_LED         10
#define XIO_USB_OTG     11
#define XIO_AUDIO_PA    12
#define XIO_GNSS_POWER  13
#define XIO_SD_POWER    14
#define XIO_BAT_SENSE   15

// The largest SPI transfer: one LVGL draw buffer (320 x 24 lines, RGB565).
#define SPI_MAX_TRANSFER (320 * 24 * 2)

static i2c_master_bus_handle_t s_i2c;
static i2c_master_dev_handle_t s_ads1115;

// Return an expander pin to an input (its output latch is left alone).
static esp_err_t exp_release(int pin)
{
    xSemaphoreTake(s_exp_lock, portMAX_DELAY);
    uint16_t cfg = s_cfg | (1u << pin);
    esp_err_t err = exp_write16(EXP_REG_CFG0, cfg);
    if (err == ESP_OK) s_cfg = cfg;
    xSemaphoreGive(s_exp_lock);
    return err;
}

#define XIO_WAKE_BUTTON 0  // input, active low

esp_err_t board_wake_button(bool *pressed)
{
    static bool s_down;
    if (!s_exp) return ESP_ERR_INVALID_STATE;
    if (!s_down && gpio_get_level(BOARD_EXPANDER_INT)) {
        *pressed = false;
        return ESP_OK;
    }
    uint16_t in;
    xSemaphoreTake(s_exp_lock, portMAX_DELAY);
    esp_err_t err = exp_read16(EXP_REG_IN0, &in);  // also clears the interrupt
    xSemaphoreGive(s_exp_lock);
    // A bus that isn't answering reads as released, so a hold can't stick.
    s_down = err == ESP_OK && !(in & (1u << XIO_WAKE_BUTTON));
    *pressed = s_down;
    return err;
}

esp_err_t board_init(void)
{
    gpio_config_t io = {.pin_bit_mask = 1ULL << BOARD_LORA_CS, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&io);
    gpio_set_level(BOARD_LORA_CS, 1);
    gpio_config_t irq = {
        .pin_bit_mask = 1ULL << BOARD_EXPANDER_INT,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&irq);

    i2c_master_bus_config_t i2c = {
        .i2c_port = 0,
        .sda_io_num = BOARD_I2C_SDA,
        .scl_io_num = BOARD_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&i2c, &s_i2c), TAG, "i2c");
    ESP_RETURN_ON_ERROR(exp_init(s_i2c, PCA9555_ADDR, I2C_HZ), TAG, "pca9555");

    // camillia-mt's power-up sequence: LCD on, everything this app doesn't
    // use (GNSS, Grove, USB OTG, LED) off, amplifier and microSD off until
    // wanted, touch held in reset with INT low to pick address 0x5D.
    ESP_RETURN_ON_ERROR(exp_set(XIO_TOUCH_INT, 0), TAG, "touch int");
    ESP_RETURN_ON_ERROR(exp_set(XIO_TOUCH_RST, 0), TAG, "touch rst");
    ESP_RETURN_ON_ERROR(exp_set(XIO_LCD_POWER, 1), TAG, "lcd power");
    ESP_RETURN_ON_ERROR(exp_set(XIO_LCD_RST, 1), TAG, "lcd rst");
    ESP_RETURN_ON_ERROR(exp_set(XIO_GROVE_POWER, 0), TAG, "grove");
    ESP_RETURN_ON_ERROR(exp_set(XIO_GNSS_POWER, 0), TAG, "gnss power");
    ESP_RETURN_ON_ERROR(exp_set(XIO_GNSS_RST, 0), TAG, "gnss rst");
    ESP_RETURN_ON_ERROR(exp_set(XIO_LED, 0), TAG, "led");
    ESP_RETURN_ON_ERROR(exp_set(XIO_USB_OTG, 0), TAG, "otg");
    ESP_RETURN_ON_ERROR(exp_set(XIO_AUDIO_PA, 0), TAG, "pa");
    ESP_RETURN_ON_ERROR(exp_set(XIO_SD_POWER, 0), TAG, "sd power");
    ESP_RETURN_ON_ERROR(exp_set(XIO_BAT_SENSE, 0), TAG, "bat sense");
    vTaskDelay(pdMS_TO_TICKS(10));

    // LCD hardware reset, then the long settle camillia-mt uses.
    ESP_RETURN_ON_ERROR(exp_set(XIO_LCD_RST, 0), TAG, "lcd rst");
    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_RETURN_ON_ERROR(exp_set(XIO_LCD_RST, 1), TAG, "lcd rst");
    vTaskDelay(pdMS_TO_TICKS(500));
    ESP_RETURN_ON_ERROR(exp_set(XIO_LCD_CS_CTRL, 1), TAG, "lcd cs ctrl");
    vTaskDelay(pdMS_TO_TICKS(10));

    // Touch out of reset; once it has latched its address, let it drive INT.
    ESP_RETURN_ON_ERROR(exp_set(XIO_TOUCH_RST, 1), TAG, "touch rst");
    vTaskDelay(pdMS_TO_TICKS(60));
    ESP_RETURN_ON_ERROR(exp_release(XIO_TOUCH_INT), TAG, "touch int");

    i2c_device_config_t dev = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = ADS1115_ADDR,
        .scl_speed_hz = I2C_HZ,
    };
    if (i2c_master_bus_add_device(s_i2c, &dev, &s_ads1115) != ESP_OK) s_ads1115 = NULL;

    // The LCD's QSPI bus. Every data line is set, as unset ones read as GPIO0
    // (the PTT button).
    spi_bus_config_t spi = {
        .sclk_io_num = BOARD_LCD_SCLK,
        .data0_io_num = BOARD_LCD_D0,
        .data1_io_num = BOARD_LCD_D1,
        .data2_io_num = BOARD_LCD_D2,
        .data3_io_num = BOARD_LCD_D3,
        .data4_io_num = -1,
        .data5_io_num = -1,
        .data6_io_num = -1,
        .data7_io_num = -1,
        .max_transfer_sz = SPI_MAX_TRANSFER,
        .flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_QUAD,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI3_HOST, &spi, SPI_DMA_CH_AUTO), TAG, "spi");

    ESP_LOGI(TAG, "PCA9555 ready (out=0x%04x cfg=0x%04x), I2C and QSPI ready", s_out, s_cfg);
    return ESP_OK;
}

spi_host_device_t board_spi_host(void)
{
    return SPI3_HOST;
}

esp_err_t board_audio_power(bool on)
{
    esp_err_t err = exp_set(XIO_AUDIO_PA, on);
    if (err == ESP_OK && on) vTaskDelay(pdMS_TO_TICKS(250));  // amplifier settle, per camillia-mt
    return err;
}

esp_err_t board_sd_power(bool on)
{
    esp_err_t err = exp_set(XIO_SD_POWER, on);
    if (err == ESP_OK && on) vTaskDelay(pdMS_TO_TICKS(10));
    return err;
}

esp_err_t board_battery_percent(uint8_t *percent)
{
    if (!percent) return ESP_ERR_INVALID_ARG;
    if (!s_ads1115) return ESP_ERR_INVALID_STATE;

    // The divider is switched in only while measuring, so it doesn't drain
    // the cell the rest of the time.
    ESP_RETURN_ON_ERROR(exp_set(XIO_BAT_SENSE, 1), TAG, "bat sense");
    vTaskDelay(pdMS_TO_TICKS(2));
    uint8_t cfg[3] = {ADS1115_REG_CONFIG, ADS1115_SINGLE_AIN0 >> 8, ADS1115_SINGLE_AIN0 & 0xff};
    esp_err_t err = i2c_master_transmit(s_ads1115, cfg, sizeof(cfg), 100);
    uint8_t reg = ADS1115_REG_CONV, raw[2] = {0};
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(10));  // one conversion at 128 samples/s is ~8 ms
        err = i2c_master_transmit_receive(s_ads1115, &reg, 1, raw, sizeof(raw), 100);
    }
    exp_set(XIO_BAT_SENSE, 0);
    ESP_RETURN_ON_ERROR(err, TAG, "ads1115");

    int16_t code = (int16_t)((raw[0] << 8) | raw[1]);
    int mv = (int)code * ADS1115_FSR_MV / 32768 * 2;  // the divider halves VBAT
    *percent = lipo_percent(mv);
    return ESP_OK;
}

i2c_master_bus_handle_t board_main_i2c_bus(void)
{
    return s_i2c;
}

i2c_master_bus_handle_t board_codec_i2c_bus(void)
{
    return s_i2c;
}

#elif CONFIG_ZELLO_BOARD_CARDPUTER_ADV

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"

// The largest LCD transfer: one LVGL draw buffer (display.c).
#define LCD_MAX_TRANSFER (240 * 16 * 2)

#define BAT_ADC_CHANNEL ADC_CHANNEL_9  // GPIO10 on ADC1
#define BAT_SAMPLES     8

static i2c_master_bus_handle_t s_i2c;
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_adc_cali;

static void output_high(int pin)
{
    gpio_config_t io = {.pin_bit_mask = 1ULL << pin, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&io);
    gpio_set_level(pin, 1);
}

static void battery_init(void)
{
    adc_oneshot_unit_init_cfg_t unit = {.unit_id = ADC_UNIT_1};
    if (adc_oneshot_new_unit(&unit, &s_adc) != ESP_OK) return;
    adc_oneshot_chan_cfg_t chan = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    adc_oneshot_config_channel(s_adc, BAT_ADC_CHANNEL, &chan);
    adc_cali_curve_fitting_config_t cali = {
        .unit_id = ADC_UNIT_1,
        .chan = BAT_ADC_CHANNEL,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    if (adc_cali_create_scheme_curve_fitting(&cali, &s_adc_cali) != ESP_OK) s_adc_cali = NULL;
}

esp_err_t board_init(void)
{
    // Every SPI device deselected before either bus carries anything.
    output_high(BOARD_CAP_LORA_CS);
    output_high(BOARD_SD_CS);
    output_high(BOARD_LCD_CS);

    i2c_master_bus_config_t i2c = {
        .i2c_port = 0,
        .sda_io_num = BOARD_I2C_SDA,
        .scl_io_num = BOARD_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&i2c, &s_i2c), TAG, "i2c");

    spi_bus_config_t lcd = {
        .sclk_io_num = BOARD_LCD_SCK,
        .mosi_io_num = BOARD_LCD_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_MAX_TRANSFER,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &lcd, SPI_DMA_CH_AUTO), TAG, "lcd spi");

    spi_bus_config_t sd = {
        .sclk_io_num = BOARD_SD_SCK,
        .mosi_io_num = BOARD_SD_MOSI,
        .miso_io_num = BOARD_SD_MISO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4096,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI3_HOST, &sd, SPI_DMA_CH_AUTO), TAG, "sd spi");

    battery_init();
    ESP_LOGI(TAG, "Cardputer-Adv I2C and SPI ready");
    return ESP_OK;
}

spi_host_device_t board_spi_host(void)
{
    return SPI2_HOST;
}

spi_host_device_t board_sd_spi_host(void)
{
    return SPI3_HOST;
}

esp_err_t board_audio_power(bool on)
{
    return ESP_OK;  // the codec and amplifier have no switched supply
}

esp_err_t board_battery_percent(uint8_t *percent)
{
    if (!percent) return ESP_ERR_INVALID_ARG;
    if (!s_adc || !s_adc_cali) return ESP_ERR_INVALID_STATE;

    int sum = 0;
    for (int i = 0; i < BAT_SAMPLES; i++) {
        int raw, mv;
        ESP_RETURN_ON_ERROR(adc_oneshot_read(s_adc, BAT_ADC_CHANNEL, &raw), TAG, "battery adc");
        ESP_RETURN_ON_ERROR(adc_cali_raw_to_voltage(s_adc_cali, raw, &mv), TAG, "battery cali");
        sum += mv;
    }
    *percent = lipo_percent(sum / BAT_SAMPLES * 2);  // the divider halves VBAT
    return ESP_OK;
}

i2c_master_bus_handle_t board_main_i2c_bus(void)
{
    return s_i2c;
}

i2c_master_bus_handle_t board_codec_i2c_bus(void)
{
    return s_i2c;
}

#elif CONFIG_ZELLO_BOARD_WAVESHARE_LR1121

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_timer.h"
#include "settings.h"

// Vibration: 20 kHz PWM (above hearing) on the motor's MOSFET. Each level is
// a duty and a pulse length; every pulse starts with a short full-power kick
// so a low duty still spins the motor up.
#define VIB_TIMER    LEDC_TIMER_1
#define VIB_CHANNEL  LEDC_CHANNEL_1
#define VIB_MAX_DUTY ((1 << 10) - 1)
#define VIB_KICK_MS  20

static const struct {
    uint8_t duty_pct;
    uint16_t ms;
} s_vib_levels[] = {
    [SETTINGS_VIBRATE_OFF] = {0, 0},
    [SETTINGS_VIBRATE_LIGHT] = {45, 100},
    [SETTINGS_VIBRATE_MEDIUM] = {70, 150},
    [SETTINGS_VIBRATE_STRONG] = {100, 250},
};

static i2c_master_bus_handle_t s_i2c;
static esp_timer_handle_t s_vib_timer;
static bool s_vib_ready;
static portMUX_TYPE s_vib_mux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t s_vib_level, s_vib_stage;  // stage 0 idle, 1 kick, 2 hold

static void vib_duty(uint8_t pct)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, VIB_CHANNEL, (uint32_t)pct * VIB_MAX_DUTY / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, VIB_CHANNEL);
}

// Steps the pulse: kick, then the level's duty for the rest of its length,
// then off.
static void vib_step(void *arg)
{
    taskENTER_CRITICAL(&s_vib_mux);
    uint8_t level = s_vib_level, stage = s_vib_stage;
    s_vib_stage = stage == 1 ? 2 : 0;
    taskEXIT_CRITICAL(&s_vib_mux);
    if (stage == 1) {
        vib_duty(s_vib_levels[level].duty_pct);
        esp_timer_start_once(s_vib_timer, (uint64_t)(s_vib_levels[level].ms - VIB_KICK_MS) * 1000);
    } else {
        vib_duty(0);
    }
}

static esp_err_t vib_init(void)
{
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = VIB_TIMER,
        .freq_hz = 20000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "vibrate timer");
    ledc_channel_config_t chan = {
        .gpio_num = BOARD_VIBRATE,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = VIB_CHANNEL,
        .timer_sel = VIB_TIMER,
        .duty = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&chan), TAG, "vibrate channel");
    const esp_timer_create_args_t args = {.callback = vib_step, .name = "vibrate"};
    ESP_RETURN_ON_ERROR(esp_timer_create(&args, &s_vib_timer), TAG, "vibrate esp_timer");
    s_vib_ready = true;
    return ESP_OK;
}

esp_err_t board_vibrate(uint8_t level)
{
    if (level > SETTINGS_VIBRATE_STRONG) return ESP_ERR_INVALID_ARG;
    if (level == SETTINGS_VIBRATE_OFF) return ESP_OK;
    if (!s_vib_ready) return ESP_ERR_INVALID_STATE;
    esp_timer_stop(s_vib_timer);  // a buzz already running starts over
    taskENTER_CRITICAL(&s_vib_mux);
    s_vib_level = level;
    s_vib_stage = 1;
    taskEXIT_CRITICAL(&s_vib_mux);
    vib_duty(100);
    return esp_timer_start_once(s_vib_timer, VIB_KICK_MS * 1000);
}

bool board_charging(void)
{
    uint16_t raw;
    if (bq27220_read(BQ27220_REG_AVERAGE_CURRENT, &raw) != ESP_OK) return false;
    return (int16_t)raw > 0;  // mA, positive while charging
}

static void output_level(int pin, int level)
{
    gpio_config_t io = {.pin_bit_mask = 1ULL << pin, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&io);
    gpio_set_level(pin, level);
}

esp_err_t board_init(void)
{
    output_level(BOARD_LORA_CS, 1);
    output_level(BOARD_PA_EN, 0);
    output_level(BOARD_VIBRATE, 0);

    gpio_config_t buttons = {
        .pin_bit_mask = (1ULL << BOARD_BOOT_BUTTON) | (1ULL << BOARD_MENU_BUTTON),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&buttons);
    gpio_config_t pwr = {.pin_bit_mask = 1ULL << BOARD_PWR_BUTTON, .mode = GPIO_MODE_INPUT};
    gpio_config(&pwr);

    i2c_master_bus_config_t i2c = {
        .i2c_port = 0,
        .sda_io_num = BOARD_I2C_SDA,
        .scl_io_num = BOARD_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&i2c, &s_i2c), TAG, "i2c");
    // 100 kHz as Waveshare's factory firmware runs the gauge.
    if (bq27220_add(s_i2c, 100000) != ESP_OK) ESP_LOGW(TAG, "bq27220 unavailable");
    if (vib_init() != ESP_OK) ESP_LOGW(TAG, "vibration motor unavailable");

    ESP_LOGI(TAG, "Waveshare LR1121 OLED board ready");
    return ESP_OK;
}

esp_err_t board_audio_power(bool on)
{
    gpio_set_level(BOARD_PA_EN, on);
    if (on) vTaskDelay(pdMS_TO_TICKS(10));
    return ESP_OK;
}

esp_err_t board_sd_power(bool on)
{
    return ESP_OK;
}

i2c_master_bus_handle_t board_main_i2c_bus(void)
{
    return s_i2c;
}

i2c_master_bus_handle_t board_codec_i2c_bus(void)
{
    return s_i2c;
}

#elif CONFIG_ZELLO_BOARD_TDECK

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"

// The largest SPI transfer: one LVGL draw buffer (320 x 24 lines, RGB565).
#define SPI_MAX_TRANSFER (320 * 24 * 2)

#define BAT_ADC_CHANNEL ADC_CHANNEL_3  // GPIO4 on ADC1
#define BAT_SAMPLES     8

static i2c_master_bus_handle_t s_i2c;
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_adc_cali;

static void output_high(int pin)
{
    gpio_config_t io = {.pin_bit_mask = 1ULL << pin, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&io);
    gpio_set_level(pin, 1);
}

static void battery_init(void)
{
    adc_oneshot_unit_init_cfg_t unit = {.unit_id = ADC_UNIT_1};
    if (adc_oneshot_new_unit(&unit, &s_adc) != ESP_OK) return;
    adc_oneshot_chan_cfg_t chan = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    adc_oneshot_config_channel(s_adc, BAT_ADC_CHANNEL, &chan);
    adc_cali_curve_fitting_config_t cali = {
        .unit_id = ADC_UNIT_1,
        .chan = BAT_ADC_CHANNEL,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    if (adc_cali_create_scheme_curve_fitting(&cali, &s_adc_cali) != ESP_OK) s_adc_cali = NULL;
}

esp_err_t board_init(void)
{
    // Peripheral power first; the keyboard controller and touch need a moment
    // after it before they answer on I2C.
    output_high(BOARD_POWERON);
    // Every SPI device deselected before the bus carries anything.
    output_high(BOARD_LORA_CS);
    output_high(BOARD_SD_CS);
    output_high(BOARD_LCD_CS);
    vTaskDelay(pdMS_TO_TICKS(100));

    i2c_master_bus_config_t i2c = {
        .i2c_port = 0,
        .sda_io_num = BOARD_I2C_SDA,
        .scl_io_num = BOARD_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&i2c, &s_i2c), TAG, "i2c");

    spi_bus_config_t spi = {
        .sclk_io_num = BOARD_SPI_SCK,
        .mosi_io_num = BOARD_SPI_MOSI,
        .miso_io_num = BOARD_SPI_MISO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = SPI_MAX_TRANSFER,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &spi, SPI_DMA_CH_AUTO), TAG, "spi");

    battery_init();
    ESP_LOGI(TAG, "T-Deck power on, I2C and SPI ready");
    return ESP_OK;
}

spi_host_device_t board_spi_host(void)
{
    return SPI2_HOST;
}

esp_err_t board_audio_power(bool on)
{
    return ESP_OK;  // the amplifier and ADC are on the POWERON rail
}

esp_err_t board_battery_percent(uint8_t *percent)
{
    if (!percent) return ESP_ERR_INVALID_ARG;
    if (!s_adc || !s_adc_cali) return ESP_ERR_INVALID_STATE;

    int sum = 0;
    for (int i = 0; i < BAT_SAMPLES; i++) {
        int raw, mv;
        ESP_RETURN_ON_ERROR(adc_oneshot_read(s_adc, BAT_ADC_CHANNEL, &raw), TAG, "battery adc");
        ESP_RETURN_ON_ERROR(adc_cali_raw_to_voltage(s_adc_cali, raw, &mv), TAG, "battery cali");
        sum += mv;
    }
    *percent = lipo_percent(sum / BAT_SAMPLES * 2);  // the divider halves VBAT
    return ESP_OK;
}

i2c_master_bus_handle_t board_main_i2c_bus(void)
{
    return s_i2c;
}

i2c_master_bus_handle_t board_codec_i2c_bus(void)
{
    return s_i2c;
}

#endif
