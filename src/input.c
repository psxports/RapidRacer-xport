#include "online.h"
#include "game.h"
#include "input.h"
#include "xport_trace.h"
#include "psx.h"
#include "boat.h"
#include <stdlib.h>
#include <math.h>
#include <string.h>

PAD input_pads[2];
CONTROLLER_CALIBRATION input_calibrations[2];
INPUT_CALIB input_calib;

typedef struct
{
    float contact[2], ground_acc, ground, impact, pitch;
} INPUT_VIBRATION;

static INPUT_VIBRATION input_vibration[2];

void input_stop_vibration(void)
{
    memset(input_vibration, 0, sizeof(input_vibration));
    for (uint32 player = 0; player < 2; ++player)
    {
        PAD *pad = &input_pads[player];
        pad->act[0] = pad->act[1] = 0;
        if (!online_active || player == online_slot)
            PadSetAct(online_active ? 0 : 16 * player, pad->act, pad->act_count);
    }
}

void input_init(void)
{
    memset(input_vibration, 0, sizeof(input_vibration));
    memset(input_pads, 0, sizeof(input_pads));
    input_pads[0].type = -1;
    input_pads[1].type = -1;
    PadInitDirect(input_pads[0].packet, input_pads[1].packet);
    PadStartCom();
}

PAD *input_for_context(const RACE_VIEW *context)
{
    if (context == NULL || context->idx >= 2)
        abort();
    return &input_pads[context->idx];
}

static uint16 input_invert_swap16(uint16 val)
{
    uint16 inverted = ~val;

    return (uint16)(inverted << 8) | inverted >> 8;
}

static void input_decode(PAD *pad, uint32 player)
{
    const uint8 *packet = pad->packet;
    sint16 type = packet[0] != 0xFF ? packet[1] >> 4 : -1;
    uint16 cur;
    if (type != pad->type)
    {
        memset(&input_vibration[player], 0, sizeof(input_vibration[player]));
        pad->act_ready = pad->act_count = 0;
        pad->act[0] = pad->act[1] = 0;
    }
    sint32 port = online_active ? 0 : 16 * player;
    if ((!online_active || player == online_slot) && !pad->act_ready && type != -1 && PadGetState(port) == 6)
    {
        pad->act_count = (uint8)clamp(PadInfoAct(port, -1, 0), 0, 2);
        memset(pad->act_align, 0xFF, sizeof(pad->act_align));
        for (uint32 idx = 0; idx < pad->act_count; ++idx)
            pad->act_align[idx] = pad->act_types[idx] = (uint8)PadInfoAct(port, idx, 3);
        pad->act_ready = 1;
    }
    if (type != 2 && type != 4 && type != 7)
    {
        pad->cur = pad->prev = pad->pressed = 0;
        pad->type = -1;
        return;
    }
    cur = input_invert_swap16(packet[2] | packet[3] << 8);
    if (type == 2)
    {
        if (packet[5] >= 0x41)
            cur |= PADRdown;
        if (packet[6] >= 0x41)
            cur |= PADRleft;
        if (packet[7] >= 0x41)
            cur |= PADL1;
    }
    pad->type = type;
    pad->prev = pad->cur;
    pad->cur = cur;
    pad->pressed = (pad->prev ^ cur) & cur;
}

uint32 input_update_states(void)
{
    FUNCTION_MARKER(0x80010000, "MAIN.EXE");
    pad_publish(0, 1, input_invert_swap16(PadRead(0)));
#if RR_LAN
    if (online_active)
        online_exchange(input_pads[0].packet, input_pads[1].packet);
#endif
    input_decode(&input_pads[0], 0);
    input_decode(&input_pads[1], 1);
    return 0;
}

void input_update_vibration(const RACE_VIEW *context, sint32 impact, sint32 left, sint32 right, sint32 height)
{
    PAD *pad = input_for_context(context);
    if (lobby_catching_up || !pad->act_ready || pad->act_count == 1)
        return;
    INPUT_VIBRATION *state = &input_vibration[context->idx];
    float step = (53693175.0f / 897619) * FIELD_RATE_DENOMINATOR / FIELD_RATE_NUMERATOR;
    sint32 contacts[2] = {abs((sint16)left), abs((sint16)right)};
    for (uint32 idx = 0; idx < 2; ++idx)
        if (contacts[idx] > 0)
            state->contact[idx] = fminf(128, state->contact[idx] + contacts[idx] * 0.5f);
        else
            state->contact[idx] = fmaxf(0, state->contact[idx] - fmaxf(1, (float)((sint32)state->contact[idx] / 8)) * step);
    state->impact = clamp(state->impact * (impact > 0 ? 0.5f : fmaxf(0, 1 - 0.5f * step)) + impact, 0, 512);
    if (state->impact >= 9)
        state->pitch = fminf(2048, state->pitch + state->impact);
    else
        state->pitch = fmaxf(0, state->pitch - 128 * step);
    if (height <= 0)
        state->ground_acc -= height / 4;
    else
    {
        if (state->ground_acc > 0)
            state->ground = fmaxf(state->ground, fminf(512, state->ground_acc) * 0.125f + 30);
        else
            state->ground = fmaxf(0, state->ground - (1 + ((sint32)state->ground >> 6)) * step);
        state->ground_acc = 0;
    }
    sint32 ground = 4 * (sint32)state->ground;
    if (ground < 96)
        ground = 0;
    else if (ground >= 197)
        ground = 196;
    sint32 strength = 2 * ((sint32)state->contact[0] + (sint32)state->contact[1]);
    if (strength < (sint32)state->pitch / 16)
        strength = (sint32)state->pitch / 16;
    strength = clamp(strength, ground, 255);
    if (boat_player_menu(context)->mode != 4)
    {
        memset(state, 0, sizeof(*state));
        strength = 0;
    }
    uint8 changed = 0;
    for (uint32 idx = 0; idx < pad->act_count; ++idx)
    {
        uint8 value = pad->act[idx];
        if (!strength)
            value = 0;
        else if (pad->act_types[idx] == 0 && !value && strength != ground)
            value = 1;
        else if (pad->act_types[idx] == 1)
            value = (uint8)strength;
        changed |= value != pad->act[idx];
        pad->act[idx] = value;
    }
    if (changed)
    {
        PadSetActAlign(online_active ? 0 : 16 * context->idx, pad->act_align);
        PadSetAct(online_active ? 0 : 16 * context->idx, pad->act, pad->act_count);
    }
}

sint32 input_stop_exit(void)
{
    FUNCTION_MARKER(0x800152A8, "MAIN.EXE");
    PadStopCom();
    exit(EXIT_SUCCESS);
}
