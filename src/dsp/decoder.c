/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "decoder.h"

#include <stdlib.h>
#include <string.h>

#include "kar_audio.h"
#include "kar_mp3.h"
#include "midikar.h"
#include "midisynth.h"

typedef struct { mk_song *m; ms_synth *s; } midi_h;

int kar_dec_sniff(const uint8_t *b, size_t len)
{
    if (len >= 4 && memcmp(b, "OggS", 4) == 0) return KAR_DEC_OGG;
    if (len >= 12 && memcmp(b, "RIFF", 4) == 0 && memcmp(b + 8, "WAVE", 4) == 0) return KAR_DEC_WAV;
    if (len >= 4 && memcmp(b, "fLaC", 4) == 0) return KAR_DEC_FLAC;
    if (mk_is_midi(b, len)) return KAR_DEC_MIDI;
    return KAR_DEC_MP3;
}

int kar_dec_open(kar_dec *d, const uint8_t *buf, size_t len)
{
    memset(d, 0, sizeof(*d));
    d->kind = kar_dec_sniff(buf, len);
    switch (d->kind) {
    case KAR_DEC_MP3: {
        drmp3 *m = calloc(1, sizeof(*m));
        if (!m) return 0;
        if (!drmp3_init_memory(m, buf, len, NULL)) { free(m); return 0; }
        d->h = m;
        d->channels = (int)m->channels;
        d->rate = (int)m->sampleRate;
        d->frames = drmp3_get_pcm_frame_count(m);
        break;
    }
    case KAR_DEC_OGG: {
        int err = 0;
        stb_vorbis *v = stb_vorbis_open_memory(buf, (int)(len > 0x7fffffffu ? 0x7fffffffu : len), &err, NULL);
        if (!v) return 0;
        const stb_vorbis_info vi = stb_vorbis_get_info(v);
        d->h = v;
        d->channels = vi.channels > 2 ? 2 : vi.channels;        /* stb mixes surround down when asked for 2 */
        d->rate = (int)vi.sample_rate;
        d->frames = stb_vorbis_stream_length_in_samples(v);
        break;
    }
    case KAR_DEC_WAV: {
        drwav *w = calloc(1, sizeof(*w));
        if (!w) return 0;
        if (!drwav_init_memory(w, buf, len, NULL)) { free(w); return 0; }
        d->h = w;
        d->channels = (int)w->channels;
        d->rate = (int)w->sampleRate;
        d->frames = w->totalPCMFrameCount;
        break;
    }
    case KAR_DEC_MIDI: {
        midi_h *h = calloc(1, sizeof(*h));
        if (!h) return 0;
        h->m = mk_parse(buf, len, NULL, 0);
        h->s = h->m ? ms_open(44100) : NULL;
        if (!h->s) { mk_free(h->m); free(h); return 0; }
        ms_start(h->s, h->m);
        d->h = h;
        d->channels = 2;
        d->rate = 44100;
        d->frames = (uint64_t)h->m->dur_ms * 44100u / 1000u;
        break;
    }
    default: {
        drflac *f = drflac_open_memory(buf, len, NULL);
        if (!f) return 0;
        d->h = f;
        d->channels = (int)f->channels;
        d->rate = (int)f->sampleRate;
        d->frames = f->totalPCMFrameCount;
        break;
    }
    }
    if (d->channels < 1 || d->channels > 2 || d->rate < 8000 || d->rate > 96000) {
        kar_dec_close(d);
        return 0;
    }
    return 1;
}

int kar_dec_melody(kar_dec *d, uint16_t channels)
{
    if (d->kind != KAR_DEC_MIDI || !d->h) return 0;
    midi_h *h = d->h;
    if (!ms_split(h->s, channels)) return 0;
    ms_start(h->s, h->m);                                       /* nothing has played yet: start again with it apart */
    return 1;
}

uint64_t kar_dec_read_mel(kar_dec *d, uint64_t n, int16_t *out, int16_t *mel)
{
    if (d->kind != KAR_DEC_MIDI || !d->h || n > 0x3fffffffu) return kar_dec_read(d, n, out);
    midi_h *h = d->h;
    return (uint64_t)ms_render_mel(h->s, out, mel, (int)n);
}

uint64_t kar_dec_read(kar_dec *d, uint64_t n, int16_t *out)
{
    if (!d->h) return 0;
    switch (d->kind) {
    case KAR_DEC_MP3:  return drmp3_read_pcm_frames_s16((drmp3 *)d->h, n, out);
    case KAR_DEC_OGG: {
        /* stb counts samples per channel and wants the total room in shorts */
        if (n > 0x3fffffffu) n = 0x3fffffffu;
        const int got = stb_vorbis_get_samples_short_interleaved((stb_vorbis *)d->h, d->channels, out,
                                                                 (int)n * d->channels);
        return got > 0 ? (uint64_t)got : 0;
    }
    case KAR_DEC_WAV:  return drwav_read_pcm_frames_s16((drwav *)d->h, n, out);
    case KAR_DEC_MIDI: {
        midi_h *h = d->h;
        return n > 0x3fffffffu ? 0 : (uint64_t)ms_render(h->s, out, (int)n);
    }
    default:           return drflac_read_pcm_frames_s16((drflac *)d->h, n, out);
    }
}

void kar_dec_close(kar_dec *d)
{
    if (d->h) {
        switch (d->kind) {
        case KAR_DEC_MP3:  drmp3_uninit((drmp3 *)d->h); free(d->h); break;
        case KAR_DEC_OGG:  stb_vorbis_close((stb_vorbis *)d->h); break;
        case KAR_DEC_WAV:  drwav_uninit((drwav *)d->h); free(d->h); break;
        case KAR_DEC_MIDI: { midi_h *h = d->h; ms_free(h->s); mk_free(h->m); free(h); break; }
        default:           drflac_close((drflac *)d->h); break;
        }
    }
    memset(d, 0, sizeof(*d));
}
