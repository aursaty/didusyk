#include "board.h"

#include <algorithm>
#include <array>

#include "driver/rtc_io.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "freertos/task.h"

namespace {

constexpr char kTag[] = "board";
constexpr TickType_t kButtonPoll = pdMS_TO_TICKS(15);
constexpr TickType_t kButtonDebounce = pdMS_TO_TICKS(30);
constexpr TickType_t kLongPress = pdMS_TO_TICKS(700);
constexpr TickType_t kPowerHold = pdMS_TO_TICKS(1500);
constexpr adc_channel_t kBatteryAdcChannel = ADC_CHANNEL_3;  // GPIO4

struct ButtonDefinition {
    gpio_num_t gpio;
    Button button;
};

constexpr std::array<ButtonDefinition, 3> kButtons = {{
    {BOARD_BUTTON_UP, Button::kUp},
    {BOARD_BUTTON_DOWN, Button::kDown},
    {BOARD_BUTTON_OK, Button::kOk},
}};

}  // namespace

Board& Board::Get() {
    static Board board;
    return board;
}

esp_err_t Board::Init() {
    gpio_hold_dis(BOARD_VBAT_LATCH);
    gpio_set_level(BOARD_VBAT_LATCH, 1);

    gpio_config_t outputs = {};
    outputs.pin_bit_mask = (1ULL << BOARD_VBAT_LATCH) | (1ULL << BOARD_POWER_LED);
    outputs.mode = GPIO_MODE_OUTPUT;
    esp_err_t err = gpio_config(&outputs);
    if (err != ESP_OK) {
        return err;
    }
    gpio_set_level(BOARD_VBAT_LATCH, 1);
    gpio_hold_en(BOARD_VBAT_LATCH);
    SetPowerLed(false);

    gpio_config_t inputs = {};
    inputs.pin_bit_mask = (1ULL << BOARD_BUTTON_UP) | (1ULL << BOARD_BUTTON_DOWN) |
                          (1ULL << BOARD_BUTTON_OK) | (1ULL << BOARD_CHARGE_DETECT) |
                          (1ULL << BOARD_CHARGE_FULL);
    inputs.mode = GPIO_MODE_INPUT;
    inputs.pull_up_en = GPIO_PULLUP_ENABLE;
    err = gpio_config(&inputs);
    if (err != ESP_OK) {
        return err;
    }

    queue_ = xQueueCreate(16, sizeof(ButtonEvent));
    if (queue_ == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(ButtonTaskEntry, "buttons", 3072, this, 6, nullptr) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    InitBatteryAdc();
    return ESP_OK;
}

void Board::InitBatteryAdc() {
    adc_oneshot_unit_init_cfg_t unit_config = {};
    unit_config.unit_id = ADC_UNIT_1;
    if (adc_oneshot_new_unit(&unit_config, &adc_) != ESP_OK) {
        adc_ = nullptr;
        ESP_LOGW(kTag, "battery ADC unavailable");
        return;
    }
    adc_oneshot_chan_cfg_t channel_config = {};
    channel_config.atten = ADC_ATTEN_DB_12;
    channel_config.bitwidth = ADC_BITWIDTH_12;
    adc_oneshot_config_channel(adc_, kBatteryAdcChannel, &channel_config);

    adc_cali_curve_fitting_config_t cali_config = {};
    cali_config.unit_id = ADC_UNIT_1;
    cali_config.atten = ADC_ATTEN_DB_12;
    cali_config.bitwidth = ADC_BITWIDTH_12;
    if (adc_cali_create_scheme_curve_fitting(&cali_config, &adc_cali_) != ESP_OK) {
        adc_cali_ = nullptr;
    }
}

void Board::ButtonTaskEntry(void* arg) {
    static_cast<Board*>(arg)->ButtonTask();
}

// Click fires on release (unless a long press already fired), so every
// button can carry both a click and a long-press meaning.
void Board::ButtonTask() {
    std::array<ButtonState, kButtons.size()> states = {};
    const TickType_t start = xTaskGetTickCount();
    for (size_t i = 0; i < kButtons.size(); ++i) {
        const int level = gpio_get_level(kButtons[i].gpio);
        states[i].stable_level = level;
        states[i].sampled_level = level;
        states[i].sampled_at = start;
        // A button held during boot (e.g. BOOT) must be released first.
        states[i].armed = level != 0;
    }

    while (true) {
        const TickType_t now = xTaskGetTickCount();
        for (size_t i = 0; i < kButtons.size(); ++i) {
            ButtonState& state = states[i];
            const Button button = kButtons[i].button;
            const int sampled = gpio_get_level(kButtons[i].gpio);
            if (sampled != state.sampled_level) {
                state.sampled_level = sampled;
                state.sampled_at = now;
            }
            if (sampled != state.stable_level && now - state.sampled_at >= kButtonDebounce) {
                state.stable_level = sampled;
                if (sampled == 0) {
                    if (state.armed) {
                        state.pressed_at = now;
                        state.long_sent = false;
                    }
                } else if (!state.armed) {
                    state.armed = true;
                } else if (!state.long_sent) {
                    const ButtonEvent event = {button, ButtonAction::kClick};
                    xQueueSend(queue_, &event, 0);
                }
            }
            if (state.armed && state.stable_level == 0) {
                const TickType_t held = now - state.pressed_at;
                if (!state.long_sent && held >= kLongPress) {
                    state.long_sent = true;
                    const ButtonEvent event = {button, ButtonAction::kLongPress};
                    xQueueSend(queue_, &event, 0);
                }
                if (button == Button::kDown && held >= kPowerHold &&
                    held < kPowerHold + kButtonPoll) {
                    const ButtonEvent event = {button, ButtonAction::kPowerHold};
                    xQueueSend(queue_, &event, 0);
                }
            }
        }
        vTaskDelay(kButtonPoll);
    }
}

bool Board::WaitButton(ButtonEvent* event, TickType_t timeout) {
    return queue_ != nullptr && xQueueReceive(queue_, event, timeout) == pdTRUE;
}

void Board::DrainButtons() {
    ButtonEvent event;
    while (queue_ != nullptr && xQueueReceive(queue_, &event, 0) == pdTRUE) {
    }
}

i2c_master_bus_handle_t Board::I2cBus() {
    if (i2c_tried_) {
        return i2c_;
    }
    i2c_tried_ = true;
    gpio_config_t power = {};
    power.pin_bit_mask = 1ULL << BOARD_AUDIO_POWER;
    power.mode = GPIO_MODE_OUTPUT;
    gpio_config(&power);
    gpio_hold_dis(BOARD_AUDIO_POWER);
    gpio_set_level(BOARD_AUDIO_POWER, 1);
    vTaskDelay(pdMS_TO_TICKS(20));

    i2c_master_bus_config_t config = {};
    config.i2c_port = I2C_NUM_0;
    config.sda_io_num = BOARD_I2C_SDA;
    config.scl_io_num = BOARD_I2C_SCL;
    config.clk_source = I2C_CLK_SRC_DEFAULT;
    config.glitch_ignore_cnt = 7;
    config.flags.enable_internal_pullup = 1;
    if (i2c_new_master_bus(&config, &i2c_) != ESP_OK) {
        ESP_LOGE(kTag, "i2c bus failed");
        i2c_ = nullptr;
    }
    return i2c_;
}

PowerInfo Board::ReadPower() {
    PowerInfo info;
    info.charging = gpio_get_level(BOARD_CHARGE_DETECT) == 0;
    if (adc_ == nullptr || adc_cali_ == nullptr) {
        return info;
    }
    int sum_mv = 0;
    for (int i = 0; i < 8; ++i) {
        int raw = 0;
        int pin_mv = 0;
        if (adc_oneshot_read(adc_, kBatteryAdcChannel, &raw) != ESP_OK ||
            adc_cali_raw_to_voltage(adc_cali_, raw, &pin_mv) != ESP_OK) {
            return info;
        }
        sum_mv += pin_mv * 2;  // 1:2 resistor divider
    }
    const int mv = sum_mv / 8;
    // Li-ion discharge curve fit from the Zectrix reference firmware.
    const int percent = (-mv * mv + 9016 * mv - 19189000) / 10000;
    info.valid = mv > 0;
    info.battery_mv = static_cast<uint16_t>(std::max(0, mv));
    info.percent = static_cast<uint8_t>(std::clamp(percent, 0, 100));
    return info;
}

void Board::SetPowerLed(bool on) {
    gpio_set_level(BOARD_POWER_LED, on ? 0 : 1);  // active low
}

void Board::PowerOff() {
    // DOWN is also the hardware power key: while it is held the board stays
    // powered, and it would wake the deep sleep below at once.
    for (int i = 0; i < 500 && gpio_get_level(BOARD_BUTTON_DOWN) == 0; ++i) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    vTaskDelay(pdMS_TO_TICKS(50));
    gpio_hold_dis(BOARD_VBAT_LATCH);
    gpio_set_level(BOARD_VBAT_LATCH, 0);
    gpio_hold_en(BOARD_VBAT_LATCH);
    vTaskDelay(pdMS_TO_TICKS(500));
    // Still running: USB keeps the rail up. Sleep until DOWN (the power key) is pressed.
    ESP_LOGI(kTag, "external power present, entering deep sleep");
    gpio_hold_dis(BOARD_VBAT_LATCH);
    gpio_set_level(BOARD_VBAT_LATCH, 1);
    gpio_hold_en(BOARD_VBAT_LATCH);
    gpio_deep_sleep_hold_en();
    rtc_gpio_pullup_en(BOARD_BUTTON_DOWN);
    rtc_gpio_pulldown_dis(BOARD_BUTTON_DOWN);
    esp_sleep_enable_ext0_wakeup(BOARD_BUTTON_DOWN, 0);
    esp_deep_sleep_start();
}
