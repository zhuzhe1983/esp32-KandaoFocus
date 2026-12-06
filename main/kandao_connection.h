#ifndef KANDAO_CONNECTION_H
#define KANDAO_CONNECTION_H
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

// Shared by the USB client and UART producer. Pending addresses are used only
// by the USB client task; ready/epoch cross tasks and therefore are atomic.
typedef struct {
    atomic_uint epoch;
    atomic_bool ready;
    bool pending[128];
} kf_connection_t;
typedef struct { unsigned epoch; bool accepted; } kf_ticket_t;

static inline void kf_invalidate(kf_connection_t *s) {
    atomic_store(&s->ready,false);
    atomic_fetch_add(&s->epoch,1);
}
static inline kf_ticket_t kf_ticket_begin(kf_connection_t *s) {
    kf_ticket_t t={atomic_load(&s->epoch),atomic_load(&s->ready)};
    return t;
}
static inline bool kf_ticket_valid(kf_connection_t *s,kf_ticket_t t) {
    return t.accepted && atomic_load(&s->ready) && t.epoch==atomic_load(&s->epoch);
}
static inline void kf_note_device(kf_connection_t *s,uint8_t address) {
    if(address>0 && address<128)s->pending[address]=true;
}
static inline uint8_t kf_take_device(kf_connection_t *s) {
    for(unsigned address=1;address<128;address++) {
        if(s->pending[address]){s->pending[address]=false;return (uint8_t)address;}
    }
    return 0;
}
#endif
