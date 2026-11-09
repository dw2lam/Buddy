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

#include "muse_drawer.h"

/* The drawer's apps, row by row: 3, 4 and 3. */
const muse_app_t *muse_apps(int *count);
/* Once the UI is up, with the display locked: background work such as a route. */
void muse_apps_start(void);
void muse_apps_toggle_recorder(void);

/* After an app closes: frees what the apps share (the file list) when nothing needs it. */
void muse_apps_release(void);
