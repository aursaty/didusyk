#include "tea/sound.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

#include "board.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

namespace sound {
namespace {

constexpr char kTag[] = "sound";

// NOTE4 audio wiring (Zectrix reference board config).
constexpr gpio_num_t kPinMclk = GPIO_NUM_14;
constexpr gpio_num_t kPinBclk = GPIO_NUM_15;
constexpr gpio_num_t kPinWs = GPIO_NUM_38;
constexpr gpio_num_t kPinDout = GPIO_NUM_45;
constexpr gpio_num_t kPinAmp = GPIO_NUM_46;

constexpr int kRate = 16000;
constexpr int kVoices = 4;           // melody notes overlap and ring out
constexpr int kVoiceLen = kRate;     // 1 s per note at most
constexpr int kBlock = 256;          // frames per I2S write (16 ms)
constexpr int kIdleClosePolls = 100;  // 20 ms polls: amp off after 2 s of silence

struct Partial {
    float ratio, amp, tau;  // tau: decay time constant in seconds
};
struct Timbre {
    const Partial* p;
    int n;
    float vibrato;  // depth as a fraction of the pitch, starts after the attack has settled
};

constexpr Partial kBellP[] = {{1, 1, 0.8f}, {2.0f, 0.45f, 0.5f}, {3.0f, 0.25f, 0.3f},
                              {4.16f, 0.18f, 0.2f}, {5.43f, 0.08f, 0.12f}};
// Guzheng-like pluck: bright attack, upper harmonics die first, a little vibrato as it rings
constexpr Partial kPluckP[] = {{1, 1, 0.45f}, {2, 0.6f, 0.25f}, {3, 0.4f, 0.15f},
                               {4, 0.22f, 0.1f}, {5, 0.12f, 0.07f}};
constexpr Partial kBlipP[] = {{1, 1, 0.07f}, {2, 0.3f, 0.04f}};
constexpr Partial kTickP[] = {{1, 1, 0.006f}, {2.7f, 0.7f, 0.004f}};

enum TimbreId : uint8_t { kBell, kPluck, kBlip };
constexpr Timbre kTimbres[] = {{kBellP, 5, 0}, {kPluckP, 5, 0.005f}, {kBlipP, 2, 0}};

int16_t g_sine[1024];

float MidiHz(int m) {
    return 440.0f * powf(2.0f, (m - 69) / 12.0f);
}

// Renders one note into out[0..n): additive partials with exponential decay,
// 2 ms attack, 15 ms fade-out.
void Render(int16_t* out, int n, float f0, const Timbre& tb, float gain) {
    uint32_t phase[6] = {};
    uint32_t inc[6];
    float env[6];
    float mul[6];
    float total = 0;
    int np = 0;
    for (int i = 0; i < tb.n && np < 6; i++) {
        const float f = f0 * tb.p[i].ratio;
        if (f >= kRate / 2) {
            continue;
        }
        inc[np] = static_cast<uint32_t>(f / kRate * 4294967296.0f);
        env[np] = tb.p[i].amp;
        mul[np] = expf(-1.0f / (tb.p[i].tau * kRate));
        total += tb.p[i].amp;
        np++;
    }
    // Headroom for a few overlapping voices; the mixer clips the rest.
    const float scale = gain * 0.45f / total;
    const int attack = kRate / 500;
    const int fade = kRate * 15 / 1000;
    const int vib_start = kRate / 8;
    uint32_t vib = 0;
    const uint32_t vib_inc = static_cast<uint32_t>(5.5f / kRate * 4294967296.0f);
    for (int s = 0; s < n; s++) {
        float v = 0;
        float bend = 1;
        if (tb.vibrato > 0 && s > vib_start) {
            vib += vib_inc;
            bend = 1 + tb.vibrato * g_sine[vib >> 22] / 32767.0f;
        }
        for (int k = 0; k < np; k++) {
            v += g_sine[phase[k] >> 22] * env[k];
            env[k] *= mul[k];
            phase[k] += bend == 1 ? inc[k] : static_cast<uint32_t>(inc[k] * bend);
        }
        if (s < attack) {
            v *= static_cast<float>(s) / attack;
        }
        if (s > n - fade) {
            v *= static_cast<float>(n - s) / fade;
        }
        out[s] = static_cast<int16_t>(std::clamp(static_cast<int>(v * scale), -32767, 32767));
    }
}

struct Note {
    uint16_t at, ms;
    uint8_t midi, timbre, gain;  // gain 0..100
};

// Steep finished: the old C6-E6-G6 chime as bells, three times
constexpr Note kDone[] = {
    {0, 900, 84, kBell, 80},    {170, 900, 88, kBell, 80},  {340, 1000, 91, kBell, 85},
    {1150, 900, 84, kBell, 80}, {1320, 900, 88, kBell, 80}, {1490, 1000, 91, kBell, 85},
    {2300, 900, 84, kBell, 80}, {2470, 900, 88, kBell, 80}, {2640, 1000, 96, kBell, 90},
};
constexpr Note kSessionDone[] = {
    {0, 500, 93, kPluck, 70},   {140, 500, 91, kPluck, 70},  {280, 500, 88, kPluck, 70},
    {420, 500, 86, kPluck, 70}, {560, 600, 84, kPluck, 75},  {760, 1000, 81, kPluck, 75},
    {1300, 1000, 84, kBell, 85}, {1300, 1000, 91, kBell, 60},
};
constexpr Note kNextSteep[] = {{0, 140, 88, kBlip, 70}, {90, 200, 93, kBlip, 70}};
constexpr Note kPrevSteep[] = {{0, 140, 93, kBlip, 60}, {90, 200, 88, kBlip, 60}};
// Mo Li Hua, first phrase: mi mi sol la do' do' la sol, sol la sol
constexpr Note kStartup[] = {
    {0, 550, 88, kPluck, 75},    {300, 550, 88, kPluck, 70},  {450, 550, 91, kPluck, 70},
    {600, 550, 93, kPluck, 70},  {750, 550, 96, kPluck, 75},  {900, 550, 96, kPluck, 70},
    {1050, 550, 93, kPluck, 70}, {1200, 600, 91, kPluck, 75}, {1500, 550, 91, kPluck, 70},
    {1650, 550, 93, kPluck, 70}, {1800, 1000, 91, kPluck, 80},
};

struct Melody {
    const Note* notes;
    int n;
};
#define MEL(a) Melody{a, sizeof(a) / sizeof(a[0])}

Melody MelodyFor(Sfx s) {
    switch (s) {
        case Sfx::kStartup:
            return MEL(kStartup);
        case Sfx::kDone:
            return MEL(kDone);
        case Sfx::kSessionDone:
            return MEL(kSessionDone);
        case Sfx::kNextSteep:
            return MEL(kNextSteep);
        case Sfx::kPrevSteep:
            return MEL(kPrevSteep);
        default:
            return {nullptr, 0};
    }
}

struct Voice {
    int16_t* buf = nullptr;
    int len = 0;
    int pos = 0;  // pos >= len: idle
    uint32_t started = 0;
};

// One-shots are rendered once and never rewritten.
int16_t g_tick[kRate * 30 / 1000];
int16_t g_tock[kRate * 30 / 1000];

Voice g_voices[kVoices];
const int16_t* g_shot = nullptr;
int g_shot_len = 0;
int g_shot_pos = 0;

QueueHandle_t g_queue = nullptr;
esp_codec_dev_handle_t g_codec = nullptr;
bool g_open = false;
std::atomic<int> g_volume{70};
int g_applied_volume = -1;
bool g_init_done = false;
bool g_ok = false;

void StartNote(const Note& nt, uint32_t now) {
    int v = -1;
    for (int i = 0; i < kVoices && v < 0; i++) {
        if (g_voices[i].pos >= g_voices[i].len) {
            v = i;
        }
    }
    if (v < 0) {  // all ringing: cut the oldest
        v = 0;
        for (int i = 1; i < kVoices; i++) {
            if (g_voices[i].started < g_voices[v].started) {
                v = i;
            }
        }
    }
    Voice& voice = g_voices[v];
    voice.len = std::min(kRate * nt.ms / 1000, kVoiceLen);
    Render(voice.buf, voice.len, MidiHz(nt.midi), kTimbres[nt.timbre], nt.gain / 100.0f);
    voice.pos = 0;
    voice.started = now;
}

bool Busy() {
    for (const Voice& v : g_voices) {
        if (v.pos < v.len) {
            return true;
        }
    }
    return g_shot_pos < g_shot_len;
}

void OpenCodec() {
    if (g_open) {
        return;
    }
    esp_codec_dev_sample_info_t fs = {};
    fs.bits_per_sample = 16;
    fs.channel = 2;
    fs.sample_rate = kRate;
    if (esp_codec_dev_open(g_codec, &fs) == ESP_CODEC_DEV_OK) {
        g_open = true;
        g_applied_volume = -1;
    }
}

void CloseCodec() {
    if (g_open) {
        esp_codec_dev_close(g_codec);
        g_open = false;
    }
}

void SoundTask(void*) {
    static int16_t frame[kBlock * 2];
    Melody mel{nullptr, 0};
    int next = 0;
    uint32_t t0 = 0;      // melody start, in samples
    uint32_t clock = 0;   // samples written
    int idle_blocks = 0;
    while (true) {
        const bool active = mel.notes != nullptr || Busy();
        uint8_t id;
        // Block while silent (closing the codec after a while); poll while playing.
        TickType_t wait = active ? 0 : (g_open ? pdMS_TO_TICKS(20) : portMAX_DELAY);
        while (xQueueReceive(g_queue, &id, wait) == pdTRUE) {
            wait = 0;
            const Sfx sfx = static_cast<Sfx>(id);
            const Melody m = MelodyFor(sfx);
            if (m.notes != nullptr) {
                mel = m;
                next = 0;
                t0 = clock;
            } else {
                g_shot = sfx == Sfx::kTick ? g_tick : g_tock;
                g_shot_len = sizeof(g_tick) / sizeof(g_tick[0]);
                g_shot_pos = 0;
            }
        }
        if (mel.notes == nullptr && !Busy()) {
            if (g_open && ++idle_blocks > kIdleClosePolls) {
                CloseCodec();
            }
            continue;
        }
        idle_blocks = 0;
        OpenCodec();
        if (!g_open) {
            vTaskDelay(pdMS_TO_TICKS(100));
            mel = {nullptr, 0};
            for (Voice& v : g_voices) {
                v.pos = v.len;
            }
            g_shot_pos = g_shot_len;
            continue;
        }
        const int volume = g_volume.load();
        if (volume != g_applied_volume) {
            esp_codec_dev_set_out_vol(g_codec, volume);
            g_applied_volume = volume;
        }
        while (mel.notes != nullptr && next < mel.n &&
               clock - t0 >= static_cast<uint32_t>(mel.notes[next].at) * kRate / 1000) {
            StartNote(mel.notes[next++], clock);
        }
        if (mel.notes != nullptr && next >= mel.n) {
            mel = {nullptr, 0};
        }
        for (int s = 0; s < kBlock; s++) {
            int sum = 0;
            for (Voice& v : g_voices) {
                if (v.pos < v.len) {
                    sum += v.buf[v.pos++];
                }
            }
            if (g_shot_pos < g_shot_len) {
                sum += g_shot[g_shot_pos++];
            }
            const int16_t sample = static_cast<int16_t>(std::clamp(sum, -32767, 32767));
            frame[2 * s] = sample;
            frame[2 * s + 1] = sample;
        }
        esp_codec_dev_write(g_codec, frame, sizeof(frame));
        clock += kBlock;
    }
}

bool InitCodec() {
    i2c_master_bus_handle_t bus = Board::Get().I2cBus();
    if (bus == nullptr) {
        return false;
    }

    i2s_chan_handle_t tx = nullptr;
    i2s_chan_config_t chan_config = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_config.auto_clear = true;  // silence, not the last buffer, on underrun
    if (i2s_new_channel(&chan_config, &tx, nullptr) != ESP_OK) {
        ESP_LOGE(kTag, "i2s channel failed");
        return false;
    }
    i2s_std_config_t std_config = {};
    std_config.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(kRate);
    std_config.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    std_config.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                              I2S_SLOT_MODE_STEREO);
    std_config.gpio_cfg.mclk = kPinMclk;
    std_config.gpio_cfg.bclk = kPinBclk;
    std_config.gpio_cfg.ws = kPinWs;
    std_config.gpio_cfg.dout = kPinDout;
    std_config.gpio_cfg.din = I2S_GPIO_UNUSED;
    if (i2s_channel_init_std_mode(tx, &std_config) != ESP_OK) {
        ESP_LOGE(kTag, "i2s init failed");
        return false;
    }

    audio_codec_i2s_cfg_t i2s_cfg = {};
    i2s_cfg.port = I2S_NUM_0;
    i2s_cfg.tx_handle = tx;
    const audio_codec_data_if_t* data_if = audio_codec_new_i2s_data(&i2s_cfg);

    audio_codec_i2c_cfg_t i2c_cfg = {};
    i2c_cfg.port = I2C_NUM_0;
    i2c_cfg.addr = ES8311_CODEC_DEFAULT_ADDR;
    i2c_cfg.bus_handle = bus;
    const audio_codec_ctrl_if_t* ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    const audio_codec_gpio_if_t* gpio_if = audio_codec_new_gpio();
    if (data_if == nullptr || ctrl_if == nullptr || gpio_if == nullptr) {
        ESP_LOGE(kTag, "codec interfaces failed");
        return false;
    }

    es8311_codec_cfg_t es_cfg = {};
    es_cfg.ctrl_if = ctrl_if;
    es_cfg.gpio_if = gpio_if;
    es_cfg.codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC;
    es_cfg.pa_pin = kPinAmp;
    es_cfg.use_mclk = true;
    es_cfg.hw_gain.pa_voltage = 5.0;
    es_cfg.hw_gain.codec_dac_voltage = 3.3;
    const audio_codec_if_t* codec_if = es8311_codec_new(&es_cfg);
    if (codec_if == nullptr) {
        ESP_LOGE(kTag, "ES8311 not found");
        return false;
    }

    esp_codec_dev_cfg_t dev_cfg = {};
    dev_cfg.dev_type = ESP_CODEC_DEV_TYPE_OUT;
    dev_cfg.codec_if = codec_if;
    dev_cfg.data_if = data_if;
    g_codec = esp_codec_dev_new(&dev_cfg);
    return g_codec != nullptr;
}

}  // namespace

bool Init() {
    if (g_init_done) {
        return g_ok;
    }
    g_init_done = true;
    for (int i = 0; i < 1024; i++) {
        g_sine[i] = static_cast<int16_t>(32767 * sinf(i * 2 * static_cast<float>(M_PI) / 1024));
    }
    for (Voice& v : g_voices) {
        v.buf = static_cast<int16_t*>(
            heap_caps_malloc(kVoiceLen * sizeof(int16_t), MALLOC_CAP_SPIRAM));
        if (v.buf == nullptr) {
            return false;
        }
    }
    const Timbre tick{kTickP, 2, 0};
    Render(g_tick, sizeof(g_tick) / sizeof(g_tick[0]), 2600, tick, 1.6f);
    Render(g_tock, sizeof(g_tock) / sizeof(g_tock[0]), 1900, tick, 1.6f);
    if (!InitCodec()) {
        ESP_LOGW(kTag, "codec unavailable, running silent");
        return false;
    }
    g_queue = xQueueCreate(8, 1);
    if (g_queue == nullptr ||
        xTaskCreatePinnedToCore(SoundTask, "sound", 4096, nullptr, 5, nullptr, 1) != pdPASS) {
        return false;
    }
    g_ok = true;
    return true;
}

void Play(Sfx sfx) {
    if (g_queue != nullptr) {
        const uint8_t id = static_cast<uint8_t>(sfx);
        xQueueSend(g_queue, &id, 0);
    }
}

void SetVolume(int percent) {
    g_volume = std::clamp(percent, 0, 100);
}

}  // namespace sound
