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

// Self-update against our own firmware manifest (Henry custom build,
// ported from the ESP32-C5 gadget's patch 0010).
//
// A custom build has no way to learn that a newer custom build exists:
// the SDK's Wi-Fi OTA only runs when something hands it a URL (a remote
// device.ota command). This module is that something. Once Wi-Fi is up
// it fetches the manifest we publish, reads its "version" and the app
// part's path, and compares the version against
// CONFIG_MUSE_SELF_UPDATE_BASE_VERSION — the version of THIS custom
// build line, deliberately NOT the running image's own git-describe
// string. Equal: log and sleep a day. Different: build the app image
// URL (manifest URL's directory + part path) and hand it to
// ota_start(), this tree's OTA entry point, which downloads with
// esp_https_ota into the idle A/B slot, verifies SHA-256 + signature,
// and reboots; the existing ota_verify health check in app.c marks the
// new image valid or the bootloader rolls back.
//
// Differences from the C5 port, forced by this tree:
//  * This tree has no restart-first OTA path (no
//    app_start_remote_ota(), no CONFIG_HOMEHUB_OTA_BOOT): ota_start()
//    spawns its 16 KB download task directly. On the C5 that failed
//    once on the bench with "could not start OTA task" when internal
//    RAM was tight. The callback below treats that as an ordinary
//    failure: log, clear the in-flight flag, retry at the next daily
//    check. It can never block boot or the talk path — this module is
//    one free-running task that only ever calls ota_start().
//  * ota_start() here takes no result code for "restarting"; the only
//    terminal-with-reboot result is OTA_RESULT_APPLIED.
//  * The manifest and image must be HTTPS: esp_https_ota refuses
//    anything else, and the check below refuses a manifest URL that
//    is not HTTPS before fetching anything.
//
// The committed default manifest URL is a placeholder
// (YOUR-USERNAME/YOUR-FIRMWARE-REPO), not a real host. A build that
// keeps it never fetches: the check refuses placeholder URLs outright,
// because a placeholder that happened to resolve to someone else's
// site would otherwise be trusted with an update. Until a builder
// sets their own URL (guide step (c)) this module does nothing.

#include "self_update.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ota.h"
#include "sdkconfig.h"
#include "wifi_mgr.h"

static const char *TAG = "link.selfupdate";

#define SELF_UPDATE_MANIFEST_CAP   16384   // the manifest is ~2.5 KB today
#define SELF_UPDATE_URL_CAP        1024
#define SELF_UPDATE_SETTLE_MS      30000   // after Wi-Fi first comes up
#define SELF_UPDATE_WIFI_POLL_MS   1000
#define SELF_UPDATE_WIFI_WAIT_MS   (10 * 60 * 1000)
#define SELF_UPDATE_INTERVAL_MIN   (24 * 60)   // recheck every 24 h
#define SELF_UPDATE_APP_OFFSET     131072      // 0x20000, the app part

/* Written by the OTA task (through the callback), read and written by
 * the self-update task: atomic, so neither side can see a torn or
 * indefinitely stale value. */
static _Atomic bool s_ota_in_flight;

static void self_update_ota_cb(const ota_event_t *ev, void *user) {
    (void)user;
    ESP_LOGI(TAG, "self-update: OTA result %d (%s), offered %s, running %s",
             (int)ev->result, ev->detail ? ev->detail : "",
             ev->new_version ? ev->new_version : "?",
             ev->running_version ? ev->running_version : "?");
    if (ev->result != OTA_RESULT_APPLIED) {
        s_ota_in_flight = false;   // APPLIED reboots the device
    }
}

// --- manifest fetch -------------------------------------------------------

typedef struct {
    char *buf;
    size_t len;
    bool overflow;
} body_acc_t;

static esp_err_t manifest_http_event(esp_http_client_event_t *evt) {
    body_acc_t *acc = (body_acc_t *)evt->user_data;
    if (evt->event_id == HTTP_EVENT_REDIRECT) {
        acc->len = 0;   /* a redirect response's body is not the manifest */
        return ESP_OK;
    }
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data && evt->data_len > 0) {
        if (acc->len + (size_t)evt->data_len > SELF_UPDATE_MANIFEST_CAP) {
            acc->overflow = true;
            return ESP_FAIL;
        }
        memcpy(acc->buf + acc->len, evt->data, (size_t)evt->data_len);
        acc->len += (size_t)evt->data_len;
    }
    return ESP_OK;
}

// GET the manifest; returns a NUL-terminated malloc'd body or NULL.
static char *fetch_manifest(void) {
    char *buf = malloc(SELF_UPDATE_MANIFEST_CAP + 1);
    if (!buf) return NULL;
    body_acc_t acc = { .buf = buf, .len = 0, .overflow = false };
    esp_http_client_config_t cfg = {
        .url = CONFIG_MUSE_SELF_UPDATE_MANIFEST_URL,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 20000,
        .buffer_size = 2048,
        .user_agent = "muse-gadget-selfupdate",
        .event_handler = manifest_http_event,
        .user_data = &acc,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        free(buf);
        return NULL;
    }
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK || status != 200 || acc.overflow) {
        ESP_LOGW(TAG, "self-update: manifest fetch failed (err %s, HTTP %d%s)",
                 esp_err_to_name(err), status, acc.overflow ? ", too large" : "");
        free(buf);
        return NULL;
    }
    buf[acc.len] = '\0';
    return buf;
}

// --- manifest parse -------------------------------------------------------

// Read "version" and the app part's "path" out of the manifest JSON.
// Both come back as malloc'd strings (either may be NULL); caller frees.
static void parse_manifest(const char *body, char **version_out, char **app_path_out) {
    *version_out = NULL;
    *app_path_out = NULL;
    cJSON *root = cJSON_Parse(body);
    if (!root) {
        ESP_LOGW(TAG, "self-update: manifest is not valid JSON");
        return;
    }
    const cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "version");
    if (cJSON_IsString(version) && version->valuestring) {
        *version_out = strdup(version->valuestring);
    }
    const cJSON *builds = cJSON_GetObjectItemCaseSensitive(root, "builds");
    const cJSON *build0 = cJSON_IsArray(builds) ? cJSON_GetArrayItem(builds, 0) : NULL;
    const cJSON *parts = build0 ? cJSON_GetObjectItemCaseSensitive(build0, "parts") : NULL;
    if (cJSON_IsArray(parts)) {
        const cJSON *part;
        cJSON_ArrayForEach(part, parts) {
            const cJSON *path = cJSON_GetObjectItemCaseSensitive(part, "path");
            if (!cJSON_IsString(path) || !path->valuestring) continue;
            const cJSON *offset = cJSON_GetObjectItemCaseSensitive(part, "offset");
            bool is_app_offset = cJSON_IsNumber(offset)
                                 && offset->valuedouble == (double)SELF_UPDATE_APP_OFFSET;
            size_t n = strlen(path->valuestring);
            bool is_app_name = n >= 16
                               && strcmp(path->valuestring + n - 16, "-muse-gadget.bin") == 0;
            if (is_app_offset || is_app_name) {
                *app_path_out = strdup(path->valuestring);
                break;
            }
        }
    }
    cJSON_Delete(root);
}

// --- one check ------------------------------------------------------------

/* The update source is trusted with the device, so it must be the
 * builder's own: HTTPS only, and never the committed placeholder —
 * a placeholder host is whoever registers the name first. */
static bool self_update_url_usable(void) {
    const char *url = CONFIG_MUSE_SELF_UPDATE_MANIFEST_URL;
    return strncmp(url, "https://", 8) == 0
           && !strstr(url, "YOUR-USERNAME")
           && !strstr(url, "YOUR-FIRMWARE-REPO");
}

static void self_update_check_once(void) {
    if (!self_update_url_usable()) {
        return;
    }
    char *body = fetch_manifest();
    if (!body) return;
    char *manifest_version = NULL;
    char *app_path = NULL;
    parse_manifest(body, &manifest_version, &app_path);
    free(body);
    if (!manifest_version || !app_path) {
        ESP_LOGW(TAG, "self-update: manifest missing version or app part (version %s, app %s)",
                 manifest_version ? manifest_version : "?", app_path ? app_path : "?");
        free(manifest_version);
        free(app_path);
        return;
    }
    if (strcmp(manifest_version, CONFIG_MUSE_SELF_UPDATE_BASE_VERSION) == 0) {
        ESP_LOGI(TAG, "self-update: current (manifest %s == base %s)",
                 manifest_version, CONFIG_MUSE_SELF_UPDATE_BASE_VERSION);
        free(manifest_version);
        free(app_path);
        return;
    }
    // The image URL is the manifest URL's directory plus the part path.
    const char *manifest_url = CONFIG_MUSE_SELF_UPDATE_MANIFEST_URL;
    const char *slash = strrchr(manifest_url, '/');
    char image_url[SELF_UPDATE_URL_CAP];
    int written = slash ? snprintf(image_url, sizeof(image_url), "%.*s/%s",
                                   (int)(slash - manifest_url), manifest_url, app_path)
                        : -1;
    free(manifest_version);
    free(app_path);
    if (written < 0 || written >= (int)sizeof(image_url)) {
        ESP_LOGW(TAG, "self-update: image URL does not fit");
        return;
    }
    if (s_ota_in_flight) {
        ESP_LOGI(TAG, "self-update: update already in flight; skipping");
        return;
    }
    ESP_LOGI(TAG, "self-update: manifest version differs from base %s; starting OTA from %s",
             CONFIG_MUSE_SELF_UPDATE_BASE_VERSION, image_url);
    s_ota_in_flight = true;
    // ota_start() runs the download on its own task and reports through
    // the callback; a start failure (e.g. its task could not be created)
    // also arrives through the callback and clears the in-flight flag.
    ota_start(image_url, false, self_update_ota_cb, NULL);
}

// --- task -----------------------------------------------------------------

static void self_update_task(void *arg) {
    (void)arg;
    ESP_LOGI(TAG, "self-update: started (base %s, manifest %s)",
             CONFIG_MUSE_SELF_UPDATE_BASE_VERSION,
             CONFIG_MUSE_SELF_UPDATE_MANIFEST_URL);
    if (!self_update_url_usable()) {
        ESP_LOGW(TAG, "self-update: manifest URL is not a usable HTTPS URL "
                      "(placeholder or plain HTTP); checks will do nothing");
    }
    // First check once Wi-Fi is up and the link has had a moment to settle.
    int waited_ms = 0;
    while (!wifi_mgr_is_connected() && waited_ms < SELF_UPDATE_WIFI_WAIT_MS) {
        vTaskDelay(pdMS_TO_TICKS(SELF_UPDATE_WIFI_POLL_MS));
        waited_ms += SELF_UPDATE_WIFI_POLL_MS;
    }
    if (wifi_mgr_is_connected()) {
        vTaskDelay(pdMS_TO_TICKS(SELF_UPDATE_SETTLE_MS));
    } else {
        ESP_LOGW(TAG, "self-update: Wi-Fi not up after %d ms; checking anyway on the daily cycle",
                 SELF_UPDATE_WIFI_WAIT_MS);
    }
    for (;;) {
        if (wifi_mgr_is_connected()) {
            self_update_check_once();
        } else {
            ESP_LOGW(TAG, "self-update: Wi-Fi down; skipping this check");
        }
        for (int i = 0; i < SELF_UPDATE_INTERVAL_MIN; i++) {
            vTaskDelay(pdMS_TO_TICKS(60 * 1000));
        }
    }
}

void self_update_start(void) {
    // 16 KB stack, the same as the OTA download task's (TLS handshake).
    if (xTaskCreate(self_update_task, "self_update", 16384, NULL, 4, NULL) != pdPASS) {
        ESP_LOGW(TAG, "self-update: task creation failed");
    }
}
