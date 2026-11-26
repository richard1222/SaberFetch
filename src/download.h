/* download.h - background download engine for SaberFetch.
 *
 * One worker thread walks the bound SfQueue in order while the
 * "running" flag is set. The UI owns the queue; every engine read
 * or write of a queue entry happens under the engine mutex, and
 * the UI must use dl_lock()/dl_unlock() around its own accesses
 * for the same reason. Entry states and the done/total counters
 * are the engine's progress channel to the UI. */
#ifndef SF_DOWNLOAD_H
#define SF_DOWNLOAD_H

#include "fetch_core.h"

typedef struct Dl Dl;

/* Network + curl global setup. PS3: netInitialize/netCtl and a
 * bounded wait for an IP address. Safe to call more than once. */
int  dl_net_init(void);
void dl_net_shutdown(void);

/* Create the engine (spawns the worker thread). ca_path is the
 * TLS CA bundle used to verify https peers - downloads are never
 * silently unverified. Returns NULL on failure. */
Dl  *dl_new(const char *ca_path);
void dl_free(Dl *d);                    /* cancel + join + free */

void dl_bind(Dl *d, SfQueue *q);        /* borrowed pointer */
void dl_lock(Dl *d);
void dl_unlock(Dl *d);

void dl_set_running(Dl *d, int on);
int  dl_get_running(Dl *d);
int  dl_current(Dl *d);                 /* ACTIVE queue index or -1 */
/* current+running under a single lock acquisition. The engine
 * mutex is non-recursive: never call dl_current/dl_get_running
 * while holding dl_lock - use this (or read after unlocking). */
void dl_state(Dl *d, int *current, int *running);
void dl_cancel_current(Dl *d);          /* cancel active + stop the run */

#endif
