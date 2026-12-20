#ifndef RLCD_WAV_FORMAT_H
#define RLCD_WAV_FORMAT_H
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "audio_io.h"

/*
 * RIFF/WAVE header parsing shared by upload validation, the player and host
 * tests. Playable files are linear PCM (WAVE_FORMAT_PCM, or EXTENSIBLE with
 * the PCM subformat), 16-bit, mono or stereo, at 8..48 kHz. Unknown chunks
 * are skipped; the data chunk must fit inside the file and hold whole frames.
 */

typedef struct {
    uint32_t sample_rate;
    uint16_t channels;
    uint16_t bits_per_sample;
    uint32_t data_offset;   /* file offset of the first sample */
    uint32_t data_bytes;    /* whole frames only */
} wav_info_t;

typedef enum {
    WAV_OK = 0,
    WAV_NOT_RIFF,           /* not a RIFF/WAVE container, or truncated header */
    WAV_BAD_CHUNKS,         /* fmt/data missing, out of order or past the file end */
    WAV_UNSUPPORTED,        /* valid WAVE, but not a playable PCM format */
} wav_result_t;

/* Playable stream range shared by WAV and FLAC: mono/stereo, 8..48 kHz. */
bool audio_format_playable(uint32_t sample_rate, uint16_t channels);
wav_result_t wav_parse_io(const audio_io_t *io, wav_info_t *out);
#endif
