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

int main(int argc, char **argv) {
    assert(argc == 2);
    switch (atoi(argv[1])) {
    case 0: body_shape(); break;
    case 1: round_trip(); break;
    case 2: edge_cases(); break;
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


if __name__ == '__main__':
    unittest.main()
