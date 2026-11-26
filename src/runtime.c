#include "runtime.h"
#include "wait_guard.h"
#include "system_state.h"
#include "thread_stack.h"
#include "log.h"
#include "app.h"
#include <SDL.h>
#include <sysutil/sysutil.h>
#include <sys/systime.h>
#include <sys/process.h>
#include <sys/thread.h>
#include <stdio.h>

/* Thread creation wrap (as in Neon): SDL's own thread gets a
 * stack big enough for TLS work; everything else passes through. */
extern s32 __real_sysThreadCreate(sys_ppu_thread_t *,void (*)(void *),void *,s32,u64,u64,char *);
s32 __wrap_sysThreadCreate(sys_ppu_thread_t *id,void (*entry)(void *),void *arg,s32 priority,u64 stack,u64 flags,char *name) {
    return __real_sysThreadCreate(id,entry,arg,priority,thread_stack_bytes(name,stack),flags,name);
}

static SDL_atomic_t system_flags;
static SDL_atomic_t osk_event;
static SDL_atomic_t osk_unloaded;
static SDL_atomic_t osk_finish;
static SDL_atomic_t osk_trace;

static void system_event(u64 status,u64 parameter,void *userdata) {
    (void)parameter; (void)userdata;
    if(SDL_AtomicGet(&osk_trace)
        && ((status>=0x0502 && status<=0x0506)
            || status==0x0121 || status==0x0122
            || status==0x0131 || status==0x0132)) {
        sf_log("sysutil event=0x%04llx",(unsigned long long)status);
    }
    /* OSK dialog events are recorded for osk.c to poll; they do
     * not change the system state flags. */
    if(status>=0x0502 && status<=0x0506) SDL_AtomicSet(&osk_event,(int)status);
    /* Finish events go into a sticky latch (first one wins): on
     * confirm the firmware delivers ENTERED/DONE and UNLOADED
     * back-to-back, and UNLOADED overwrites the finish event in
     * the last-event-wins osk_event before the poller sees it. */
    if((status==SYSUTIL_OSK_INPUT_ENTERED || status==SYSUTIL_OSK_INPUT_CANCELED || status==SYSUTIL_OSK_DONE) && SDL_AtomicGet(&osk_finish)==0)
        SDL_AtomicSet(&osk_finish,(int)status);
    if(status==SYSUTIL_OSK_UNLOADED) SDL_AtomicSet(&osk_unloaded,1);
    SDL_AtomicSet(&system_flags,system_state_event(SDL_AtomicGet(&system_flags),(unsigned)status));
}

int runtime_init(void) {
    SDL_AtomicSet(&system_flags,0);
    SDL_AtomicSet(&osk_event,0);
    SDL_AtomicSet(&osk_unloaded,0);
    SDL_AtomicSet(&osk_finish,0);
    SDL_AtomicSet(&osk_trace,0);
    return sysUtilRegisterCallback(SYSUTIL_EVENT_SLOT0,system_event,NULL);
}
int runtime_exit_requested(void) { return SDL_AtomicGet(&system_flags)&SF_SYSTEM_EXIT; }
int runtime_osk_event(void) { return SDL_AtomicGet(&osk_event); }
void runtime_osk_reset(void) { SDL_AtomicSet(&osk_event,0); SDL_AtomicSet(&osk_unloaded,0); SDL_AtomicSet(&osk_finish,0); }
int runtime_osk_unloaded_take(void) {
    int v=SDL_AtomicGet(&osk_unloaded);
    if(v) SDL_AtomicSet(&osk_unloaded,0);
    return v;
}
int runtime_osk_finish_take(void) {
    int v=SDL_AtomicGet(&osk_finish);
    if(v) SDL_AtomicSet(&osk_finish,0);
    return v;
}
int runtime_osk_finish_peek(void) { return SDL_AtomicGet(&osk_finish); }
void runtime_osk_trace(int on) { SDL_AtomicSet(&osk_trace,on?1:0); }
int runtime_draw_suspended(void) { return SDL_AtomicGet(&system_flags)&(SF_SYSTEM_MENU|SF_SYSTEM_DRAW); }
void runtime_shutdown(void) { sysUtilUnregisterCallback(SYSUTIL_EVENT_SLOT0); }

/* Flip-status wrap (as in Neon): SDL's PS3 backend can sleep
 * forever in gcmGetFlipStatus without servicing the system menu;
 * this pumps callbacks while waiting and bails out cleanly on an
 * exit request or a hard 2 s stall. */
extern u32 __real_gcmGetFlipStatus(void);
u32 __wrap_gcmGetFlipStatus(void) {
    static WaitGuard guard;
    u32 status=__real_gcmGetFlipStatus();
    u64 seconds,nanoseconds;
    if(sysGetCurrentTime(&seconds,&nanoseconds)) sysProcessExit(13);
    int state=wait_guard_poll(&guard,seconds*1000+nanoseconds/1000000,status!=0,2000);
    if(state==SF_WAIT_READY) return status;
    sysUtilCheckCallback();
    if(runtime_exit_requested()) sysProcessExit(0);
    if(runtime_draw_suspended()) { guard.active=0; return status; }
    if(state==SF_WAIT_TIMEOUT) {
        FILE *log=fopen(SF_USRDIR "display-error.log","w");
        if(log) { fputs("Display flip did not finish within 2000 ms. App exited.\n",log); fclose(log); }
        sysProcessExit(12);
    }
    return status;
}
