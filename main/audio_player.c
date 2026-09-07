#include "audio_player.h"

#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "audio_catalog.h"
#include "bsp_audio.h"
#include "fam1_format.h"
#endif

static audio_player_state_t s_state;
static uint32_t s_rng = 1;
static bool s_state_ready;
static bool s_storage_suspended;

#ifdef ESP_PLATFORM
static portMUX_TYPE s_state_mux = portMUX_INITIALIZER_UNLOCKED;
static const char *TAG = "audio_player";
static QueueHandle_t s_cmdq;
static TaskHandle_t s_task;
static SemaphoreHandle_t s_track_mutex;
static fam1_header_t s_header;
static uint32_t s_generation;
static uint32_t s_block_offset;
static bool s_track_open;
static bool s_hw_ready;

typedef struct {
    uint32_t index;
    uint32_t generation;
} catalog_reader_ctx_t;

static bool catalog_reader_read(void *ctx, uint32_t offset, void *out, size_t len)
{
    catalog_reader_ctx_t *reader = ctx;
    return audio_catalog_read_at(reader->index, reader->generation, offset, out, len);
}
#endif

static void state_lock(void)
{
#ifdef ESP_PLATFORM
    taskENTER_CRITICAL(&s_state_mux);
#endif
}

static void state_unlock(void)
{
#ifdef ESP_PLATFORM
    taskEXIT_CRITICAL(&s_state_mux);
#endif
}

static void ensure_state_ready(void)
{
    if (s_state_ready) return;
    audio_player_state_defaults(&s_state);
    s_state_ready = true;
}

void audio_player_state_defaults(audio_player_state_t *state)
{
    if (!state) return;
    memset(state, 0, sizeof(*state));
    state->playing = false;
    state->current_index = -1;
    state->volume = 50;
    state->mode = AUDIO_MODE_LOOP;
}

bool audio_player_state_equal(const audio_player_state_t *a,
                              const audio_player_state_t *b)
{
    if (!a || !b) return false;
    return a->playing == b->playing &&
           a->current_index == b->current_index &&
           a->volume == b->volume &&
           a->mode == b->mode &&
           a->sample_rate == b->sample_rate &&
           a->duration_ms == b->duration_ms &&
           strcmp(a->error, b->error) == 0;
}

bool audio_player_command_uses_track(const audio_player_cmd_t *cmd)
{
    if (!cmd) return false;
    switch (cmd->type) {
    case AUDIO_PLAYER_CMD_PLAY:
    case AUDIO_PLAYER_CMD_TOGGLE:
    case AUDIO_PLAYER_CMD_PREV:
    case AUDIO_PLAYER_CMD_NEXT:
    case AUDIO_PLAYER_CMD_SET_TRACK:
    case AUDIO_PLAYER_CMD_RESUME_STORAGE:
        return true;
    default:
        return false;
    }
}

static bool storage_suspended(void)
{
    state_lock();
    bool suspended = s_storage_suspended;
    state_unlock();
    return suspended;
}

static uint32_t next_random(uint32_t *rng_state)
{
    uint32_t value = rng_state && *rng_state ? *rng_state : 1u;
    value = value * 1664525u + 1013904223u;
    if (rng_state) *rng_state = value;
    return value;
}

int32_t audio_player_choose_next(int32_t current, uint32_t count,
                                 audio_mode_t mode, uint32_t *rng_state)
{
    if (count == 0) return -1;
    if (current < 0 || (uint32_t)current >= count) return 0;
    if (mode == AUDIO_MODE_ONE) return current;
    if (mode == AUDIO_MODE_RANDOM) {
        if (count == 1) return current;
        uint32_t offset = next_random(rng_state) % (count - 1u);
        return (int32_t)(((uint32_t)current + 1u + offset) % count);
    }
    return (int32_t)(((uint32_t)current + 1u) % count);
}

static int32_t choose_previous(int32_t current, uint32_t count)
{
    if (count == 0) return -1;
    if (current < 0 || (uint32_t)current >= count) return 0;
    return current == 0 ? (int32_t)count - 1 : current - 1;
}

bool audio_player_apply_command(audio_player_state_t *state,
                                const audio_player_cmd_t *cmd,
                                uint32_t track_count)
{
    if (!state || !cmd) return false;
    switch (cmd->type) {
    case AUDIO_PLAYER_CMD_PLAY:
        if (track_count == 0) return false;
        if (state->current_index < 0 || (uint32_t)state->current_index >= track_count)
            state->current_index = 0;
        state->playing = true;
        return true;
    case AUDIO_PLAYER_CMD_PAUSE:
        state->playing = false;
        return true;
    case AUDIO_PLAYER_CMD_TOGGLE:
        if (state->playing) {
            state->playing = false;
            return true;
        }
        if (track_count == 0) return false;
        if (state->current_index < 0 || (uint32_t)state->current_index >= track_count)
            state->current_index = 0;
        state->playing = true;
        return true;
    case AUDIO_PLAYER_CMD_PREV:
        state->current_index = choose_previous(state->current_index, track_count);
        return state->current_index >= 0;
    case AUDIO_PLAYER_CMD_NEXT:
        state->current_index = audio_player_choose_next(state->current_index,
                                                        track_count,
                                                        AUDIO_MODE_LOOP, &s_rng);
        return state->current_index >= 0;
    case AUDIO_PLAYER_CMD_SET_TRACK:
        if (cmd->index < 0 || (uint32_t)cmd->index >= track_count) return false;
        state->current_index = cmd->index;
        return true;
    case AUDIO_PLAYER_CMD_SET_VOLUME:
        if (cmd->volume > 100) return false;
        state->volume = cmd->volume;
        return true;
    case AUDIO_PLAYER_CMD_SET_MODE:
        if (cmd->mode < AUDIO_MODE_LOOP || cmd->mode > AUDIO_MODE_RANDOM) return false;
        state->mode = cmd->mode;
        return true;
    case AUDIO_PLAYER_CMD_SUSPEND_STORAGE:
        state->playing = false;
        return true;
    case AUDIO_PLAYER_CMD_RESUME_STORAGE:
        if (track_count == 0) return false;
        if (state->current_index < 0 || (uint32_t)state->current_index >= track_count)
            state->current_index = 0;
        state->playing = true;
        return true;
    default:
        return false;
    }
}

#ifdef ESP_PLATFORM
static bool command_starts_runtime(const audio_player_cmd_t *cmd)
{
    if (!cmd) return false;
    switch (cmd->type) {
    case AUDIO_PLAYER_CMD_PLAY:
    case AUDIO_PLAYER_CMD_RESUME_STORAGE:
        return true;
    case AUDIO_PLAYER_CMD_TOGGLE:
        return !audio_player_state().playing;
    default:
        return false;
    }
}

static esp_err_t ensure_audio_hw(void)
{
    if (s_hw_ready) return ESP_OK;
    esp_err_t err = bsp_audio_init();
    if (err != ESP_OK) return err;
    bsp_audio_set_volume(audio_player_state().volume);
    s_hw_ready = true;
    ESP_LOGI(TAG, "audio hardware started heap=%lu",
             (unsigned long)esp_get_free_heap_size());
    return ESP_OK;
}

static void close_track(void)
{
    s_track_open = false;
    memset(&s_header, 0, sizeof(s_header));
    s_block_offset = 0;
}

static void release_audio_hw(void)
{
    if (!s_hw_ready) return;
    bsp_audio_deinit();
    s_hw_ready = false;
    ESP_LOGI(TAG, "audio hardware stopped heap=%lu",
             (unsigned long)esp_get_free_heap_size());
}

static bool open_track(void)
{
    TickType_t started = xTaskGetTickCount();
    audio_track_t track;
    audio_player_state_t state = audio_player_state();
    if (state.current_index < 0 ||
        !audio_catalog_get((uint32_t)state.current_index, &track)) {
        return false;
    }
    s_generation = audio_catalog_generation();
    catalog_reader_ctx_t ctx = {
        .index = (uint32_t)state.current_index,
        .generation = s_generation,
    };
    fam1_reader_t reader = { .read = catalog_reader_read, .ctx = &ctx };
    if (!fam1_read_header(&reader, track.size, &s_header)) return false;
    if (ensure_audio_hw() != ESP_OK) return false;
    if (bsp_audio_set_format(s_header.sample_rate, 16, 1) != ESP_OK) return false;
    state_lock();
    s_state.sample_rate = s_header.sample_rate;
    s_state.duration_ms = s_header.duration_ms;
    state_unlock();
    s_block_offset = s_header.first_block_offset;
    s_track_open = true;
    ESP_LOGI(TAG, "track ready index=%ld size=%lu in %lu ms",
             (long)state.current_index, (unsigned long)track.size,
             (unsigned long)pdTICKS_TO_MS(xTaskGetTickCount() - started));
    return true;
}

static void set_error(const char *message)
{
    state_lock();
    strncpy(s_state.error, message, sizeof(s_state.error) - 1u);
    s_state.error[sizeof(s_state.error) - 1u] = '\0';
    s_state.playing = false;
    state_unlock();
    close_track();
    release_audio_hw();
}

static void process_command(const audio_player_cmd_t *cmd)
{
    if (!cmd) return;
    ensure_state_ready();
    uint32_t count = audio_catalog_count();
    state_lock();
    int32_t before = s_state.current_index;
    bool was_playing = s_state.playing;
    bool blocked = s_storage_suspended && audio_player_command_uses_track(cmd);
    bool applied = !blocked && audio_player_apply_command(&s_state, cmd, count);
    if (applied) s_state.error[0] = '\0';
    int32_t current = s_state.current_index;
    bool playing = s_state.playing;
    uint8_t volume = s_state.volume;
    state_unlock();
    if (!applied) {
        set_error(blocked ? "storage busy" : "bad command");
        return;
    }
    if (cmd->type == AUDIO_PLAYER_CMD_SET_VOLUME) {
        if (s_hw_ready) bsp_audio_set_volume(volume);
    }
    if (cmd->type == AUDIO_PLAYER_CMD_SET_TRACK ||
        cmd->type == AUDIO_PLAYER_CMD_PREV ||
        cmd->type == AUDIO_PLAYER_CMD_NEXT ||
        before != current ||
        (!was_playing && playing)) {
        close_track();
    }
    if (was_playing && !playing) release_audio_hw();
}

static void finish_current_track(void)
{
    uint32_t count = audio_catalog_count();
    state_lock();
    s_state.current_index = audio_player_choose_next(s_state.current_index,
                                                     count, s_state.mode, &s_rng);
    bool has_track = s_state.current_index >= 0;
    if (!has_track) s_state.playing = false;
    state_unlock();
    close_track();
}

static void play_one_block(void)
{
    if (!s_track_open && !open_track()) {
        set_error("open fail");
        return;
    }
    if (s_block_offset >= s_header.file_size) {
        finish_current_track();
        return;
    }

    uint8_t block[8u + FAM1_BLOCK_SAMPLES / 2u];
    audio_player_state_t state = audio_player_state();
    if (!audio_catalog_read_at((uint32_t)state.current_index, s_generation,
                               s_block_offset, block, 8u)) {
        set_error("read fail");
        return;
    }
    uint16_t encoded_size = (uint16_t)((uint16_t)block[6] | ((uint16_t)block[7] << 8));
    uint32_t block_size = 8u + encoded_size;
    if (block_size > sizeof(block) ||
        !audio_catalog_read_at((uint32_t)state.current_index, s_generation,
                               s_block_offset, block, block_size)) {
        set_error("block fail");
        return;
    }

    int16_t pcm[FAM1_BLOCK_SAMPLES];
    fam1_block_t decoded;
    if (!fam1_decode_block(block, block_size, pcm, FAM1_BLOCK_SAMPLES, &decoded)) {
        set_error("decode fail");
        return;
    }
    if (bsp_audio_write(pcm, (size_t)decoded.sample_count * sizeof(pcm[0])) != ESP_OK) {
        set_error("write fail");
        return;
    }
    s_block_offset += decoded.next_offset;
    if (s_block_offset >= s_header.file_size) finish_current_track();
}

static void audio_player_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (s_track_mutex) xSemaphoreTake(s_track_mutex, portMAX_DELAY);
        audio_player_cmd_t cmd;
        while (s_cmdq && xQueueReceive(s_cmdq, &cmd, 0) == pdTRUE)
            process_command(&cmd);
        bool playing = !storage_suspended() && audio_player_state().playing;
        if (playing) play_one_block();
        if (s_track_mutex) xSemaphoreGive(s_track_mutex);
        if (!playing) vTaskDelay(pdMS_TO_TICKS(20));
    }
    vTaskDelete(NULL);
}
#endif

esp_err_t audio_player_init(void)
{
    state_lock();
    audio_player_state_defaults(&s_state);
    s_state_ready = true;
    s_storage_suspended = false;
    state_unlock();
    return ESP_OK;
}

esp_err_t audio_player_start(void)
{
#ifdef ESP_PLATFORM
    ensure_state_ready();
    if (!s_track_mutex) {
        s_track_mutex = xSemaphoreCreateMutex();
        if (!s_track_mutex) return ESP_ERR_NO_MEM;
    }
    if (!s_cmdq) {
        s_cmdq = xQueueCreate(8, sizeof(audio_player_cmd_t));
        if (!s_cmdq) return ESP_ERR_NO_MEM;
    }
    if (!s_task &&
        xTaskCreate(audio_player_task, "audio_player", 4096, NULL, 4, &s_task) != pdPASS)
        return ESP_FAIL;
#endif
    return ESP_OK;
}

static esp_err_t apply_command_direct(const audio_player_cmd_t *cmd)
{
    ensure_state_ready();
    uint32_t count = 0;
#ifdef ESP_PLATFORM
    count = audio_catalog_count();
#endif
    state_lock();
    bool applied = audio_player_apply_command(&s_state, cmd, count);
    if (applied) s_state.error[0] = '\0';
    uint8_t volume = s_state.volume;
    state_unlock();
    if (!applied) return ESP_FAIL;
#ifdef ESP_PLATFORM
    if (cmd->type == AUDIO_PLAYER_CMD_SET_VOLUME && s_hw_ready)
        bsp_audio_set_volume(volume);
#endif
    return ESP_OK;
}

esp_err_t audio_player_command(const audio_player_cmd_t *cmd)
{
    if (!cmd) return ESP_ERR_INVALID_ARG;
    ensure_state_ready();
    if (storage_suspended() && audio_player_command_uses_track(cmd))
        return ESP_ERR_INVALID_STATE;
#ifdef ESP_PLATFORM
    if (!s_cmdq && !command_starts_runtime(cmd))
        return apply_command_direct(cmd);
    if (!s_cmdq && audio_catalog_count() == 0)
        return ESP_FAIL;
    if (!s_cmdq && audio_player_start() != ESP_OK)
        return ESP_FAIL;
    return xQueueSend(s_cmdq, cmd, pdMS_TO_TICKS(50)) == pdTRUE ? ESP_OK : ESP_FAIL;
#endif
    return apply_command_direct(cmd);
}

audio_player_state_t audio_player_state(void)
{
    ensure_state_ready();
    state_lock();
    audio_player_state_t state = s_state;
    state_unlock();
    return state;
}

void audio_player_shutdown_for_storage(bool *was_playing)
{
    ensure_state_ready();
    state_lock();
    if (was_playing) *was_playing = s_state.playing;
    s_state.playing = false;
    s_storage_suspended = true;
    state_unlock();
#ifdef ESP_PLATFORM
    if (s_track_mutex) xSemaphoreTake(s_track_mutex, portMAX_DELAY);
    close_track();
    release_audio_hw();
    if (s_track_mutex) xSemaphoreGive(s_track_mutex);
#endif
}

void audio_player_resume_after_storage(bool was_playing)
{
    ensure_state_ready();
    state_lock();
    s_storage_suspended = false;
    if (was_playing) s_state.playing = true;
    if (was_playing) s_state.error[0] = '\0';
    state_unlock();
}
