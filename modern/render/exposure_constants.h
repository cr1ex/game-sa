// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#define GAME_SA_LUMA_RED 0.2126
#define GAME_SA_LUMA_GREEN 0.7152
#define GAME_SA_LUMA_BLUE 0.0722
#define GAME_SA_REFERENCE_EV100 15
#define GAME_SA_HDR_BINS 64
#define GAME_SA_HDR_MIN_LOG_LUMINANCE -12.0
#define GAME_SA_HDR_BIN_WIDTH 0.5
#define GAME_SA_HDR_TAIL_DIVISOR 10
#define GAME_SA_HDR_METER_GROUP_SIZE 8
#define GAME_SA_HDR_MIN_EV100 -8.0
#define GAME_SA_HDR_MAX_EV100 20.0
// log2(100 / K) for the reflected-light calibration constant K = 12.5.
#define GAME_SA_HDR_EV100_OFFSET 3.0
