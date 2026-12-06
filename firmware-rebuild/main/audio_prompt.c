#include "audio_prompt.h"

#include "driver/i2s_std.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <string.h>

#define TAG "audio_tts"
#define AUDIO_SAMPLE_RATE 16000u
#define AUDIO_TONE_SAMPLES 1600u  // 100ms tone burst

static portMUX_TYPE audio_lock = portMUX_INITIALIZER_UNLOCKED;
static audio_prompt_status_t astate;
static QueueHandle_t audio_queue = NULL;
static StaticQueue_t audio_queue_buf;
static uint8_t audio_queue_storage[8 * sizeof(uint8_t)];
static i2s_chan_handle_t tx_chan = NULL;

static void synthesize_square_pcm(int16_t *buf, size_t samples, uint32_t freq_hz, int16_t amp)
{
    uint32_t half_period = (freq_hz > 0u) ? (AUDIO_SAMPLE_RATE / (2u * freq_hz)) : 16u;
    if (half_period == 0u) half_period = 1u;
    for (size_t i = 0; i < samples; ++i) {
        buf[i] = ((i / half_period) & 1u) ? amp : (int16_t)(-amp);
    }
}

static void audio_task(void *arg)
{
    (void)arg;
    int16_t pcm[320];  // 20ms chunk at 16kHz
    uint8_t tone_id = 0;
    for (;;) {
        if (xQueueReceive(audio_queue, &tone_id, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (tx_chan == NULL) {
            taskENTER_CRITICAL(&audio_lock);
            astate.skipped_count++;
            taskEXIT_CRITICAL(&audio_lock);
            continue;
        }
        uint32_t freq = (tone_id == AUDIO_TONE_ENGAGE) ? 880u
                        : ((tone_id == AUDIO_TONE_DISENGAGE) ? 440u : 1200u);
        synthesize_square_pcm(pcm, sizeof(pcm) / sizeof(pcm[0]), freq, 4096);
        for (int b = 0; b < 5; ++b) {
            size_t written = 0;
            i2s_channel_write(tx_chan, pcm, sizeof(pcm), &written, pdMS_TO_TICKS(50));
        }
        taskENTER_CRITICAL(&audio_lock);
        astate.played_count++;
        astate.last_tone = tone_id;
        taskEXIT_CRITICAL(&audio_lock);
    }
}

void audio_prompt_init(void)
{
#if defined(CONFIG_P4_I2S_BCLK_GPIO) && (CONFIG_P4_I2S_BCLK_GPIO >= 0) && \
    defined(CONFIG_P4_I2S_WS_GPIO) && (CONFIG_P4_I2S_WS_GPIO >= 0) && \
    defined(CONFIG_P4_I2S_DOUT_GPIO) && (CONFIG_P4_I2S_DOUT_GPIO >= 0)
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    if (i2s_new_channel(&chan_cfg, &tx_chan, NULL) == ESP_OK) {
        i2s_std_config_t std_cfg = {
            .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
            .slot_cfg = I2S_STD_MSB_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
            .gpio_cfg = {
                .mclk = I2S_GPIO_UNUSED,
                .bclk = CONFIG_P4_I2S_BCLK_GPIO,
                .ws = CONFIG_P4_I2S_WS_GPIO,
                .dout = CONFIG_P4_I2S_DOUT_GPIO,
                .din = I2S_GPIO_UNUSED,
            },
        };
        if (i2s_channel_init_std_mode(tx_chan, &std_cfg) == ESP_OK &&
            i2s_channel_enable(tx_chan) == ESP_OK) {
            astate.driver_ready = true;
        } else {
            i2s_del_channel(tx_chan);
            tx_chan = NULL;
        }
    }
#endif
    if (audio_queue == NULL) {
        audio_queue = xQueueCreateStatic(8, sizeof(uint8_t), audio_queue_storage, &audio_queue_buf);
        xTaskCreate(audio_task, "audio_tts", 3072, NULL, 3, NULL);
    }
    ESP_LOGI(TAG, "Audio prompt engine initialized (i2s_ready=%s)",
             astate.driver_ready ? "true" : "false");
}

void audio_prompt_set_enabled(bool enabled)
{
    taskENTER_CRITICAL(&audio_lock);
    astate.enabled = enabled;
    taskEXIT_CRITICAL(&audio_lock);
}

bool audio_prompt_play_tone(audio_tone_t tone)
{
    if (tone == AUDIO_TONE_NONE || audio_queue == NULL) {
        return false;
    }
    taskENTER_CRITICAL(&audio_lock);
    bool en = astate.enabled;
    taskEXIT_CRITICAL(&audio_lock);
    if (!en) {
        return false;
    }
    uint8_t val = (uint8_t)tone;
    return xQueueSend(audio_queue, &val, 0) == pdTRUE;
}

audio_prompt_status_t audio_prompt_snapshot(void)
{
    audio_prompt_status_t snap;
    taskENTER_CRITICAL(&audio_lock);
    snap = astate;
    taskEXIT_CRITICAL(&audio_lock);
    return snap;
}
