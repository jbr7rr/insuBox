#include "virtual_buzzer_sdl_bottom.h"

#include "nsi_tracing.h"
#include <SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define VIRTUAL_BUZZER_SAMPLE_RATE 44100
#define VIRTUAL_BUZZER_MAX_NOTES 8U
#define VIRTUAL_BUZZER_PEAK_AMPLITUDE 4000.0f
#define VIRTUAL_BUZZER_MIN_FREQ_HZ 20
#define VIRTUAL_BUZZER_MAX_FREQ_HZ 20000

struct virtual_buzzer_note
{
    int frequency_hz;
    uint32_t samples_remaining;
};

struct virtual_buzzer_state
{
    SDL_AudioDeviceID device_id;
    bool initialized;
    bool audio_available;
    struct virtual_buzzer_note notes[VIRTUAL_BUZZER_MAX_NOTES];
    size_t note_count;
    size_t note_index;
    float volume;
    double phase;
};

static struct virtual_buzzer_state s_buzzer = {0};

static void virtual_buzzer_audio_callback(void *userdata, Uint8 *stream, int len)
{
    struct virtual_buzzer_state *st = (struct virtual_buzzer_state *)userdata;
    int16_t *samples = (int16_t *)stream;
    const size_t sample_count = (len > 0) ? ((size_t)len / sizeof(int16_t)) : 0U;

    for (size_t i = 0U; i < sample_count; ++i)
    {
        if (st->note_index >= st->note_count)
        {
            samples[i] = 0;
            continue;
        }

        struct virtual_buzzer_note *note = &st->notes[st->note_index];
        if (note->samples_remaining == 0U)
        {
            st->note_index++;
            st->phase = 0.0;
            samples[i] = 0;
            continue;
        }

        int16_t sample = 0;
        if (note->frequency_hz > VIRTUAL_BUZZER_MIN_FREQ_HZ && note->frequency_hz < VIRTUAL_BUZZER_MAX_FREQ_HZ)
        {
            const int16_t amp = (int16_t)(VIRTUAL_BUZZER_PEAK_AMPLITUDE * st->volume);
            sample = (st->phase < 0.5) ? amp : (int16_t)(-amp);
            st->phase += (double)note->frequency_hz / (double)VIRTUAL_BUZZER_SAMPLE_RATE;
            if (st->phase >= 1.0)
            {
                st->phase -= 1.0;
            }
        }
        samples[i] = sample;
        note->samples_remaining--;
    }
}

static bool virtual_buzzer_ensure_init(void)
{
    if (s_buzzer.initialized)
    {
        return s_buzzer.audio_available;
    }
    s_buzzer.initialized = true;

    if ((SDL_WasInit(SDL_INIT_AUDIO) == 0U) && (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0))
    {
        nsi_print_warning("Virtual buzzer SDL audio init failed (running silent): %s\n", SDL_GetError());
        s_buzzer.audio_available = false;
        return false;
    }

    SDL_AudioSpec want;
    SDL_zero(want);
    want.freq = VIRTUAL_BUZZER_SAMPLE_RATE;
    want.format = AUDIO_S16SYS;
    want.channels = 1;
    want.samples = 512;
    want.callback = virtual_buzzer_audio_callback;
    want.userdata = &s_buzzer;

    s_buzzer.device_id = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
    if (s_buzzer.device_id == 0U)
    {
        nsi_print_warning("Virtual buzzer SDL audio device unavailable (running silent): %s\n", SDL_GetError());
        s_buzzer.audio_available = false;
        return false;
    }

    SDL_PauseAudioDevice(s_buzzer.device_id, 0);
    s_buzzer.audio_available = true;
    return true;
}

void virtual_buzzer_sdl_play_notes(const int *frequencies, const int *durations_ms, size_t count, float volume)
{
    if (frequencies == NULL || durations_ms == NULL || count == 0U)
    {
        return;
    }
    if (!virtual_buzzer_ensure_init())
    {
        return;
    }

    const size_t clamped_count = (count > VIRTUAL_BUZZER_MAX_NOTES) ? VIRTUAL_BUZZER_MAX_NOTES : count;
    const float clamped_vol = (volume < 0.0f) ? 0.0f : ((volume > 1.0f) ? 1.0f : volume);

    SDL_LockAudioDevice(s_buzzer.device_id);
    s_buzzer.note_count = clamped_count;
    s_buzzer.note_index = 0U;
    s_buzzer.volume = clamped_vol;
    s_buzzer.phase = 0.0;
    for (size_t i = 0U; i < clamped_count; ++i)
    {
        const int dur_ms = (durations_ms[i] > 0) ? durations_ms[i] : 0;
        s_buzzer.notes[i].frequency_hz = frequencies[i];
        s_buzzer.notes[i].samples_remaining = (uint32_t)(((uint64_t)dur_ms * VIRTUAL_BUZZER_SAMPLE_RATE) / 1000ULL);
    }
    SDL_UnlockAudioDevice(s_buzzer.device_id);
}

void virtual_buzzer_sdl_stop(void)
{
    if (!s_buzzer.audio_available || s_buzzer.device_id == 0U)
    {
        return;
    }

    SDL_LockAudioDevice(s_buzzer.device_id);
    s_buzzer.note_count = 0U;
    s_buzzer.note_index = 0U;
    s_buzzer.phase = 0.0;
    SDL_UnlockAudioDevice(s_buzzer.device_id);
}
