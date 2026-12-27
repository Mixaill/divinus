#pragma once
#include <stdbool.h>

/* SIP-K585K5 latching filter. The caller serializes access. */
int v5_ircut_open(void);
int v5_ircut_pulse(bool inserted);
void v5_ircut_close(void);
