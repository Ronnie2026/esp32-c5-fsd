#ifndef AUDIO_PROMPT_H
#define AUDIO_PROMPT_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    AUDIO_TONE_NONE = 0,
    AUDIO_TONE_ENGAGE = 1,
    AUDIO_TONE_DISENGAGE = 2,
    AUDIO_TONE_OBSTACLE_ALERT = 3,
} audio_tone_t;

typedef struct {
    bool driver_ready;
    bool enabled;
    uint32_t played_count;
    uint32_t skipped_count;
    uint8_t last_tone;
} audio_prompt_status_t;

void audio_prompt_init(void);
void audio_prompt_set_enabled(bool enabled);
bool audio_prompt_play_tone(audio_tone_t tone);
audio_prompt_status_t audio_prompt_snapshot(void);

#ifdef __cplusplus
}
#endif

#endif
