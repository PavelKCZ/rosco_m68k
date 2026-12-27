/* Kilo68k tick source for the operation input mode (Stage 5C), BSD-2-Clause;
 * see LICENSE. Target only: the host tests provide their own kilo_clock. */
#include "machine.h"
#include "findcmd.h"

uint32_t kilo_clock(void) { return _TIMER_100HZ; }
