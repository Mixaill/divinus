#pragma once
#include "v5_settings.h"

int v5_services_status(char *out, size_t size);
enum v5_result v5_services_write(char *form);
bool v5_onvif_configured(void);
