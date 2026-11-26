/* runtime.h - system callback plumbing: exit requests, draw/menu
 * suspension, and the on-screen-keyboard event latches.
 * Adapted from Neon Lounge's runtime_ps3 (battle-tested there,
 * including the OSK freeze fixes the latch design encodes). */
#ifndef SF_RUNTIME_H
#define SF_RUNTIME_H

int  runtime_init(void);
int  runtime_exit_requested(void);
int  runtime_draw_suspended(void);
void runtime_shutdown(void);

/* Last OSK dialog event (SYSUTIL_OSK_*), 0 if none. */
int  runtime_osk_event(void);
/* Clear every OSK signal. Call ONLY from osk_open: clearing the
 * latches during the close sequence can erase events the firmware
 * already delivered (the Neon 1.10 search freeze). */
void runtime_osk_reset(void);
/* Sticky latch for the terminal OSK UNLOADED event. */
int  runtime_osk_unloaded_take(void);
/* Sticky latch for the first OSK finish event (ENTERED/CANCELED/DONE). */
int  runtime_osk_finish_take(void);
int  runtime_osk_finish_peek(void);
/* While armed, the sysutil callback logs raw OSK/draw/menu events
 * to the app log so a hardware run shows the true sequence. */
void runtime_osk_trace(int on);

#endif
