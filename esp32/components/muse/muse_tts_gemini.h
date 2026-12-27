/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * Gemini TTS helpers for muse_chat_session.cpp: the request shape for
 * Google's generativelanguage.googleapis.com :generateContent endpoint and
 * a streaming extractor for its response.
 *
 * The endpoint does not speak the OpenAI /v1/audio/speech shape the StepFun
 * path uses: the API key goes in an "x-goog-api-key" header (a Bearer key is
 * read as an OAuth token and rejected with HTTP 401), the text and voice go
 * in a contents/generationConfig body, and the audio comes back as base64
 * PCM16 inside a JSON document:
 *
 *   {"candidates":[{"content":{"parts":[{"inlineData":{
 *       "mimeType":"audio/L16;codec=pcm;rate=24000","data":"<base64>"}}]}}]}
 *
 * Google also wraps the audio as a WAV file (mimeType "audio/wav", no
 * rate=; the payload is RIFF/fmt/data chunks around the same 24 kHz PCM).
 * The WAV skip below strips that wrapper from the decoded stream, and the
 * tail clean repairs the end of the speech: measured live responses carry
 * ~170 ms of full-scale digital garbage after the speech has decayed to
 * near-silence, which the gadget would otherwise play as a burst of
 * static at the end of every reply.
 *
 * That document runs to megabytes for a long reply, most of it the base64
 * string, so the extractor below is a byte-at-a-time state machine: it finds
 * the "data" field in the stream and base64-decodes it as it passes, handing
 * PCM bytes to a callback. Nothing but a few bytes of state is kept, and the
 * whole JSON is never buffered or parsed. It also notes the "rate=" in the
 * mimeType while searching, so the caller can resample from the real rate.
 *
 * Pure C (plus cJSON for the body builder) so the host tests can include it.
 */

#ifndef MUSE_TTS_GEMINI_H
#define MUSE_TTS_GEMINI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The generateContent request body for one reply text and a prebuilt voice
 * name. The model is already in the configured URL's path, so it is not
 * repeated here. Caller owns the result and frees it with free(). NULL on
 * allocation failure. */
static inline char *muse_gemini_tts_body(const char *text, const char *voice)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *contents = cJSON_CreateArray();
    cJSON *content = cJSON_CreateObject();
    cJSON *parts = cJSON_CreateArray();
    cJSON *part = cJSON_CreateObject();
    cJSON *gen = cJSON_CreateObject();
    cJSON *modalities = cJSON_CreateArray();
    cJSON *audio = cJSON_CreateString("AUDIO");
    cJSON *speech = cJSON_CreateObject();
    cJSON *voice_cfg = cJSON_CreateObject();
    cJSON *prebuilt = cJSON_CreateObject();
    if (!root || !contents || !content || !parts || !part || !gen || !modalities || !audio ||
        !speech || !voice_cfg || !prebuilt) {
        cJSON_Delete(root);
        cJSON_Delete(contents);
        cJSON_Delete(content);
        cJSON_Delete(parts);
        cJSON_Delete(part);
        cJSON_Delete(gen);
        cJSON_Delete(modalities);
        cJSON_Delete(audio);
        cJSON_Delete(speech);
        cJSON_Delete(voice_cfg);
        cJSON_Delete(prebuilt);
        return NULL;
    }
    cJSON_AddStringToObject(part, "text", text);
    cJSON_AddItemToArray(parts, part);
    cJSON_AddItemToObject(content, "parts", parts);
    cJSON_AddItemToArray(contents, content);
    cJSON_AddItemToObject(root, "contents", contents);
    cJSON_AddStringToObject(prebuilt, "voiceName", voice);
    cJSON_AddItemToObject(voice_cfg, "prebuiltVoiceConfig", prebuilt);
    cJSON_AddItemToObject(speech, "voiceConfig", voice_cfg);
    cJSON_AddItemToArray(modalities, audio);
    cJSON_AddItemToObject(gen, "responseModalities", modalities);
    cJSON_AddItemToObject(gen, "speechConfig", speech);
    cJSON_AddItemToObject(root, "generationConfig", gen);
    /* The adds above can only fail on OOM, which the up-front allocation
     * check does not cover (each add allocates for keys and strings). If
     * one did, the body would go out missing its text or its voice and
     * fail at the server with a misleading error; verify the two fields
     * the request cannot do without and fail the build instead. */
    const cJSON *contents_arr = cJSON_GetObjectItemCaseSensitive(root, "contents");
    const cJSON *content0 = cJSON_GetArrayItem(contents_arr, 0);
    const cJSON *parts_arr = cJSON_GetObjectItemCaseSensitive(content0, "parts");
    const cJSON *part0 = cJSON_GetArrayItem(parts_arr, 0);
    const cJSON *speech_cfg = cJSON_GetObjectItemCaseSensitive(gen, "speechConfig");
    const cJSON *voice_cfg2 = cJSON_GetObjectItemCaseSensitive(speech_cfg, "voiceConfig");
    const cJSON *prebuilt2 =
        cJSON_GetObjectItemCaseSensitive(voice_cfg2, "prebuiltVoiceConfig");
    if (!cJSON_IsString(cJSON_GetObjectItemCaseSensitive(part0, "text")) ||
        !cJSON_IsString(cJSON_GetObjectItemCaseSensitive(prebuilt2, "voiceName"))) {
        cJSON_Delete(root);
        return NULL;
    }
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

/* Decoded PCM bytes from the extractor, in stream order. */
typedef void (*muse_gemini_pcm_fn)(void *ctx, const uint8_t *bytes, size_t len);

enum muse_gemini_rx_state {
    MUSE_GEMINI_RX_SEARCH = 0,   /* looking for the "data" key (and rate=) */
    MUSE_GEMINI_RX_SKIP,         /* key seen: skipping to its opening quote */
    MUSE_GEMINI_RX_DATA,         /* inside the base64 string */
    MUSE_GEMINI_RX_DONE,         /* data ended (or the stream misbehaved) */
};

typedef struct {
    uint8_t state;
    uint8_t key_match;      /* progress matching the 6 chars of "\"data\"" */
    uint8_t rate_match;     /* progress matching "rate=" while searching */
    bool rate_digits;       /* collecting the digits after "rate=" */
    int rate;               /* sample rate from the mimeType, 0 until seen */
    int rate_value;         /* digits collected so far */
    uint32_t b64_acc;       /* base64 bits not yet emitted as a byte */
    int b64_bits;
    uint8_t out[256];       /* decoded bytes waiting for the callback */
    size_t out_len;
    size_t pcm_bytes;       /* total PCM bytes handed to the callback */
    bool found;             /* the data field was located */
    bool done;              /* the data field has ended */
} muse_gemini_rx_t;

static inline void muse_gemini_rx_init(muse_gemini_rx_t *rx)
{
    memset(rx, 0, sizeof(*rx));
    rx->state = MUSE_GEMINI_RX_SEARCH;
}

static inline void muse_gemini_rx_flush(muse_gemini_rx_t *rx, muse_gemini_pcm_fn cb, void *ctx)
{
    if (rx->out_len) {
        cb(ctx, rx->out, rx->out_len);
        rx->pcm_bytes += rx->out_len;
        rx->out_len = 0;
    }
}

static inline void muse_gemini_rx_byte(muse_gemini_rx_t *rx, uint8_t c, muse_gemini_pcm_fn cb,
                                       void *ctx)
{
    static const char key[] = "\"data\"";
    static const char rate_key[] = "rate=";
    switch (rx->state) {
    case MUSE_GEMINI_RX_SEARCH:
        if (c == (uint8_t)key[rx->key_match]) {
            if (++rx->key_match == sizeof(key) - 1) {
                rx->state = MUSE_GEMINI_RX_SKIP;
                rx->key_match = 0;
            }
        } else {
            rx->key_match = c == '"' ? 1 : 0;
        }
        if (rx->rate_digits) {
            if (c >= '0' && c <= '9') {
                if (rx->rate_value < 100000) {
                    rx->rate_value = rx->rate_value * 10 + (c - '0');
                }
            } else {
                if (rx->rate_value >= 8000 && rx->rate_value <= 48000) {
                    rx->rate = rx->rate_value;
                }
                rx->rate_digits = false;
                rx->rate_value = 0;
                rx->rate_match = 0;
            }
        } else if (c == (uint8_t)rate_key[rx->rate_match]) {
            if (++rx->rate_match == sizeof(rate_key) - 1) {
                rx->rate_digits = true;
                rx->rate_value = 0;
                rx->rate_match = 0;
            }
        } else {
            rx->rate_match = c == 'r' ? 1 : 0;
        }
        break;
    case MUSE_GEMINI_RX_SKIP:
        if (c == '"') {
            rx->state = MUSE_GEMINI_RX_DATA;
            rx->found = true;
        } else if (c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != ':') {
            rx->state = MUSE_GEMINI_RX_SEARCH;   /* a "data" that was not a key */
            rx->key_match = 0;
        }
        break;
    case MUSE_GEMINI_RX_DATA: {
        int v;
        if (c >= 'A' && c <= 'Z') {
            v = c - 'A';
        } else if (c >= 'a' && c <= 'z') {
            v = c - 'a' + 26;
        } else if (c >= '0' && c <= '9') {
            v = c - '0' + 52;
        } else if (c == '+') {
            v = 62;
        } else if (c == '/') {
            v = 63;
        } else if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            break;   /* tolerate whitespace */
        } else {
            /* '"' ends the string; '=' is its padding. Anything else means
             * the stream is not what the extractor expects: stop either way. */
            rx->state = MUSE_GEMINI_RX_DONE;
            rx->done = true;
            muse_gemini_rx_flush(rx, cb, ctx);
            break;
        }
        rx->b64_acc = (rx->b64_acc << 6) | (uint32_t)v;
        rx->b64_bits += 6;
        if (rx->b64_bits >= 8) {
            rx->b64_bits -= 8;
            rx->out[rx->out_len++] = (uint8_t)(rx->b64_acc >> rx->b64_bits);
            if (rx->out_len == sizeof(rx->out)) {
                muse_gemini_rx_flush(rx, cb, ctx);
            }
        }
        break;
    }
    default:
        break;
    }
}

/* Feed one chunk of the response body. Stops mattering once rx->done. */
static inline void muse_gemini_rx_feed(muse_gemini_rx_t *rx, const uint8_t *chunk, size_t len,
                                       muse_gemini_pcm_fn cb, void *ctx)
{
    for (size_t i = 0; i < len && !rx->done; i++) {
        muse_gemini_rx_byte(rx, chunk[i], cb, ctx);
    }
    muse_gemini_rx_flush(rx, cb, ctx);
}

/* ---- WAV wrapper skip ----
 *
 * A byte-at-a-time filter that sits between the extractor and the caller's
 * PCM sink. It probes the first 12 decoded bytes: if they are a RIFF/WAVE
 * header it parses the chunk directory (id + little-endian size, payloads
 * padded to even sizes) and drops everything through the data chunk's
 * header, so only the data chunk's PCM reaches the sink. If the stream is
 * not WAV it is passed through byte for byte, exactly as decoded. Only the
 * probe and one field of state are kept; the payload is never buffered.
 */

enum muse_gemini_wav_state {
    MUSE_GEMINI_WAV_PROBE = 0,   /* collecting the 12-byte RIFF/WAVE probe */
    MUSE_GEMINI_WAV_ID,          /* collecting a chunk id */
    MUSE_GEMINI_WAV_SIZE,        /* collecting a chunk size */
    MUSE_GEMINI_WAV_SKIP,        /* dropping a chunk's payload */
    MUSE_GEMINI_WAV_DATA,        /* passing the data chunk's PCM through */
    MUSE_GEMINI_WAV_PASS,        /* not WAV: passing everything through */
    MUSE_GEMINI_WAV_DROP,        /* data chunk done: dropping any trailer */
};

typedef struct {
    uint8_t state;
    uint8_t head[12];      /* the RIFF/WAVE probe bytes */
    size_t head_len;
    uint8_t field[4];      /* the chunk id being collected */
    size_t field_len;
    uint32_t chunk_size;   /* the chunk size being assembled */
    uint32_t left;         /* payload bytes left to skip, or data bytes left */
    uint8_t out[256];      /* PCM bytes waiting for the callback */
    size_t out_len;
    size_t in_bytes;       /* decoded bytes fed in */
    size_t out_bytes;      /* PCM bytes handed to the callback */
} muse_gemini_wav_t;

static inline void muse_gemini_wav_init(muse_gemini_wav_t *w)
{
    memset(w, 0, sizeof(*w));
    w->state = MUSE_GEMINI_WAV_PROBE;
}

static inline void muse_gemini_wav_flush(muse_gemini_wav_t *w, muse_gemini_pcm_fn cb, void *ctx)
{
    if (w->out_len) {
        cb(ctx, w->out, w->out_len);
        w->out_bytes += w->out_len;
        w->out_len = 0;
    }
}

static inline void muse_gemini_wav_emit(muse_gemini_wav_t *w, uint8_t c, muse_gemini_pcm_fn cb,
                                        void *ctx)
{
    w->out[w->out_len++] = c;
    if (w->out_len == sizeof(w->out)) {
        muse_gemini_wav_flush(w, cb, ctx);
    }
}

static inline void muse_gemini_wav_byte(muse_gemini_wav_t *w, uint8_t c, muse_gemini_pcm_fn cb,
                                        void *ctx)
{
    switch (w->state) {
    case MUSE_GEMINI_WAV_PROBE:
        w->head[w->head_len++] = c;
        if (w->head_len < sizeof(w->head)) {
            break;
        }
        if (!memcmp(w->head, "RIFF", 4) && !memcmp(w->head + 8, "WAVE", 4)) {
            w->state = MUSE_GEMINI_WAV_ID;
            w->field_len = 0;
        } else {
            for (size_t i = 0; i < w->head_len; i++) {
                muse_gemini_wav_emit(w, w->head[i], cb, ctx);
            }
            w->state = MUSE_GEMINI_WAV_PASS;
        }
        break;
    case MUSE_GEMINI_WAV_ID:
        w->field[w->field_len++] = c;
        if (w->field_len == sizeof(w->field)) {
            w->state = MUSE_GEMINI_WAV_SIZE;
            w->field_len = 0;
            w->chunk_size = 0;
        }
        break;
    case MUSE_GEMINI_WAV_SIZE:
        w->chunk_size |= (uint32_t)c << (8 * w->field_len);
        if (++w->field_len == sizeof(w->field)) {
            w->field_len = 0;
            if (!memcmp(w->field, "data", 4)) {
                w->left = w->chunk_size;
                w->state = w->left ? MUSE_GEMINI_WAV_DATA : MUSE_GEMINI_WAV_DROP;
            } else {
                /* Chunk payloads are padded to an even size. A chunk_size
                 * of 0xFFFFFFFF would wrap the +1 pad to 0 and desync the
                 * parse; saturate instead (such a chunk is not real WAV,
                 * and the stream simply ends inside it). */
                w->left = w->chunk_size == 0xFFFFFFFFu
                              ? 0xFFFFFFFFu
                              : w->chunk_size + (w->chunk_size & 1);
                w->state = w->left ? MUSE_GEMINI_WAV_SKIP : MUSE_GEMINI_WAV_ID;
            }
        }
        break;
    case MUSE_GEMINI_WAV_SKIP:
        if (!--w->left) {
            w->state = MUSE_GEMINI_WAV_ID;
        }
        break;
    case MUSE_GEMINI_WAV_DATA:
        muse_gemini_wav_emit(w, c, cb, ctx);
        if (!--w->left) {
            w->state = MUSE_GEMINI_WAV_DROP;
        }
        break;
    case MUSE_GEMINI_WAV_PASS:
        muse_gemini_wav_emit(w, c, cb, ctx);
        break;
    default:   /* MUSE_GEMINI_WAV_DROP */
        break;
    }
}

/* Feed one chunk of decoded bytes. */
static inline void muse_gemini_wav_feed(muse_gemini_wav_t *w, const uint8_t *chunk, size_t len,
                                        muse_gemini_pcm_fn cb, void *ctx)
{
    for (size_t i = 0; i < len; i++) {
        w->in_bytes++;
        muse_gemini_wav_byte(w, chunk[i], cb, ctx);
    }
    muse_gemini_wav_flush(w, cb, ctx);
}

/* The decoded stream has ended. A probe that never filled means a stream
 * shorter than a WAV header: hand its bytes on untouched, as decoded. */
static inline void muse_gemini_wav_finish(muse_gemini_wav_t *w, muse_gemini_pcm_fn cb, void *ctx)
{
    if (w->state == MUSE_GEMINI_WAV_PROBE) {
        for (size_t i = 0; i < w->head_len; i++) {
            muse_gemini_wav_emit(w, w->head[i], cb, ctx);
        }
        w->head_len = 0;
        w->state = MUSE_GEMINI_WAV_PASS;
    }
    muse_gemini_wav_flush(w, cb, ctx);
}

/* ---- Tail clean ----
 *
 * Google's speech payload does not end cleanly: on live responses the
 * speech decays to near-silence about 210 ms before the end, and the last
 * ~170 ms is full-scale digital garbage (clipped peaks, a strong DC bias,
 * one short run of zeros inside it). Played as-is it is a burst of static
 * after every reply. Applied to the completed resampled buffer:
 *
 *   - scan the final 600 ms for the last near-silence run (at least 40 ms
 *     where every |sample| stays below 800; the garbage's own zero run is
 *     ~30 ms, under the bar) that ends inside the buffer with more than
 *     20 ms of audio after it (a run still open at the end has nothing
 *     after it and never qualifies; if the last ended run has too
 *     little after it, the run before it is judged instead);
 *     if one exists AND the audio after it looks like the measured
 *     garbage (sustained clipping at the rails, or a strong DC bias —
 *     a natural pause before a reply's last words has neither, and
 *     must never be cut), truncate at the run's start + 30 ms and fade the new end
 *     out over 15 ms;
 *   - otherwise fade the last 25 ms to zero, which only guards against an
 *     abrupt-cut click and removes nothing.
 *
 * Returns the sample count to keep; *trimmed_ms (if given) receives how
 * much was cut, 0 when only the fade was applied.
 */

#define MUSE_GEMINI_TAIL_WINDOW_MS 600
#define MUSE_GEMINI_TAIL_SILENCE_MS 40
#define MUSE_GEMINI_TAIL_KEEP_MS 30
#define MUSE_GEMINI_TAIL_AFTER_MS 20
#define MUSE_GEMINI_TAIL_TRIM_FADE_MS 15
#define MUSE_GEMINI_TAIL_FADE_MS 25
#define MUSE_GEMINI_TAIL_THRESHOLD 800
#define MUSE_GEMINI_TAIL_CLIP_LEVEL 32000    /* |sample| at/above this counts as clipped */
#define MUSE_GEMINI_TAIL_GARBAGE_DC 4000      /* |mean| past this: DC-biased garbage */

static inline void muse_gemini_fade_out(int16_t *pcm, size_t samples, size_t fade)
{
    if (!samples) {
        return;
    }
    if (fade > samples) {
        fade = samples;
    }
    if (fade < 2) {
        pcm[samples - 1] = 0;
        return;
    }
    for (size_t i = 0; i < fade; i++) {
        size_t idx = samples - fade + i;
        pcm[idx] = (int16_t)(pcm[idx] * (int32_t)(fade - 1 - i) / (int32_t)(fade - 1));
    }
}

static inline size_t muse_gemini_tail_clean(int16_t *pcm, size_t samples, int rate,
                                            int *trimmed_ms)
{
    if (trimmed_ms) {
        *trimmed_ms = 0;
    }
    if (!pcm || !samples || rate <= 0) {
        return samples;
    }
    size_t window = (size_t)rate * MUSE_GEMINI_TAIL_WINDOW_MS / 1000;
    if (window > samples) {
        window = samples;
    }
    size_t min_run = (size_t)rate * MUSE_GEMINI_TAIL_SILENCE_MS / 1000;
    size_t after = (size_t)rate * MUSE_GEMINI_TAIL_AFTER_MS / 1000;
    size_t start = samples - window;
    bool in_run = false;
    size_t run_start = 0;
    /* The last two runs that ENDED inside the buffer (a loud sample
     * followed them). A run still open at the end of the buffer is not
     * recorded: nothing follows it, so it can never qualify, and
     * recording it would displace the pre-garbage gap whenever silence
     * trails the burst. If the last ended run has too little audio
     * after it to judge, the decision falls back to the one before. */
    bool have_run = false;
    size_t last_run = 0, last_end = 0;
    bool have_prev = false;
    size_t prev_run = 0, prev_end = 0;
    for (size_t i = start; i < samples; i++) {
        bool quiet = pcm[i] < MUSE_GEMINI_TAIL_THRESHOLD && pcm[i] > -MUSE_GEMINI_TAIL_THRESHOLD;
        if (quiet) {
            if (!in_run) {
                in_run = true;
                run_start = i;
            }
        } else {
            if (in_run && i - run_start >= min_run) {
                prev_run = last_run;
                prev_end = last_end;
                have_prev = have_run;
                last_run = run_start;
                last_end = i;
                have_run = true;
            }
            in_run = false;
        }
    }
    if (have_run) {
        size_t run_begin = last_run;
        size_t run_end = last_end;
        if (samples - run_end <= after && have_prev) {
            run_begin = prev_run;
            run_end = prev_end;
        }
        /* The segment after the silence must look like the measured
         * garbage before anything is cut: at least a quarter of its
         * samples clipped at the rails, or a strong DC bias. A natural
         * pause before a reply's last words is followed by ordinary
         * speech — even loud speech, whose near-full-scale samples
         * are isolated peaks, not a sustained clip — so the reply is
         * then only faded, never truncated. */
        bool garbage = false;
        if (samples > run_end) {
            size_t clipped = 0;
            int64_t sum = 0;
            for (size_t i = run_end; i < samples; i++) {
                int v = pcm[i];
                int a = v < 0 ? -v : v;
                if (a >= MUSE_GEMINI_TAIL_CLIP_LEVEL) {
                    clipped++;
                }
                sum += v;
            }
            int64_t mean = sum / (int64_t)(samples - run_end);
            garbage = clipped * 4 >= samples - run_end ||
                      mean >= MUSE_GEMINI_TAIL_GARBAGE_DC ||
                      mean <= -MUSE_GEMINI_TAIL_GARBAGE_DC;
        }
        if (garbage && samples - run_end > after) {
            size_t keep = run_begin + (size_t)rate * MUSE_GEMINI_TAIL_KEEP_MS / 1000;
            if (keep < samples) {
                if (trimmed_ms) {
                    *trimmed_ms = (int)((samples - keep) * 1000 / (size_t)rate);
                }
                muse_gemini_fade_out(pcm, keep, (size_t)rate * MUSE_GEMINI_TAIL_TRIM_FADE_MS / 1000);
                return keep;
            }
        }
    }
    muse_gemini_fade_out(pcm, samples, (size_t)rate * MUSE_GEMINI_TAIL_FADE_MS / 1000);
    return samples;
}

#ifdef __cplusplus
}
#endif

#endif   /* MUSE_TTS_GEMINI_H */
