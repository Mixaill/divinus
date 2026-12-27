#pragma once
#include "../types.h"

int v5_region_set(unsigned id, hal_rect rect, unsigned opacity, const hal_bitmap *bitmap);
int v5_region_remove(unsigned id);
void v5_region_stop(void);
