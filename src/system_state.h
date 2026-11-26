#ifndef SF_SYSTEM_STATE_H
#define SF_SYSTEM_STATE_H
enum { SF_SYSTEM_EXIT=1, SF_SYSTEM_MENU=2, SF_SYSTEM_DRAW=4 };
unsigned system_state_event(unsigned flags,unsigned event);
#endif
