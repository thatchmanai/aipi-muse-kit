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
        } else if (c != ' ' && c != '\t' && c != ':') {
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

#ifdef __cplusplus
}
#endif

#endif   /* MUSE_TTS_GEMINI_H */
