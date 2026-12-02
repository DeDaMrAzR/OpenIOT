#ifndef DRV_TIMERS_H
#define DRV_TIMERS_H

#include "../new_common.h"

#if ENABLE_DRIVER_TIMERS
#define TIMER_SLOT_COUNT 8
#define TIMER_MAX_DELAY 2678400U

typedef struct timerSlotConfig_s {
	uint32_t value;	// Countdown seconds, or schedule seconds from midnight.
	uint16_t channel;
	byte kind;		// 0: countdown, 1: weekday schedule.
	byte action;		// 0: logical Off, 1: logical On, 2: Toggle.
	byte days;
	byte enabled;
} timerSlotConfig_t;

typedef struct timerSlotStatus_s {
	timerSlotConfig_t config;
	uint32_t remaining;
	bool waitingForClock;
} timerSlotStatus_t;

void Timers_Init(void);
bool Timers_IsOutput(int channel);
bool Timers_Get(int slot, timerSlotStatus_t *status);
const char *Timers_Set(int slot, const timerSlotConfig_t *config);
void Timers_RunQuickTick(void);
void Timers_Stop(void);
void Timers_RunClockSecond(unsigned int timestamp);
bool Timers_HasSchedules(void);
#endif

#endif
