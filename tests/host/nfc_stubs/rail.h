#pragma once
#include <stdint.h>
#include <stdbool.h>
typedef void *RAIL_Handle_t;
typedef uint64_t RAIL_Events_t;
uint32_t RAIL_GetTime(void);   // the test advances the simulated time and the peripherals here