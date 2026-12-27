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

#pragma once

// Self-update (Henry custom build, ported from the ESP32-C5 gadget's
// patch 0010): start the self-update task. The task waits for Wi-Fi, then
// periodically fetches our own firmware manifest
// (CONFIG_MUSE_SELF_UPDATE_MANIFEST_URL) and, when the manifest's version
// differs from the custom-build version this build carries
// (CONFIG_MUSE_SELF_UPDATE_BASE_VERSION), hands the manifest's app image
// to the SDK's own OTA engine (ota_start). See self_update.c.
void self_update_start(void);
