#ifndef VIRTUAL_BUZZER_SDL_BOTTOM_H
#define VIRTUAL_BUZZER_SDL_BOTTOM_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Play a sequence of piezo-style square-wave notes through host SDL2 audio.
 *
 * @param frequencies Array of note frequencies in Hz (0 for rest).
 * @param durations_ms Array of note durations in milliseconds.
 * @param count Number of notes in @p frequencies and @p durations_ms.
 * @param volume Relative volume scalar in [0.0, 1.0].
 */
void virtual_buzzer_sdl_play_notes(const int *frequencies, const int *durations_ms, size_t count, float volume);

/**
 * @brief Immediately silence any active virtual buzzer playback on host SDL2 audio.
 */
void virtual_buzzer_sdl_stop(void);

#ifdef __cplusplus
}
#endif

#endif // VIRTUAL_BUZZER_SDL_BOTTOM_H
