#ifndef READER_BOARD_H_
#define READER_BOARD_H_

#include <cstdint>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

// ZECTRIX NOTE4 devkit pin map (see wiki.zectrix.com NOTE4 development guide).
#define BOARD_BUTTON_UP GPIO_NUM_39
#define BOARD_BUTTON_DOWN GPIO_NUM_18
#define BOARD_BUTTON_OK GPIO_NUM_0
#define BOARD_VBAT_LATCH GPIO_NUM_17
#define BOARD_POWER_LED GPIO_NUM_3
#define BOARD_CHARGE_DETECT GPIO_NUM_2
#define BOARD_CHARGE_FULL GPIO_NUM_1
// Shared I2C bus: ES8311 codec (0x18) and PCF8563 RTC (0x51). The audio rail
// (GPIO42) powers the codec side of the bus.
#define BOARD_I2C_SDA GPIO_NUM_47
#define BOARD_I2C_SCL GPIO_NUM_48
#define BOARD_AUDIO_POWER GPIO_NUM_42

enum class Button : uint8_t {
    kUp = 0,
    kDown,
    kOk,
};

enum class ButtonAction : uint8_t {
    kClick = 0,
    kLongPress,
    // DOWN held for 1.5 s: global power-off gesture (DOWN is also the hardware power key).
    kPowerHold,
};

struct ButtonEvent {
    Button button = Button::kOk;
    ButtonAction action = ButtonAction::kClick;
};

struct PowerInfo {
    bool valid = false;
    uint16_t battery_mv = 0;
    uint8_t percent = 0;
    bool charging = false;
};

class Board {
public:
    static Board& Get();

    esp_err_t Init();

    // Waits for a button event. Returns false on timeout.
    bool WaitButton(ButtonEvent* event, TickType_t timeout);
    void DrainButtons();

    // The shared I2C bus, created on first use (nullptr if that failed).
    i2c_master_bus_handle_t I2cBus();

    PowerInfo ReadPower();
    void SetPowerLed(bool on);

    // Releases the battery latch. On USB power the board keeps running, so
    // the caller should fall back to deep sleep.
    void PowerOff();

private:
    Board() = default;

    struct ButtonState {
        int stable_level = 1;
        int sampled_level = 1;
        TickType_t sampled_at = 0;
        TickType_t pressed_at = 0;
        bool armed = false;
        bool long_sent = false;
    };

    static void ButtonTaskEntry(void* arg);
    void ButtonTask();
    void InitBatteryAdc();

    QueueHandle_t queue_ = nullptr;
    adc_oneshot_unit_handle_t adc_ = nullptr;
    adc_cali_handle_t adc_cali_ = nullptr;
    i2c_master_bus_handle_t i2c_ = nullptr;
    bool i2c_tried_ = false;
};

#endif  // READER_BOARD_H_
