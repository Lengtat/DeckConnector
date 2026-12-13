#pragma once
#include <unistd.h>
#define vTaskDelay(ticks) usleep((ticks) * 1000)
