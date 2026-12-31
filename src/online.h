#ifndef ONLINE_H
#define ONLINE_H

#include "xport.h"

#if USE_NET && (defined(_WIN32) || defined(AP_WEB))
    #define RR_LAN 1
extern sint32 lobby_catching_up, lobby_picking, online_active, lobby_visible, lobby_paused, lobby_leaving;
sint32 lobby_menu(uint16 pressed);
void lobby_close(void);
void lobby_poll(void);
void lobby_text_poll(void);
void lobby_finish(void);
uint32 online_world_size(void);
void online_world_capture(uint8 *data);
sint32 online_world_apply(const uint8 *data, uint32 size);
sint32 lobby_restore(void);
void lobby_commit(void);
void lobby_exchange(uint8 *first, uint8 *second);
void online_wait(uint64 deadline);
void online_error(const char *message);
enum
{
    LOBBY_SELECT, LOBBY_CHAT, LOBBY_TYPE, LOBBY_NOTICE
};
extern uint32 online_slot, lobby_skin, lobby_buttons;
const char *lobby_racer_name(uint32 slot);
uint16 lobby_flags(uint32 idx, uint16 flags);

void online_run(void);
void online_close(void);
void online_exchange(uint8 *first, uint8 *second);
#else
    #define RR_LAN 0
    #define lobby_visible 0
    #define lobby_picking 0
    #define lobby_catching_up 0
    #define lobby_leaving 0
    #define lobby_paused 0
    #define online_active 0
    #define online_slot 0
    #define lobby_skin 0
    #define lobby_racer_name(slot) NULL
    #define lobby_flags(idx, flags) (flags)
#endif

static inline sint32 online_view(uint32 idx)
{
    return !online_active || online_slot == idx;
}

static inline sint32 online_hd(void)
{
    return lobby_visible || xport_hd;
}

#endif
