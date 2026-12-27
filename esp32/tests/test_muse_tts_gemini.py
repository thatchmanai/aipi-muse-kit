# Copyright (c) Meta Platforms, Inc. and affiliates.
# SPDX-License-Identifier: Apache-2.0
"""Exercise the Gemini TTS request builder and streaming response extractor."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
JSON = Path(os.environ.get(
    'CJSON_SOURCE_DIR', ROOT / 'managed_components/espressif__cjson/cJSON'
))


class GeminiTts(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        out = Path(cls.tmp.name)
        code = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "cJSON.h"
#include "muse_tts_gemini.h"

static void body_shape() {
    char *json = muse_gemini_tts_body("Hello \"world\"\nline two", "Kore");
    assert(json);
    cJSON *root = cJSON_Parse(json);
    assert(root);
    cJSON *contents = cJSON_GetObjectItem(root, "contents");
    assert(cJSON_IsArray(contents) && cJSON_GetArraySize(contents) == 1);
    cJSON *parts = cJSON_GetObjectItem(cJSON_GetArrayItem(contents, 0), "parts");
    assert(cJSON_IsArray(parts) && cJSON_GetArraySize(parts) == 1);
    cJSON *text = cJSON_GetObjectItem(cJSON_GetArrayItem(parts, 0), "text");
    assert(text && !strcmp(text->valuestring, "Hello \"world\"\nline two"));
    cJSON *gen = cJSON_GetObjectItem(root, "generationConfig");
    cJSON *modalities = cJSON_GetObjectItem(gen, "responseModalities");
    assert(cJSON_IsArray(modalities) && cJSON_GetArraySize(modalities) == 1);
    assert(!strcmp(cJSON_GetArrayItem(modalities, 0)->valuestring, "AUDIO"));
    cJSON *prebuilt = cJSON_GetObjectItem(
        cJSON_GetObjectItem(cJSON_GetObjectItem(gen, "speechConfig"), "voiceConfig"),
        "prebuiltVoiceConfig");
    assert(prebuilt && !strcmp(cJSON_GetObjectItem(prebuilt, "voiceName")->valuestring, "Kore"));
    /* No OpenAI-shape fields and no model: the model lives in the URL path. */
    assert(!cJSON_GetObjectItem(root, "model"));
    assert(!cJSON_GetObjectItem(root, "input"));
    cJSON_Delete(root);
    free(json);
}

struct sink_t {
    std::vector<uint8_t> pcm;
};

static void collect(void *ctx, const uint8_t *bytes, size_t len) {
    sink_t *s = (sink_t *)ctx;
    s->pcm.insert(s->pcm.end(), bytes, bytes + len);
}

static std::string b64(const std::vector<uint8_t> &in) {
    static const char tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < in.size(); i += 3) {
        uint32_t v = in[i] << 16;
        int n = 1;
        if (i + 1 < in.size()) { v |= in[i + 1] << 8; n = 2; }
        if (i + 2 < in.size()) { v |= in[i + 2]; n = 3; }
        out += tab[(v >> 18) & 63];
        out += tab[(v >> 12) & 63];
        out += n > 1 ? tab[(v >> 6) & 63] : '=';
        out += n > 2 ? tab[v & 63] : '=';
    }
    return out;
}

static std::string response(const std::vector<uint8_t> &pcm, bool padded_key = false) {
    std::string json = "{\"candidates\":[{\"content\":{\"parts\":[{\"inlineData\":{"
                       "\"mimeType\":\"audio/L16;codec=pcm;rate=24000\",\"data\"";
    json += padded_key ? " : \"" : ":\"";
    json += b64(pcm);
    json += "\"}}],\"role\":\"model\"},\"finishReason\":\"STOP\"}],\"usageMetadata\":{}}";
    return json;
}

static void extract(const std::string &json, size_t chunk, sink_t &sink, muse_gemini_rx_t &rx) {
    muse_gemini_rx_init(&rx);
    for (size_t i = 0; i < json.size(); i += chunk) {
        size_t n = json.size() - i < chunk ? json.size() - i : chunk;
        muse_gemini_rx_feed(&rx, (const uint8_t *)json.data() + i, n, collect, &sink);
    }
}

static void round_trip() {
    std::vector<uint8_t> pcm;
    for (int i = 0; i < 5000 * 2; i++) pcm.push_back((uint8_t)(i * 37 + 11));
    std::string json = response(pcm);
    const size_t chunks[] = {1, 7, 255, 8192, json.size()};
    for (size_t chunk : chunks) {
        sink_t sink;
        muse_gemini_rx_t rx;
        extract(json, chunk, sink, rx);
        assert(rx.found && rx.done);
        assert(rx.rate == 24000);
        assert(rx.pcm_bytes == pcm.size());
        assert(sink.pcm == pcm);
    }
    /* A padded key ("data" : "...") is still found. */
    sink_t sink;
    muse_gemini_rx_t rx;
    extract(response(pcm, true), 64, sink, rx);
    assert(rx.found && sink.pcm == pcm);
}

static void edge_cases() {
    /* No data field anywhere: not found, nothing decoded. */
    sink_t sink;
    muse_gemini_rx_t rx;
    extract("{\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"hi\"}]}}]}", 4, sink, rx);
    assert(!rx.found && sink.pcm.empty());
    /* A "data" string value that is not a key does not fool the search. */
    std::vector<uint8_t> pcm = {1, 2, 3, 4, 5};
    std::string json = "{\"kind\":\"data\",\"x\":1," + response(pcm).substr(1);
    extract(json, 3, sink, rx);
    assert(rx.found && sink.pcm == pcm);
    /* Lengths that need one and two padding characters. */
    for (size_t len : {1, 2, 4, 5, 7}) {
        std::vector<uint8_t> want(len);
        for (size_t i = 0; i < len; i++) want[i] = (uint8_t)(0xa0 + i);
        sink_t s2;
        muse_gemini_rx_t r2;
        extract(response(want), 5, s2, r2);
        assert(r2.found && r2.done && s2.pcm == want);
    }
    /* No rate in the mimeType: rate stays 0 and the caller uses its default. */
    std::string nomime = "{\"inlineData\":{\"data\":\"" + b64(pcm) + "\"}}";
    sink_t s3;
    muse_gemini_rx_t r3;
    extract(nomime, 2, s3, r3);
    assert(r3.found && r3.rate == 0 && s3.pcm == pcm);
}

/* ---- h.8: the WAV wrapper skip and the tail clean ---- */

struct wire_t {
    muse_gemini_wav_t wav;
    sink_t *sink;
};

static void wire_collect(void *ctx, const uint8_t *bytes, size_t len) {
    wire_t *w = (wire_t *)ctx;
    muse_gemini_wav_feed(&w->wav, bytes, len, collect, w->sink);
}

static void extract_wav(const std::string &json, size_t chunk, sink_t &sink,
                        muse_gemini_rx_t &rx, muse_gemini_wav_t &wav) {
    muse_gemini_rx_init(&rx);
    wire_t wire;
    muse_gemini_wav_init(&wire.wav);
    wire.sink = &sink;
    for (size_t i = 0; i < json.size(); i += chunk) {
        size_t n = json.size() - i < chunk ? json.size() - i : chunk;
        muse_gemini_rx_feed(&rx, (const uint8_t *)json.data() + i, n, wire_collect, &wire);
    }
    muse_gemini_wav_finish(&wire.wav, collect, &sink);
    wav = wire.wav;
}

static std::string response_mime(const std::vector<uint8_t> &payload, const char *mime) {
    std::string json = "{\"candidates\":[{\"content\":{\"parts\":[{\"inlineData\":{"
                       "\"mimeType\":\"";
    json += mime;
    json += "\",\"data\":\"";
    json += b64(payload);
    json += "\"}}],\"role\":\"model\"},\"finishReason\":\"STOP\"}],\"usageMetadata\":{}}";
    return json;
}

static void put_tag(std::vector<uint8_t> &v, const char *t) {
    for (int i = 0; i < 4; i++) v.push_back((uint8_t)t[i]);
}

static void put_u32le(std::vector<uint8_t> &v, uint32_t x) {
    for (int i = 0; i < 4; i++) v.push_back((uint8_t)(x >> (8 * i)));
}

static void put_u16le(std::vector<uint8_t> &v, uint16_t x) {
    v.push_back((uint8_t)x);
    v.push_back((uint8_t)(x >> 8));
}

/* A RIFF/WAVE wrapper like Google's: fmt chunk, an odd-sized LIST chunk
 * (with its pad byte), then the data chunk. */
static std::vector<uint8_t> make_wav(const std::vector<uint8_t> &pcm) {
    std::vector<uint8_t> w;
    put_tag(w, "RIFF");
    put_u32le(w, (uint32_t)(4 + (8 + 16) + (8 + 5 + 1) + (8 + pcm.size())));
    put_tag(w, "WAVE");
    put_tag(w, "fmt ");
    put_u32le(w, 16);
    put_u16le(w, 1);        /* PCM */
    put_u16le(w, 1);        /* mono */
    put_u32le(w, 24000);
    put_u32le(w, 48000);
    put_u16le(w, 2);
    put_u16le(w, 16);
    put_tag(w, "LIST");
    put_u32le(w, 5);
    for (int i = 0; i < 5; i++) w.push_back((uint8_t)'x');
    w.push_back(0);         /* pad to even */
    put_tag(w, "data");
    put_u32le(w, (uint32_t)pcm.size());
    w.insert(w.end(), pcm.begin(), pcm.end());
    return w;
}

static std::vector<uint8_t> pcm_bytes_of(const std::vector<int16_t> &samples) {
    std::vector<uint8_t> b;
    for (int16_t s : samples) {
        b.push_back((uint8_t)(s & 0xff));
        b.push_back((uint8_t)((s >> 8) & 0xff));
    }
    return b;
}

static std::vector<int16_t> samples_of(const std::vector<uint8_t> &b) {
    std::vector<int16_t> s;
    for (size_t i = 0; i + 1 < b.size(); i += 2) {
        s.push_back((int16_t)(b[i] | (b[i + 1] << 8)));
    }
    return s;
}

/* (a) A WAV-wrapped payload shaped like the live Google responses: speech,
 * 200 ms of near-silence, then a 170 ms full-scale burst with a 30 ms zero
 * run inside it. The wrapper must vanish, the speech must survive, and the
 * tail clean must cut the burst at the silence. */
static void wav_burst() {
    const int rate = 24000;
    std::vector<int16_t> samples;
    for (int i = 0; i < rate / 2; i++) {          /* 500 ms of speech */
        samples.push_back((i % 240 < 120) ? 10000 : -10000);
    }
    for (int i = 0; i < rate / 5; i++) {          /* 200 ms near-silence */
        samples.push_back(100);
    }
    for (int i = 0; i < rate * 17 / 100; i++) {   /* 170 ms burst */
        if (i >= rate * 7 / 100 && i < rate / 10) {
            samples.push_back(0);                 /* its 30 ms zero run */
        } else {
            samples.push_back((i % 4 == 0) ? -32768 : 32767);
        }
    }
    std::vector<uint8_t> pcm = pcm_bytes_of(samples);
    std::string json = response_mime(make_wav(pcm), "audio/wav");
    const size_t chunks[] = {1, 255, 4096, json.size()};
    for (size_t chunk : chunks) {
        sink_t sink;
        muse_gemini_rx_t rx;
        muse_gemini_wav_t wav;
        extract_wav(json, chunk, sink, rx, wav);
        assert(rx.found && rx.done);
        assert(rx.rate == 0);            /* audio/wav carries no rate= */
        assert(wav.out_bytes == pcm.size());
        assert(sink.pcm == pcm);         /* wrapper gone, PCM byte-exact */

        std::vector<int16_t> out = samples_of(sink.pcm);
        int trimmed_ms = -1;
        size_t kept = muse_gemini_tail_clean(out.data(), out.size(), rate, &trimmed_ms);
        /* Cut at silence start + 30 ms: removes 170 ms of silence + burst. */
        assert(kept == (size_t)(rate / 2 + rate * 30 / 1000));
        assert(trimmed_ms == 340);
        for (size_t i = 0; i < (size_t)rate / 2; i++) {
            assert(out[i] == samples[i]);            /* speech intact */
        }
        int peak = 0;
        for (size_t i = 0; i < kept; i++) {
            int v = out[i] < 0 ? -out[i] : out[i];
            if (v > peak) peak = v;
        }
        assert(peak == 10000);                       /* burst gone */
        assert(out[kept - 1] == 0);                  /* faded to zero */
    }
}

/* (b) Speech that runs loud to the very end: no silence run qualifies, so
 * the tail clean must change nothing but the final 25 ms fade. */
static void no_silence_fade() {
    const int rate = 24000;
    std::vector<int16_t> samples;
    for (int i = 0; i < rate / 2; i++) {
        samples.push_back((i % 240 < 120) ? 10000 : -10000);
    }
    std::vector<uint8_t> pcm = pcm_bytes_of(samples);
    std::string json = response(pcm);   /* the raw L16 shape */
    sink_t sink;
    muse_gemini_rx_t rx;
    muse_gemini_wav_t wav;
    extract_wav(json, 7, sink, rx, wav);
    assert(sink.pcm == pcm);

    std::vector<int16_t> out = samples_of(sink.pcm);
    int trimmed_ms = -1;
    size_t kept = muse_gemini_tail_clean(out.data(), out.size(), rate, &trimmed_ms);
    assert(kept == out.size());
    assert(trimmed_ms == 0);
    size_t fade = (size_t)rate * 25 / 1000;
    assert(out[out.size() - fade] == samples[samples.size() - fade]);   /* ramp starts at 1.0 */
    assert(out[out.size() - 1] == 0);
    int mid = (int)samples[samples.size() - fade / 2];
    int got = out[out.size() - fade / 2];
    int want = mid * (int)(fade - 1 - fade / 2) / (int)(fade - 1);
    assert(got - want >= -2 && got - want <= 2);
    for (size_t i = 0; i + fade < out.size(); i++) {
        assert(out[i] == samples[i]);              /* everything else untouched */
    }
}

/* (d) A natural pause before the reply's last words: speech, 100 ms of
 * near-silence, then 150 ms more ordinary speech (moderate peaks, no DC
 * bias). The pause matches the silence rule, but the segment after it is
 * speech, not garbage, so the tail clean must NOT truncate — only the
 * final fade applies and every word survives. */
static void pause_keeps_final_words() {
    const int rate = 24000;
    std::vector<int16_t> samples;
    for (int i = 0; i < rate / 2; i++) {          /* 500 ms of speech */
        samples.push_back((i % 240 < 120) ? 10000 : -10000);
    }
    for (int i = 0; i < rate / 10; i++) {         /* 100 ms near-silence */
        samples.push_back(100);
    }
    for (int i = 0; i < rate * 15 / 100; i++) {   /* 150 ms final words */
        samples.push_back((i % 240 < 120) ? 10000 : -10000);
    }
    std::vector<uint8_t> pcm = pcm_bytes_of(samples);
    std::string json = response(pcm);
    sink_t sink;
    muse_gemini_rx_t rx;
    muse_gemini_wav_t wav;
    extract_wav(json, 255, sink, rx, wav);
    assert(sink.pcm == pcm);

    std::vector<int16_t> out = samples_of(sink.pcm);
    int trimmed_ms = -1;
    size_t kept = muse_gemini_tail_clean(out.data(), out.size(), rate, &trimmed_ms);
    assert(kept == out.size());                  /* nothing cut */
    assert(trimmed_ms == 0);
    size_t fade = (size_t)rate * 25 / 1000;
    for (size_t i = 0; i + fade < out.size(); i++) {
        assert(out[i] == samples[i]);            /* final words intact */
    }
    assert(out[out.size() - 1] == 0);            /* faded to zero */
}

/* (e) Loud final words after a pause: speech, 100 ms of near-silence,
 * then 150 ms of loud speech (square wave at 30000) carrying isolated
 * full-scale spikes (1 sample in 100 at 32767). Isolated peaks are
 * speech, not the measured garbage — the clip fraction stays far
 * under a quarter and the mean is zero — so nothing may be cut. */
static void loud_final_words_kept() {
    const int rate = 24000;
    std::vector<int16_t> samples;
    for (int i = 0; i < rate / 2; i++) {          /* 500 ms of speech */
        samples.push_back((i % 240 < 120) ? 10000 : -10000);
    }
    for (int i = 0; i < rate / 10; i++) {         /* 100 ms near-silence */
        samples.push_back(100);
    }
    for (int i = 0; i < rate * 15 / 100; i++) {   /* 150 ms loud words */
        int16_t v = (i % 240 < 120) ? 30000 : -30000;
        if (i % 100 == 0) {
            v = 32767;                            /* isolated spike */
        }
        samples.push_back(v);
    }
    std::vector<uint8_t> pcm = pcm_bytes_of(samples);
    std::string json = response(pcm);
    sink_t sink;
    muse_gemini_rx_t rx;
    muse_gemini_wav_t wav;
    extract_wav(json, 4096, sink, rx, wav);
    assert(sink.pcm == pcm);

    std::vector<int16_t> out = samples_of(sink.pcm);
    int trimmed_ms = -1;
    size_t kept = muse_gemini_tail_clean(out.data(), out.size(), rate, &trimmed_ms);
    assert(kept == out.size());                  /* nothing cut */
    assert(trimmed_ms == 0);
    size_t fade = (size_t)rate * 25 / 1000;
    for (size_t i = 0; i + fade < out.size(); i++) {
        assert(out[i] == samples[i]);            /* loud words intact */
    }
    assert(out[out.size() - 1] == 0);            /* faded to zero */
}

/* (f) The measured burst followed by trailing silence: speech, the
 * near-silence gap, the garbage burst, then 100 ms of near-silence to
 * the end of the buffer. The trailing run is still open at the end, so
 * it must not displace the pre-burst gap — the burst is still cut. */
static void burst_then_trailing_silence_trimmed() {
    const int rate = 24000;
    std::vector<int16_t> samples;
    for (int i = 0; i < rate / 2; i++) {          /* 500 ms of speech */
        samples.push_back((i % 240 < 120) ? 10000 : -10000);
    }
    size_t gap_start = samples.size();
    for (int i = 0; i < rate / 10; i++) {         /* 100 ms near-silence */
        samples.push_back(100);
    }
    for (int i = 0; i < rate * 17 / 100; i++) {   /* 170 ms garbage burst */
        samples.push_back((i % 2) ? 32767 : -32768);
        if (i % 97 == 0) {
            samples.back() = 32767;               /* positive DC bias */
        }
    }
    for (int i = 0; i < rate / 10; i++) {         /* 100 ms trailing silence */
        samples.push_back(100);
    }
    std::vector<uint8_t> pcm = pcm_bytes_of(samples);
    std::string json = response(pcm);
    sink_t sink;
    muse_gemini_rx_t rx;
    muse_gemini_wav_t wav;
    extract_wav(json, 4096, sink, rx, wav);
    assert(sink.pcm == pcm);

    std::vector<int16_t> out = samples_of(sink.pcm);
    int trimmed_ms = -1;
    size_t kept = muse_gemini_tail_clean(out.data(), out.size(), rate, &trimmed_ms);
    size_t expect = gap_start + (size_t)rate * 30 / 1000;
    assert(kept == expect);
    assert(trimmed_ms == 340);                    /* 870 ms in, 530 ms kept */
    assert(out[kept - 1] == 0);
}

/* (c) Raw L16 streams that are not WAV must come through the WAV skip
 * byte for byte, exactly as the extractor alone delivered them before. */
static void raw_parity() {
    /* Starts "RIF" but is not "RIFF". */
    std::vector<uint8_t> pcm;
    for (int i = 0; i < 10000; i++) pcm.push_back((uint8_t)(i * 37 + 11));
    pcm[0] = 'R'; pcm[1] = 'I'; pcm[2] = 'F'; pcm[3] = 'X';
    sink_t sink;
    muse_gemini_rx_t rx;
    muse_gemini_wav_t wav;
    extract_wav(response(pcm), 13, sink, rx, wav);
    assert(sink.pcm == pcm);
    assert(wav.out_bytes == pcm.size());

    /* "RIFF" but no "WAVE": the probe must hand its bytes back. */
    pcm[3] = 'F';
    pcm[8] = 'X'; pcm[9] = 'X'; pcm[10] = 'X'; pcm[11] = 'X';
    sink_t s2;
    muse_gemini_rx_t r2;
    muse_gemini_wav_t w2;
    extract_wav(response(pcm), 13, s2, r2, w2);
    assert(s2.pcm == pcm);

    /* A stream shorter than the probe: finish() hands the bytes on. */
    std::vector<uint8_t> tiny = {9, 8, 7, 6, 5};
    sink_t s3;
    muse_gemini_rx_t r3;
    muse_gemini_wav_t w3;
    extract_wav(response(tiny), 2, s3, r3, w3);
    assert(s3.pcm == tiny);

    /* A WAV whose data chunk comes first: still stripped. */
    std::vector<uint8_t> inner;
    for (int i = 0; i < 5000; i++) inner.push_back((uint8_t)(i * 91 + 3));
    std::vector<uint8_t> w;
    put_tag(w, "RIFF");
    put_u32le(w, (uint32_t)(4 + 8 + inner.size()));
    put_tag(w, "WAVE");
    put_tag(w, "data");
    put_u32le(w, (uint32_t)inner.size());
    w.insert(w.end(), inner.begin(), inner.end());
    sink_t s4;
    muse_gemini_rx_t r4;
    muse_gemini_wav_t w4;
    extract_wav(response_mime(w, "audio/wav"), 31, s4, r4, w4);
    assert(s4.pcm == inner);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    switch (atoi(argv[1])) {
    case 0: body_shape(); break;
    case 1: round_trip(); break;
    case 2: edge_cases(); break;
    case 3: wav_burst(); break;
    case 4: no_silence_fade(); break;
    case 5: raw_parity(); break;
    case 6: pause_keeps_final_words(); break;
    case 7: loud_final_words_kept(); break;
    case 8: burst_then_trailing_silence_trimmed(); break;
    default: return 2;
    }
}
'''
        (out / 'gemini.cpp').write_text(code)
        flags = ['-Wall', '-Wextra', '-Werror', '-I', str(JSON),
                 '-I', str(ROOT / 'components/muse')]
        commands = [
            [*shlex.split(os.environ.get('CC', 'cc')), '-std=c11', *flags,
             '-c', str(JSON / 'cJSON.c'), '-o', str(out / 'cjson.o')],
            [*shlex.split(os.environ.get('CXX', 'c++')), '-std=gnu++17', *flags,
             str(out / 'gemini.cpp'), str(out / 'cjson.o'), '-o', str(out / 'gemini')],
        ]
        for command in commands:
            result = subprocess.run(command, capture_output=True, text=True)
            if result.returncode:
                raise AssertionError(result.stdout + result.stderr)
        cls.binary = out / 'gemini'

    def run_case(self, case):
        result = subprocess.run([str(self.binary), str(case)], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_body_shape(self):
        self.run_case(0)

    def test_round_trip(self):
        self.run_case(1)

    def test_edge_cases(self):
        self.run_case(2)

    def test_wav_burst(self):
        self.run_case(3)

    def test_no_silence_fade(self):
        self.run_case(4)

    def test_raw_parity(self):
        self.run_case(5)

    def test_pause_keeps_final_words(self):
        self.run_case(6)

    def test_loud_final_words_kept(self):
        self.run_case(7)

    def test_burst_then_trailing_silence_trimmed(self):
        self.run_case(8)


if __name__ == '__main__':
    unittest.main()
