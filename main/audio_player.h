#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "audio_config.h"

typedef enum {
    AUDIO_PLAYER_CMD_PLAY = 0,
    AUDIO_PLAYER_CMD_PAUSE,
    AUDIO_PLAYER_CMD_TOGGLE,
    AUDIO_PLAYER_CMD_PREV,
    AUDIO_PLAYER_CMD_NEXT,
    AUDIO_PLAYER_CMD_SET_TRACK,
    AUDIO_PLAYER_CMD_SET_VOLUME,
    AUDIO_PLAYER_CMD_SET_MODE,
    AUDIO_PLAYER_CMD_SUSPEND_STORAGE,
    AUDIO_PLAYER_CMD_RESUME_STORAGE,
} audio_player_cmd_type_t;

typedef struct {
    audio_player_cmd_type_t type;
    int32_t index;
    uint8_t volume;
    audio_mode_t mode;
} audio_player_cmd_t;

typedef struct {
    bool playing;
    int32_t current_index;
    uint8_t volume;
    audio_mode_t mode;
    uint16_t sample_rate;
    uint32_t duration_ms;
    char error[64];
} audio_player_state_t;

void audio_player_state_defaults(audio_player_state_t *state);
bool audio_player_state_equal(const audio_player_state_t *a,
                              const audio_player_state_t *b);
bool audio_player_command_uses_track(const audio_player_cmd_t *cmd);
int32_t audio_player_choose_next(int32_t current, uint32_t count,
                                 audio_mode_t mode, uint32_t *rng_state);
bool audio_player_apply_command(audio_player_state_t *state,
                                const audio_player_cmd_t *cmd,
                                uint32_t track_count);

esp_err_t audio_player_init(void);
esp_err_t audio_player_start(void);
esp_err_t audio_player_command(const audio_player_cmd_t *cmd);
audio_player_state_t audio_player_state(void);
void audio_player_shutdown_for_storage(bool *was_playing);
void audio_player_resume_after_storage(bool was_playing);
