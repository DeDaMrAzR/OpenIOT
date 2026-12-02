#include "../new_common.h"
#include "../new_pins.h"
#include "../quicktick.h"
#include "../logging/logging.h"
#include "../libraries/obktime/obktime.h"
#include "drv_deviceclock.h"
#include "drv_public.h"
#include "drv_timers.h"

#if ENABLE_DRIVER_TIMERS
/* UI slots are private to this facility: script IDs and clear commands cannot
 * remove them. State is bounded and shared by the existing two timer dispatches. */
typedef struct managedTimer_s {
	timerSlotConfig_t config;
	uint32_t remainingMS;
	uint32_t lastFire;
} managedTimer_t;

static managedTimer_t s_timerSlots[TIMER_SLOT_COUNT];
static SemaphoreHandle_t s_timerMutex;
static uint32_t s_lastTickMS;
static bool s_running;

static bool Timers_Lock(void) {
	return s_timerMutex && xSemaphoreTake(s_timerMutex, portMAX_DELAY) == pdTRUE;
}

bool Timers_IsOutput(int channel) {
	int type;
	if (channel < 0 || channel >= CHANNEL_MAX) {
		return false;
	}
	type = CHANNEL_GetType(channel);
	return h_isChannelRelay(channel) || type == ChType_Toggle || type == ChType_Toggle_Inv;
}

void Timers_Init(void) {
	if (!s_timerMutex) {
		s_timerMutex = xSemaphoreCreateMutex();
	}
	if (!Timers_Lock()) {
		ADDLOG_ERROR(LOG_FEATURE_CMD, "Timers: cannot allocate state mutex");
		return;
	}
	s_lastTickMS = g_timeMs;
	s_running = true;
	xSemaphoreGive(s_timerMutex);
	ADDLOG_DEBUG(LOG_FEATURE_CMD, "Timers: started %i volatile slots", TIMER_SLOT_COUNT);
}

void Timers_Stop(void) {
	int i;
	if (!Timers_Lock()) {
		return;
	}
	s_running = false;
	for (i = 0; i < TIMER_SLOT_COUNT; i++) {
		s_timerSlots[i].config.enabled = 0;
	}
	/* Keep the mutex alive for concurrent HTTP readers and later restarts. */
	xSemaphoreGive(s_timerMutex);
	ADDLOG_DEBUG(LOG_FEATURE_CMD, "Timers: stopped; all slots disabled");
}

bool Timers_Get(int slot, timerSlotStatus_t *status) {
	managedTimer_t *timer;
	if (slot < 0 || slot >= TIMER_SLOT_COUNT || !status) {
		return false;
	}
	if (!s_timerMutex) {
		if (DRV_IsRunning("Timers")) {
			return false;
		}
		memset(status, 0, sizeof(*status));
		return true;
	}
	if (!Timers_Lock()) {
		return false;
	}
	timer = &s_timerSlots[slot];
	memset(status, 0, sizeof(*status));
	status->config = timer->config;
	status->waitingForClock = timer->config.enabled && timer->config.kind && !TIME_IsTimeSynced();
	if (timer->config.enabled && timer->config.kind == 0) {
		status->remaining = timer->remainingMS / 1000 + (timer->remainingMS % 1000 != 0);
	}
	xSemaphoreGive(s_timerMutex);
	return true;
}

const char *Timers_Set(int slot, const timerSlotConfig_t *config) {
	managedTimer_t *timer;
	if (slot < 0 || slot >= TIMER_SLOT_COUNT || !config || config->kind > 1
		|| config->action > 2 || config->enabled > 1 || config->channel >= CHANNEL_MAX
		|| (config->kind == 0 ? config->value == 0 || config->value > TIMER_MAX_DELAY
			: config->value >= 86400 || config->days == 0 || config->days > 127)) {
		return "Invalid timer settings.";
	}

#if !ENABLE_CALENDAR_EVENTS
	if (config->kind == 1) {
		return "Calendar schedules are unavailable in this build.";
	}
#endif
	if (config->enabled && !Timers_IsOutput(config->channel)) {
		return "Select a configured relay, digital output or Toggle channel.";
	}
	if (!s_timerMutex && DRV_IsRunning("Timers")) {
		/* A previous mutex allocation failure must be retryable from the UI. */
		DRV_StopDriver("Timers");
	}
	if (!DRV_IsRunning("Timers")) {
		DRV_StartDriver("Timers");
	}
	if (!Timers_Lock()) {
		return "Timer driver could not start. Retry.";
	}
	if (!s_running) {
		xSemaphoreGive(s_timerMutex);
		return "Timer driver is stopped. Apply again to restart it.";
	}
	timer = &s_timerSlots[slot];
	memset(timer, 0, sizeof(*timer));
	timer->config = *config;
	timer->remainingMS = config->kind == 0 ? config->value * 1000 : 0;
	if (config->kind == 0) {
		/* Start at the next shared tick: never count time before this request. */
		timer->lastFire = UINT32_MAX;
	}
	if (config->enabled && config->kind == 1 && TIME_IsTimeSynced()) {
		timer->lastFire = TIME_GetCurrentTime();
	}
	ADDLOG_DEBUG(LOG_FEATURE_CMD, "Timers: saved slot %i, enabled %i, kind %i, channel %i, action %i",
		slot + 1, config->enabled, config->kind, config->channel, config->action);
	xSemaphoreGive(s_timerMutex);
	return NULL;
}

static void Timers_Apply(int slot, int channel, int action) {
	/* Use the same channel operations as SetChannel and ToggleChannel, without
	 * re-entering the shared command tokenizer or holding the timer mutex. */
	ADDLOG_DEBUG(LOG_FEATURE_CMD, "Timers: firing slot %i, channel %i, action %i", slot + 1, channel, action);
	if (!Timers_IsOutput(channel)) {
		ADDLOG_ERROR(LOG_FEATURE_CMD, "Timers: slot %i output is no longer available", slot + 1);
		return;
	}
	if (action == 2) {
		CHANNEL_Toggle(channel);
	} else {
		CHANNEL_Set(channel, action ^ (CHANNEL_GetType(channel) == ChType_Toggle_Inv), 0);
	}
}

static void Timers_RunCountdowns(uint32_t elapsedMS) {
	int i;
	for (i = 0; i < TIMER_SLOT_COUNT; i++) {
		int channel = 0, action = 0;
		bool fire = false;
		managedTimer_t *timer;
		if (!Timers_Lock()) {
			return;
		}
		timer = &s_timerSlots[i];
		if (s_running && timer->config.enabled && timer->config.kind == 0) {
			if (timer->lastFire == UINT32_MAX) {
				timer->lastFire = 0;
				xSemaphoreGive(s_timerMutex);
				continue;
			}
			if (timer->remainingMS > elapsedMS) {
				timer->remainingMS -= elapsedMS;
				xSemaphoreGive(s_timerMutex);
				continue;
			}
			timer->remainingMS = 0;
			timer->config.enabled = 0;
			channel = timer->config.channel;
			action = timer->config.action;
			fire = true;
		}
		xSemaphoreGive(s_timerMutex);
		if (fire) {
			Timers_Apply(i, channel, action);
		}
	}
}

void Timers_RunQuickTick(void) {
	uint32_t now, elapsedMS;
	if (!Timers_Lock()) {
		return;
	}
	if (!s_running) {
		xSemaphoreGive(s_timerMutex);
		return;
	}
	now = g_timeMs;
	elapsedMS = now - s_lastTickMS;
	s_lastTickMS = now;
	xSemaphoreGive(s_timerMutex);
	/* Preserve the existing external tick context: channel-change handlers may
	 * synchronously start or stop drivers, which requires the lifecycle mutex. */
	Timers_RunCountdowns(elapsedMS);
}

bool Timers_HasSchedules(void) {
	int i;
	bool active = false;
	if (!Timers_Lock()) {
		return false;
	}
	for (i = 0; i < TIMER_SLOT_COUNT; i++) {
		if (s_running && s_timerSlots[i].config.enabled && s_timerSlots[i].config.kind == 1) {
			active = true;
			break;
		}
	}
	xSemaphoreGive(s_timerMutex);
	return active;
}

static bool Timers_MatchesClock(unsigned int timestamp, unsigned int secondsOfDay, byte days) {
	TimeComponents tc = calculateComponents(timestamp);
	return secondsOfDay == (unsigned int)(tc.hour * 3600 + tc.minute * 60 + tc.second)
		&& BIT_CHECK(days, tc.wday);
}

void Timers_RunClockSecond(unsigned int timestamp) {
	int i;
	for (i = 0; i < TIMER_SLOT_COUNT; i++) {
		int channel = 0, action = 0;
		bool fire = false;
		managedTimer_t *timer;
		if (!Timers_Lock()) {
			return;
		}
		timer = &s_timerSlots[i];
		if (s_running && timer->config.enabled && timer->config.kind == 1 && timestamp > timer->lastFire
			&& Timers_MatchesClock(timestamp, timer->config.value, timer->config.days)) {
			timer->lastFire = timestamp;
			channel = timer->config.channel;
			action = timer->config.action;
			fire = true;
		}
		xSemaphoreGive(s_timerMutex);
		if (fire) {
			Timers_Apply(i, channel, action);
		}
	}
}
#endif
