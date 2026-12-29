#pragma once
#include "../types.h"
#include "v5_raw.h"

void v5_sync_video(const hal_vidstream *frame);
int v5_sync_capture(int dir, const v5_profile *profile);
