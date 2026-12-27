/* Stage 5C: host stand-in for the target tick counter (kclock.c). It advances
 * by host_clock_step on every read, so a lone Esc in the operation input mode
 * is recognised after a bounded number of services. */
#include <stdint.h>
#include "findcmd.h"

uint32_t host_clock_now, host_clock_step = 1;
uint32_t kilo_clock(void) { return host_clock_now += host_clock_step; }
