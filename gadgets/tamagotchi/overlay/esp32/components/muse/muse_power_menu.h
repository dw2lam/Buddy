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

#include <stdbool.h>

/*
 * Holding PWR brings this up over everything: Restart, Shut down, Cancel.
 * A tap outside the buttons, another PWR press or 10 s of nothing cancels.
 * Any task may call these. ">ui.power" opens it from the bench.
 */
void muse_power_menu_open(void);
void muse_power_menu_close(void);
bool muse_power_menu_is_open(void);
