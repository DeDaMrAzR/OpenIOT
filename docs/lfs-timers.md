# BK7231N LittleFS and optional timers

This branch separates BK7231N user storage from compressed OTA staging in both normal and ALT SDK builds. It reserves 64 KiB at physical flash offsets `[0x118000, 0x128000)` for LittleFS and keeps OTA staging at `[0x12A000, 0x1D0000)`. Build-time image limits and runtime RBL validation protect the filesystem allocation. The intervening 8 KiB at `[0x128000, 0x12A000)` is reserved for the reviewed bootloader metadata erase area, not free space. App capacity is 1052 KiB; OTA capacity is 664 KiB. This layout change is specific to BK7231N.

## Timers

Timers are **disabled by default**. Select `ENABLE_DRIVER_TIMERS` when building to include the timer driver and its Config -> Timers page. Eight slots support countdowns and weekly schedules, using existing channel actions.

Timer configuration and active slots are **RAM-only**. They are cleared on reboot and are not restored from configuration or LittleFS. Stopping the driver disables all slots. Countdown timers do not require a synchronized clock. Weekly schedules require `ENABLE_CALENDAR_EVENTS` and synchronized device time; timezone settings apply through the existing device clock.

## Filesystem migration and recovery

Back up files before moving from the older overlapping layout. The new fixed 64 KiB geometry does not migrate the old filesystem automatically. Reformat the new filesystem when needed and restore the exported files. Filesystem size changes and raw imports of incorrect length are rejected.

Use the `.rbl` OTA package for the protected update path. Full UART/UA/QIO images contain padding across this allocation and do not preserve these files. Keep a recovery backup before changing firmware.

The existing bootloader is unchanged. Validation targets the verified supplied BK7231N 1.0.1 loader; it does not establish compatibility with every vendor bootloader. The reviewed loader's installed-image readback verification has an existing cipher/plaintext mismatch and may clear staging despite that verification error. This branch does not add rollback or claim power-interruption recovery. Application readback and filesystem persistence must be validated independently.

## Validation status

The clean source passed normal and ALT target builds, focused actual-source timer/OTA host checks, and device validation with timers explicitly enabled. Both application readbacks matched their builds and the entire 64 KiB filesystem survived both installations unchanged. Virtual-channel countdown, cancellation, reconfiguration and scheduled-minute actions passed on both SDKs. An armed RAM timer was absent after the planned reboot. Timer-enabled validation is separate from the default-off build selection. No soak, physical relay or power-cut validation is claimed.
