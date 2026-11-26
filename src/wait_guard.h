#ifndef SF_WAIT_GUARD_H
#define SF_WAIT_GUARD_H
#include <stdint.h>
typedef struct { uint64_t start; int active; } WaitGuard;
enum { SF_WAIT_READY, SF_WAIT_PENDING, SF_WAIT_TIMEOUT };
int wait_guard_poll(WaitGuard *guard,uint64_t now,int busy,uint64_t timeout);
#endif
