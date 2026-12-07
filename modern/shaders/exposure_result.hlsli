// SPDX-License-Identifier: GPL-3.0-or-later
#include "../render/exposure_constants.h"

struct MeterResult
{
    uint histogram[GAME_SA_HDR_BINS];
    float luminance;
    float ev100;
    float appliedEv100;
};
