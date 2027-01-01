#include "online.h"

#if RR_LAN
#include "net.h"
#include "game.h"
#include "boat.h"
#include "input.h"
#include "hud.h"
#include "menu.h"
#include "menu_select.h"
#include "name.h"
#include "profile.h"
#include "ranking.h"
#include "save.h"
#include "text.h"
#include "utils.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

enum
{
    EDIT_NONE, EDIT_NAME, EDIT_ROOM, EDIT_PASSWORD, EDIT_JOIN, EDIT_CHAT,
    STAGES = 22, BOXSTER = 9, DUCK = 15, BOATS = 16, HISTORY = 128, UPDATE_RATE = 10, UPDATE_STEPS = FIELD_RATE / UPDATE_RATE
};

typedef struct
{
    uint32 seed, ticks;
    sint32 pos[2][3];
    uint8 pads[2][8];
} LOBBY_FRAME;

typedef struct
{
    char id[37], name[17];
    uint32 token, choice, slot, match;
} LOBBY_ID;

typedef struct
{
    NET_SESSION *session;
    const NET_SESSION_ROOM *room;
} LOBBY_LISTING;

typedef struct
{
    uint32 count;
    uint32 checks[HISTORY];
    uint8 changes[HISTORY][2][8];
} LOBBY_STATE;

static struct
{
    NET_SESSION *session, *lan, *directory;
    LOBBY_ID identity;
    uint64 create_deadline;
    uint32 returning;
    NET_SESSION_SETTINGS settings;
    uint32 match, loading, epoch, step, choice, cursor, edit, letter, text_serial;
    uint32 tokens[NET_SESSION_CAPACITY], boats[2];
    sint32 ready, owner, configured, trace, creating;
    uint16 previous, action;
    GAME_OPTIONS options;
    GAME_SELECTION selection;
    RACE_SELECTION race;
    PROFILE_SELECTION profile;
    char racers[2][17];
    char name[17], room[33], password[33], draft[33], joining[37], notice[49];
    LOBBY_STATE state;
    uint8 held[2][8];
    uint32 sending, generation, restored, pending_ack, published;
    NET_SESSION_INPUT wire;
} lobby;

sint32 lobby_catching_up, lobby_picking, lobby_visible, lobby_paused, lobby_leaving;

uint32 lobby_skin, lobby_buttons;

const char *lobby_racer_name(uint32 slot)
{
    return lobby.session && slot < 2 ? lobby.racers[slot] : NULL;
}

uint16 lobby_flags(uint32 idx, uint16 flags)
{
    if (!online_active || !lobby.session || idx >= 2)
        return flags;
    return lobby.boats[idx] == DUCK ? 4 : lobby.boats[idx] >= BOXSTER ? 8 : flags;
}

static uint32 lobby_model(uint32 choice)
{
    return choice < BOXSTER ? choice : choice == DUCK ? 0 : choice - BOXSTER;
}

static const char *lobby_boat_name(uint32 choice)
{
    return choice < BOXSTER ? text_boat_name(choice) : choice == DUCK ? "DUCK" : "BOXSTER";
}

static const char *const courses[] = {"MIAMI", "CANYON", "ALASKA", "WILD", "THE LOST", "LAVA"};

static void lobby_title(const char *title)
{
    text_menu_label(title, 40, 16, 302, strlen(title) > 14 ? 1 : 0, TEXT_NORMAL, 0);
}

static void lobby_line(uint16 y, sint32 selected, const char *format, ...)
{
    char line[64];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    text_menu_label(line, 256, y, 440, 1, selected ? TEXT_FOCUS : TEXT_DIM, 1);
}

static void lobby_footer(uint32 buttons, const char *action, const char *notice)
{
    lobby_buttons = buttons;
    if (notice && *notice)
    {
        lobby_buttons = LOBBY_NOTICE;
        text_menu_label(notice, 256, 216, 440, 2, TEXT_SELECTED, 1);
        return;
    }
    text_menu_label(buttons == LOBBY_CHAT ? "LEAVE" : "BACK", 75, 216, 65, 2, TEXT_NORMAL, 0);
    text_menu_label(action, 151, 216, 79, 2, TEXT_NORMAL, 0);
    if (buttons == LOBBY_CHAT)
        text_menu_label("CHAT", 241, 216, 80, 2, TEXT_NORMAL, 0);
    if (buttons == LOBBY_TYPE)
    {
        text_menu_label("DELETE", 241, 216, 75, 2, TEXT_NORMAL, 0);
        text_menu_label(lobby.edit == EDIT_CHAT ? "START  SEND" : "START  OK", 339, 216, 135, 2, TEXT_NORMAL, 0);
    }
}

static void lobby_notice(const char *text)
{
    snprintf(lobby.notice, sizeof(lobby.notice), "%.48s", text);
}

void lobby_poll(void)
{
    if (!lobby.session)
        return;
    net_session_poll(lobby.session);
    if (!online_active && !net_session_view(lobby.session)->admitted)
    {
        NET_SESSION *other = lobby.session == lobby.lan ? lobby.directory : lobby.lan;
        if (other)
            net_session_poll(other);
    }
}

void lobby_close(void)
{
    if (lobby.edit)
        xport_text_capture(0);
    if (lobby.session)
    {
        // Send LAN_EXIT before closing the transport so peers can elect immediately
        if (net_session_view(lobby.session)->admitted && net_session_leave(lobby.session) == NET_OK)
            lobby_poll();
        if (lobby.lan)
            net_session_close(lobby.lan);
        if (lobby.directory)
            net_session_close(lobby.directory);
    }
    memset(&lobby, 0, sizeof(lobby));
    lobby_visible = lobby_picking = lobby_skin = lobby_buttons = 0;
}

#ifdef AP_WEB
#include <emscripten.h>

EM_JS(int, lobby_web_trace, (void), {
    return location.hostname === "127.0.0.1" && new URLSearchParams(location.search).has("netTrace");
});

EM_JS(void, lobby_web_identity, (void *data, int size, int save), {
    try {
        const key = "RapidRacer.room.3";
        if (save) {
            localStorage.setItem(key, btoa(String.fromCharCode(...HEAPU8.subarray(data, data + size))));
        } else {
            const bytes = atob(localStorage.getItem(key) || "");
            if (bytes.length === size)
                for (let i = 0; i < size; ++i) HEAPU8[data + i] = bytes.charCodeAt(i);
        }
    } catch (e) {}
});
#else
static FILE *lobby_identity_file(const char *mode)
{
    const char *dir = getenv("LOCALAPPDATA");
    char path[512];
    if (!dir)
        return NULL;
    const char *suffix = "";
#ifdef _DEBUG
    if (getenv("RR_NET_TRACE"))
        suffix = getenv("RR_TEST_GUEST") ? "-test2" : "-test1";
#endif
    if (snprintf(path, sizeof(path), "%s\\RapidRacer%s.room", dir, suffix) >= (int)sizeof(path))
        return NULL;
    return fopen(path, mode);
}
#endif

static void lobby_remember(const NET_SESSION_VIEW *view)
{
    LOBBY_ID id = {0};
    memcpy(id.id, view->room.directory.id, sizeof(id.id));
    memcpy(id.name, lobby.name, sizeof(id.name));
    id.token = view->token;
    id.choice = lobby.choice;
    id.slot = online_slot;
    id.match = lobby.match;
    if (!memcmp(&lobby.identity, &id, sizeof(id)))
        return;
    lobby.identity = id;
#ifdef AP_WEB
    lobby_web_identity(&id, sizeof(id), 1);
#else
    FILE *file = lobby_identity_file("wb");
    if (file)
    {
        fwrite(&id, sizeof(id), 1, file);
        fclose(file);
    }
#endif
}

static uint32 lobby_token(const char *id)
{
    return !strcmp(id, lobby.identity.id) ? lobby.identity.token : 0;
}

static uint32 lobby_record(const uint8 *data, uint32 size, uint32 offset, uint32 ordinal, uint32 *key)
{
    (void)data;
    *key = ordinal;
    if (size != sizeof(LOBBY_STATE))
        return size - offset;
    // Contiguous checks share one patch instead of one record per simulated step
    if (!offset)
        return offsetof(LOBBY_STATE, changes);
    return size - offset;
}

static void lobby_open(void)
{
    static const NET_SESSION_CONFIG config = {
        "rr", "RRRM", "RRPK", "RRLN", 5, STAGES, BOATS, 0x52524C4E, 37844, xport_frame, 0, 1, NET_SESSION_SPARSE
    };
    const char *endpoint = "https://xport-net.xproger.workers.dev";
#ifdef _DEBUG
    if (getenv("RR_NET_ENDPOINT"))
        endpoint = getenv("RR_NET_ENDPOINT");
#endif
#ifndef AP_WEB
    lobby.lan = net_session_open(&config, "lan");
#endif
    if (*endpoint && strcmp(endpoint, "lan"))
        lobby.directory = net_session_open(&config, endpoint);
    net_session_events(lobby.lan, lobby_record);
    net_session_events(lobby.directory, lobby_record);
    lobby.session = lobby.lan ? lobby.lan : lobby.directory;
    if (!lobby.session)
        return;
    LOBBY_ID id = {0};
#ifdef AP_WEB
    lobby_web_identity(&id, sizeof(id), 0);
#else
    FILE *file = lobby_identity_file("rb");
    if (file)
    {
        if (fread(&id, sizeof(id), 1, file) != 1)
            id.token = 0;
        fclose(file);
    }
#endif
    if (id.token && !id.id[36] && !id.name[16] && id.choice < BOATS && id.slot < 2)
        lobby.identity = id;
    save_suspend();
    lobby.options = game_options;
    lobby.selection = game_selection;
    lobby.race = race_selection;
    lobby.profile = profile_selection;
    lobby_visible = 1;
    net_session_defaults(&lobby.settings);
    lobby.settings.maximum = 2;
    lobby.settings.score_limit = name_reels.code & 65535;
    lobby.settings.minutes = (name_reels.code >> 16) & 15;
    lobby.settings.join_in_progress = 0;
    snprintf(lobby.name, sizeof(lobby.name), "RACER");
    snprintf(lobby.room, sizeof(lobby.room), "RAPID RACER");
#if defined(_DEBUG) || defined(AP_WEB)
#ifdef AP_WEB
    lobby.trace = lobby_web_trace();
#else
    lobby.trace = getenv("RR_NET_TRACE") != NULL;
#endif
    if (lobby.trace)
    {
        fprintf(stderr, "LOBBY OPEN\n");
        fflush(stderr);
    }
#endif
}

static void lobby_edit(uint32 edit)
{
    lobby.edit = edit;
    lobby.action = 0;
    lobby.draft[0] = 0;
    lobby.letter = 0;
    lobby.text_serial = xport_text.serial;
    xport_text_capture(edit != EDIT_NONE);
}

static void lobby_select(sint32 ready)
{
    if (net_session_select(lobby.session, lobby.choice, lobby.name, ready) == NET_OK)
        lobby.ready = ready;
    else
        lobby_notice("CANNOT CHANGE SELECTION");
}

// Collect text from every host poll between fixed menu updates
void lobby_text_poll(void)
{
    if (!lobby.edit || lobby.action)
        return;
    uint32 limit = lobby.edit == EDIT_NAME ? 16 : 32;
    size_t len = strlen(lobby.draft);
    if (lobby.text_serial != xport_text.serial)
    {
        lobby.text_serial = xport_text.serial;
        for (uint32 idx = 0; idx <= XPORT_TEXT_LIMIT; ++idx)
        {
            uint8 ch = xport_text.text[idx];
            len = len > xport_text.erase[idx] ? len - xport_text.erase[idx] : 0;
            if (!ch)
                break;
            if (ch >= 32 && ch <= 126 && len < limit)
                lobby.draft[len++] = ch;
        }
        if (xport_text.action == XPORT_TEXT_ACCEPT)
            lobby.action |= PADstart;
        if (xport_text.action == XPORT_TEXT_CANCEL)
            lobby.action |= PADRright;
    }
    lobby.draft[len] = 0;
}

static void lobby_keyboard(uint16 pressed)
{
    static const char letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 ";
    static const char *titles[] = {"", "PLAYER NAME", "ROOM NAME", "PASSWORD", "ENTER PASSWORD", "MESSAGE"};
    uint32 limit = lobby.edit == EDIT_NAME ? 16 : 32;
    size_t len = strlen(lobby.draft);
    pressed |= lobby.action;
    if (pressed & PADLleft)
        lobby.letter = (lobby.letter + sizeof(letters) - 2) % (sizeof(letters) - 1);
    if (pressed & PADLright)
        lobby.letter = (lobby.letter + 1) % (sizeof(letters) - 1);
    if ((pressed & PADRdown) && len < limit)
        lobby.draft[len++] = letters[lobby.letter];
    if ((pressed & PADRleft) && len)
        --len;
    lobby.draft[len] = 0;
    lobby_title(titles[lobby.edit]);
    char value[34], count[16];
    memcpy(value, lobby.draft, len);
    if (lobby.edit == EDIT_PASSWORD || lobby.edit == EDIT_JOIN)
        memset(value, '#', len);
    if (len < limit && (!len || (xport_frame() / 20) % 2 == 0))
        value[len] = '-';
    else
        value[len] = 0;
    value[len + 1] = 0;
    if (len >= 16)
        text_menu_label(value + 16, 256, 84, 438, 1, TEXT_NORMAL, 1);
    value[16] = 0;
    text_menu_label(value, 256, 64, 438, 1, TEXT_NORMAL, 1);
    snprintf(count, sizeof(count), "%u OF %u", (uint32)len, limit);
    text_menu_label(count, 256, 106, 145, 2, TEXT_ACCENT, 1);
    for (sint32 i = -4; i <= 4; ++i)
    {
        sint32 n = sizeof(letters) - 1;
        char letter[] = {letters[((sint32)lobby.letter + n + i) % n], 0};
        const char *label = *letter == ' ' ? (i ? "-" : "SPACE") : letter;
        sint32 offset = i * 35 + (i < 0 ? -42 : i > 0 ? 42 : 0);
        text_menu_label(label, 256 + offset, 147 + abs(i) * 3, i ? 30 : 124,
                        i ? 1 : 0, i ? TEXT_ACCENT : TEXT_FOCUS, 1);
    }
    lobby_footer(LOBBY_TYPE, "SELECT", NULL);
    if (pressed & (PADRright | PADRup))
        lobby_edit(EDIT_NONE);
    else if (pressed & PADstart)
    {
        if (lobby.edit == EDIT_CHAT && len && net_session_chat(lobby.session, lobby.draft) != NET_OK)
            lobby_notice("WAIT BEFORE SENDING AGAIN");
        if (lobby.edit == EDIT_NAME && len)
            memcpy(lobby.name, lobby.draft, len + 1);
        if (lobby.edit == EDIT_ROOM && len)
            memcpy(lobby.room, lobby.draft, len + 1);
        if (lobby.edit == EDIT_PASSWORD)
            memcpy(lobby.password, lobby.draft, len + 1);
        if (lobby.edit == EDIT_JOIN && net_session_join(lobby.session, lobby.joining, lobby.draft, lobby_token(lobby.joining)) != NET_OK)
            lobby_notice("CANNOT JOIN");
        lobby_edit(EDIT_NONE);
    }
}

static void lobby_move(uint16 pressed, uint32 count)
{
    if (pressed & PADLup)
        lobby.cursor += count - 1;
    if (pressed & PADLdown)
        ++lobby.cursor;
    lobby.cursor %= count;
}

static sint32 lobby_host(NET_SESSION *session)
{
    if (!session || net_session_create(session, lobby.room, lobby.password, &lobby.settings) != NET_OK)
        return 0;
    lobby.session = session;
    lobby.create_deadline = session == lobby.directory && lobby.lan ? xport_timer_get() + 4000000 : 0;
    return 1;
}

static void lobby_create(const NET_SESSION_VIEW *view, uint16 pressed)
{
    if (lobby.create_deadline && (*view->error || xport_timer_get() >= lobby.create_deadline))
    {
        lobby.create_deadline = 0;
        net_session_leave(lobby.directory);
        if (!lobby_host(lobby.lan))
            lobby_notice("CANNOT CREATE SERVER");
        return;
    }
    lobby_move(pressed, 3);
    lobby_title("CREATE SERVER");
    lobby_line(65, lobby.cursor == 0, "ROOM NAME");
    text_menu_label(lobby.room, 256, 85, 430, 2, TEXT_NORMAL, 1);
    lobby_line(113, lobby.cursor == 1, "PASSWORD");
    text_menu_label(*lobby.password ? "ON" : "OFF", 256, 133, 100, 2, TEXT_NORMAL, 1);
    lobby_line(167, lobby.cursor == 2, "CREATE");
    if (view->busy || !(pressed & PADRdown))
        return;
    if (lobby.cursor != 2)
        lobby_edit(lobby.cursor ? EDIT_PASSWORD : EDIT_ROOM);
    else
    {
        sint32 use_directory = !lobby.lan || net_session_directory_ready(lobby.directory);
        if (!(use_directory && lobby_host(lobby.directory)) && !lobby_host(lobby.lan))
            lobby_notice("CANNOT CREATE SERVER");
    }
}

static void lobby_browser(const NET_SESSION_VIEW *view, uint16 pressed)
{
    enum { FIRST_ROOM = 3, VISIBLE_ROOMS = 4 };
    LOBBY_LISTING rooms[2 * NET_SESSION_ROOMS];
    NET_SESSION *sources[] = {lobby.lan, lobby.directory};
    uint32 count = 0;
    for (uint32 src = 0; src < 2; ++src)
    {
        if (!sources[src])
            continue;
        const NET_SESSION_VIEW *list = net_session_view(sources[src]);
        for (uint32 idx = 0; idx < list->room_count; ++idx)
        {
            const NET_SESSION_ROOM *room = &list->rooms[idx];
            uint32 i = 0;
            while (i < count && strcmp(rooms[i].room->directory.id, room->directory.id))
                ++i;
            if (i == count)
                rooms[count++] = (LOBBY_LISTING){sources[src], room};
        }
    }
#if defined(_DEBUG) || defined(AP_WEB)
    if (lobby.trace && (pressed || !(xport_frame() % 25)))
        fprintf(stderr, "BROWSER rooms %u %s\n", count, lobby.directory ? net_session_view(lobby.directory)->error : "");
#endif
    lobby_move(pressed, count + FIRST_ROOM);
    lobby_title("MULTIPLAYER");
    lobby_line(52, lobby.cursor == 0, "CREATE SERVER");
    lobby_line(73, lobby.cursor == 1, "REFRESH");
    lobby_line(94, lobby.cursor == 2, "PLAYER   %.16s", lobby.name);
    uint32 first = lobby.cursor >= FIRST_ROOM + VISIBLE_ROOMS ? lobby.cursor - FIRST_ROOM - VISIBLE_ROOMS + 1 : 0;
    if (count)
    {
        text_menu_label("ROOM", 42, 119, 147, 2, TEXT_ACCENT, 0);
        text_menu_label("COURSE", 201, 119, 104, 2, TEXT_ACCENT, 0);
        text_menu_label("PLAYERS", 338, 119, 75, 2, TEXT_ACCENT, 1);
        text_menu_label("STATUS", 389, 119, 85, 2, TEXT_ACCENT, 0);
    }
    for (uint32 idx = first; idx < first + VISIBLE_ROOMS && idx < count; ++idx)
    {
        const NET_ROOM_INFO *room = &rooms[idx].room->directory;
        uint32 stage = rooms[idx].room->settings.stage;
        uint16 y = 137 + 17 * (idx - first);
        uint8 tone = lobby.cursor == idx + FIRST_ROOM ? TEXT_FOCUS : TEXT_NORMAL;
        const char *status = room->players >= 2 ? "FULL" : lobby_token(room->id) ? "REJOIN" :
                             room->playing ? "RACING" : room->protected_room ? "LOCKED" : "OPEN";
        char players[16];
        snprintf(players, sizeof(players), "%u OF 2", room->players);
        text_menu_label(room->name, 42, y, 148, 2, tone, 0);
        text_menu_label(stage < 18 ? courses[stage % 6] : "FRACTAL", 201, y, 101, 2, tone, 0);
        text_menu_label(players, 338, y, 75, 2, tone, 1);
        text_menu_label(status, 389, y, 85, 2, tone, 0);
    }
    if (!count)
        text_menu_label("NO ROOMS FOUND", 256, 152, 410, 2, TEXT_NORMAL, 1);
    if (view->busy || !(pressed & PADRdown))
        return;
    if (!lobby.cursor)
        lobby.creating = 1;
    else if (lobby.cursor == 1)
    {
        if (lobby.lan)
            net_session_refresh(lobby.lan);
        if (lobby.directory)
            net_session_refresh(lobby.directory);
    }
    else if (lobby.cursor == 2)
        lobby_edit(EDIT_NAME);
    else
    {
        const LOBBY_LISTING *entry = &rooms[lobby.cursor - FIRST_ROOM];
        const NET_SESSION_ROOM *listed = entry->room;
        lobby.session = entry->session;
        const NET_ROOM_INFO *room = &listed->directory;
        if (!listed->compatible || room->maximum != 2)
            lobby_notice("INCOMPATIBLE ROOM");
        else if ((room->playing && !lobby_token(room->id)) || room->players >= 2)
            lobby_notice(room->playing ? "RACE IN PROGRESS" : "ROOM FULL");
        else if (room->protected_room)
        {
            memcpy(lobby.joining, room->id, sizeof(lobby.joining));
            lobby_edit(EDIT_JOIN);
        }
        else if (net_session_join(lobby.session, room->id, "", lobby_token(room->id)) != NET_OK)
            lobby_notice("CANNOT JOIN");
    }
}

static void lobby_course(const NET_SESSION_SETTINGS *settings)
{
    uint32 stage = settings->stage;
    menu_course_select = (MENU_COURSE_SELECT){0};
    profile_cur()->level = menu_course_select.level = stage / 6;
    profile_cur()->course = menu_course_select.course = stage < 18 ? stage % 6 : stage - 17;
    name_reels.code = settings->score_limit | (settings->minutes & 15) << 16;
}

static void lobby_pick(const NET_SESSION_VIEW *view, sint16 scr)
{
    lobby_select(0);
    lobby_picking = menu_state.phase = scr;
    menu_state.series_mode = 0;
    profile_selection.slot = 0;
    game_options.unlock_courses = 1;
    game_selection.mode = 0;
    game_selection.players = 2;
    game_selection.menu_variant = 1;
    profile_init_slot(0);
    menu_boat_select.player = 0;
    lobby_skin = lobby.choice < BOXSTER ? 0 : lobby.choice == DUCK ? 2 : 1;
    menu_boat_select.boat = lobby_model(lobby.choice);
    menu_cfg[5].selection = 0;
    lobby_course(&view->room.settings);
}

static void lobby_pick_input(const NET_SESSION_VIEW *view, uint16 pressed)
{
    sint32 boat = lobby_picking == 5;
    sint32 owner = view->token == view->room.directory.host;
    if (view->admitted && !view->room.directory.playing && (boat || owner))
    {
        if (lobby_picking == 21 && (pressed & (PADRup | PADRright)))
        {
            lobby_picking = menu_state.phase = 10;
            return;
        }
        if (lobby_picking == 10 && menu_course_select.level < 3 && !menu_course_select.phase && (pressed & PADRright))
        {
            lobby_picking = menu_state.phase = 21;
            return;
        }
        if (boat ? menu_boat_select.phase : menu_course_select.phase)
            return;
        if (boat && (pressed & (PADL1 | PADR1)))
        {
            lobby_skin = (lobby_skin + (pressed & PADR1 ? 1 : 2)) % 3;
            menu_boat_select.boat %= lobby_skin == 2 ? 1 : lobby_skin ? 6 : 9;
            menu_state.refresh = 1;
            return;
        }
        if (pressed & PADRdown)
        {
            if (boat)
            {
                lobby.choice = lobby_skin == 2 ? DUCK : (lobby_skin ? BOXSTER : 0) + menu_boat_select.boat;
            }
            else
            {
                uint32 level = menu_course_select.level;
                uint32 column = menu_course_select.course;
                if (level == 3 && (!name_check_reels() || column < 1 || column > 4))
                    return;
                lobby.settings = view->room.settings;
                lobby.settings.stage = level == 3 ? 17 + column : level * 6 + column;
                // Carry the five hexadecimal course digits in the two rule fields
                lobby.settings.score_limit = name_reels.code & 65535;
                lobby.settings.minutes = name_reels.code >> 16;
                if (net_session_configure(lobby.session, view->room.directory.name, NULL, &lobby.settings) != NET_OK)
                    lobby_notice("CANNOT CHANGE COURSE");
            }
        }
        else if (!(pressed & (PADRup | PADRright)))
            return;
        lobby_select(owner);
    }
    lobby_skin = lobby_picking = 0;
    menu_state.phase = 1;
}

static void lobby_launch(const NET_SESSION_VIEW *view)
{
    if (view->player_count != 2 || view->room.settings.stage >= STAGES)
        return;
    uint8 boats[2] = {0};
    uint32 occupied = 0;
    for (uint32 idx = 0; idx < 2; ++idx)
    {
        const NET_SESSION_PLAYER *player = &view->players[idx];
        uint32 slot = player->slot;
        if (lobby.returning && player->token == view->token && slot == NET_SESSION_CAPACITY && player->resume == 1)
            slot = lobby.identity.slot;
        if (slot >= 2 || player->choice >= BOATS || !player->ready)
            return;
        if (occupied & (1u << slot))
            return;
        occupied |= 1u << slot;
        lobby.tokens[slot] = player->token;
        snprintf(lobby.racers[slot], sizeof(lobby.racers[0]), "%.16s", player->name);
        lobby.boats[slot] = player->choice;
        boats[slot] = (uint8)lobby_model(player->choice);
        if (player->token == view->token)
            online_slot = slot;
    }
#if defined(_DEBUG) || defined(AP_WEB)
    if (lobby.trace)
    {
        fprintf(stderr, "LAUNCH %u choices %u %u\n", view->room.settings.stage, lobby.boats[0], lobby.boats[1]);
        fflush(stderr);
    }
#endif
    lobby.match = view->match;
    lobby.loading = 0;
    lobby.epoch = view->room.directory.epoch;
    lobby.step = lobby.published = 0;
    lobby.previous = PADstart;
    lobby_paused = lobby_leaving = 0;
    lobby_visible = 0;
    online_active = 1;
    game_options = (GAME_OPTIONS){.round_limit = 5, .players_only = 1};
    game_selection = (GAME_SELECTION){.menu_variant = 1, .players = 2, .event = 1};
    profile_selection = (PROFILE_SELECTION){0};
    race_selection = (RACE_SELECTION){0};
    memcpy(race_selection.boats, boats, sizeof(boats));
    name_reset_players();
    name_update_cheats();
    profile_init_slot(0);
    lobby_course(&view->room.settings);
    race_selection.special = menu_course_select.level == 3;
    if (race_selection.special)
        race_selection.resource = menu_course_select.course - 1;
    random_seed = view->seed;
    game_timing.ticks = 0;
    menu_state.running = 0;
    menu_state.exit_wait = 0;
    memset(&lobby.state, 0, sizeof(lobby.state));
    memset(lobby.held, 0, sizeof(lobby.held));
    lobby.sending = lobby.generation = lobby.restored = lobby.pending_ack = 0;
    lobby_catching_up = 0;
    lobby_remember(view);
    input_stop_vibration();
    input_init();
}

static void lobby_room(const NET_SESSION_VIEW *view, uint16 pressed)
{
    sint32 owner = view->token == view->room.directory.host;
    if (lobby.match && lobby.match == view->match && view->room.directory.playing)
    {
        if (view->finished)
            net_session_return(lobby.session, lobby.match, view->finished);
        lobby_line(104, 1, "RACE COMPLETE");
        return;
    }
    if (view->finished && lobby.match && lobby.match == view->match)
    {
        lobby_notice(view->standings.winner == online_slot ? "RACE COMPLETE   YOU WIN" : "RACE COMPLETE");
        lobby.match = 0;
        lobby_select(owner);
    }
    if (view->room.directory.playing && !view->match && owner)
    {
        lobby_notice("NO LIVE RACE TO RESTORE");
        net_session_leave(lobby.session);
        return;
    }
    if (!lobby.configured)
    {
        lobby.configured = 1;
        lobby.cursor = 0;
        sint32 known = lobby_token(view->room.directory.id) == view->token;
        lobby.returning = known && view->room.directory.playing && lobby.identity.match;
        lobby.choice = known ? lobby.identity.choice : owner ? 0 : 1;
        if (known)
            memcpy(lobby.name, lobby.identity.name, sizeof(lobby.name));
        lobby.owner = owner;
        lobby_select(owner || lobby.returning);
    }
    else if (!view->room.directory.playing && lobby.owner != owner)
    {
        lobby.owner = owner;
        lobby.cursor = 0;
        lobby_select(owner);
        pressed = 0;
    }
    if (!view->room.directory.playing)
        lobby_remember(view);
    if (view->room.directory.playing && view->match && view->seed && !view->finished)
    {
        for (uint32 idx = 0; idx < view->player_count; ++idx)
        {
            const NET_SESSION_PLAYER *p = &view->players[idx];
            if (p->token == view->token && p->resume < 0)
            {
                lobby_notice("CANNOT RESTORE RACE");
                net_session_leave(lobby.session);
                return;
            }
        }
        if (lobby.returning && (view->match != lobby.identity.match || owner))
        {
            lobby_notice("NO LIVE RACE TO RESTORE");
            net_session_leave(lobby.session);
            return;
        }
        if (owner && view->room.directory.players < 2)
        {
            lobby_notice("PLAYER LEFT BEFORE START");
            net_session_leave(lobby.session);
            return;
        }
        lobby_line(104, 1, "LOADING COURSE");
        if (lobby.loading != view->match)
        {
            lobby.loading = view->match;
            return;
        }
        lobby_launch(view);
        return;
    }
    static const char *variants[] = {"DAY", "NIGHT", "MIRROR"};
    uint32 stage = view->room.settings.stage;
    uint32 count = owner ? 3 : 2;
    lobby_move(pressed, count);
    lobby_title(view->room.directory.name);
    char course[48];
    if (stage < 18)
        snprintf(course, sizeof(course), "%s   %s", courses[stage % 6], variants[stage / 6]);
    else
        snprintf(course, sizeof(course), "FRACTAL %u   %05X", stage - 17, view->room.settings.score_limit | (view->room.settings.minutes & 15) << 16);
    text_menu_label(course, 256, 44, 420, 2, TEXT_ACCENT, 1);
    for (uint32 idx = 0; idx < view->player_count && idx < 2; ++idx)
    {
        const NET_SESSION_PLAYER *p = &view->players[idx];
        uint16 x = 145 + idx * 222;
        const char *role = p->token == view->room.directory.host ? "HOST" : p->ready ? "READY" : "WAIT";
        char status[32];
        snprintf(status, sizeof(status), "%s   %s", p->token == view->token ? "YOU" : "RIVAL", role);
        text_menu_label(p->name, x, 62, 208, 1, p->token == view->token ? TEXT_SELECTED : TEXT_NORMAL, 1);
        text_menu_label(p->choice < BOATS ? lobby_boat_name(p->choice) : "", x, 80, 208, 2, TEXT_NORMAL, 1);
        text_menu_label(status, x, 94, 208, 2, TEXT_ACCENT, 1);
    }
    if (view->player_count == 1)
        text_menu_label("WAITING FOR PLAYER 2", 367, 80, 212, 2, TEXT_NORMAL, 1);
    lobby_line(112, lobby.cursor == 0, "CHOOSE BOAT");
    if (owner)
    {
        lobby_line(132, lobby.cursor == 1, "CHOOSE COURSE");
        lobby_line(152, lobby.cursor == 2, "START GAME");
    }
    else
        lobby_line(132, lobby.cursor == 1, lobby.ready ? "CANCEL READY" : "READY");
    for (uint32 idx = 0; idx < view->chat_count && idx < 2; ++idx)
    {
        const NET_SESSION_CHAT *chat = &view->chat[view->chat_count - 1 - idx];
        uint16 y = 193 - idx * 15;
        text_menu_label(chat->name, 42, y, 96, 2, TEXT_SELECTED, 0);
        text_menu_label(chat->text, 147, y, 330, 2, TEXT_NORMAL, 0);
    }
    if (view->starting || view->room.directory.playing)
        return;
    if (pressed & PADRleft)
        lobby_edit(EDIT_CHAT);
    else if (pressed & PADRdown)
    {
        if (!owner && lobby.cursor == 1)
            lobby_select(!lobby.ready);
        else if (owner && lobby.cursor == 2)
            pressed |= PADstart;
        else
            lobby_pick(view, lobby.cursor == 0 ? 5 : 10);
    }
    if (owner && (pressed & PADstart))
    {
        if (view->player_count != 2 || !net_session_can_start(lobby.session) || net_session_start(lobby.session) != NET_OK)
            lobby_notice("WAITING FOR PLAYER 2");
    }
}

sint32 lobby_menu(uint16 pressed)
{
    lobby_buttons = LOBBY_SELECT;
    if (!lobby.session)
    {
        lobby_open();
        if (!lobby.session)
            return 0;
    }
    lobby_poll();
    const NET_SESSION_VIEW *view = net_session_view(lobby.session);
#if defined(_DEBUG) || defined(AP_WEB)
    if (lobby.trace && (pressed || view->starting || !(xport_frame() % 25)))
    {
        fprintf(stderr, "LOBBY %u rooms %u players %u ready %d chat %u stage %u match %u %s %s\n", lobby.cursor, view->room_count,
                view->player_count, lobby.ready, view->chat_count, view->room.settings.stage, view->match, view->error, lobby.notice);
        fflush(stderr);
    }
#endif
    if (pressed)
    {
        menu_state.sound = pressed & (PADRup | PADRright) ? 2 : pressed & (PADLup | PADLdown | PADLleft | PADLright) ? 0 : 1;
        lobby.notice[0] = 0;
    }
    if (lobby_picking)
    {
#if defined(_DEBUG) || defined(AP_WEB)
        if (lobby.trace && (pressed || !(xport_frame() % 25)))
        {
            fprintf(stderr, "PICK %d boat %d level %d course %d phase %d key %x scr %d\n", lobby_picking, menu_boat_select.boat, menu_course_select.level, menu_course_select.course, lobby_picking == 5 ? menu_boat_select.phase : menu_course_select.phase, pressed, menu_state.scr);
            fflush(stderr);
        }
#endif
        lobby_pick_input(view, pressed);
        return 1;
    }
    if (lobby.edit && view->room.directory.playing && !view->finished)
        lobby_edit(EDIT_NONE);
    if (lobby.edit)
    {
        lobby_keyboard(pressed);
        return 1;
    }
    if (view->admitted)
    {
        lobby.creating = 0;
        lobby.create_deadline = 0;
    }
    if (pressed & (PADRup | PADRright))
    {
        if (lobby.creating)
        {
            if (view->busy)
                net_session_leave(lobby.session);
            lobby.creating = 0;
            lobby.create_deadline = 0;
            lobby.cursor = 0;
            pressed = 0;
        }
        else if (view->admitted)
        {
            net_session_leave(lobby.session);
            lobby.configured = lobby.ready = 0;
            lobby_line(112, 1, "LEAVING ROOM");
            return 1;
        }
        else
        {
            game_options = lobby.options;
            game_selection = lobby.selection;
            profile_selection = lobby.profile;
            race_selection = lobby.race;
            save_resume();
            lobby_close();
            return 0;
        }
    }
    if (view->admitted)
        lobby_room(view, pressed);
    else
    {
        lobby.ready = lobby.configured = 0;
        lobby.match = lobby.loading = lobby.returning = 0;
        if (lobby.creating)
            lobby_create(view, pressed);
        else
            lobby_browser(view, pressed);
    }
    const char *notice = *lobby.notice ? lobby.notice : *view->error ? view->error : view->busy ? "CONNECTING" : NULL;
    sint32 edit = !view->admitted && (lobby.creating ? lobby.cursor < 2 : lobby.cursor == 2);
    sint32 join = !view->admitted && !lobby.creating && lobby.cursor >= 3;
    lobby_footer(view->admitted ? LOBBY_CHAT : LOBBY_SELECT, edit ? "EDIT" : join ? "JOIN" : "SELECT", notice);
    return 1;
}

static void lobby_encode(uint8 *packet, const NET_SESSION_INPUT *command)
{
    packet[0] = 0;
    packet[1] = command->type == 3 ? 0x73 : 0x41;
    packet[2] = (uint8)~command->buttons;
    packet[3] = (uint8)~(command->buttons >> 8);
    memcpy(packet + 4, &command->axes, 4);
}

static void lobby_state(LOBBY_FRAME *frame)
{
    frame->seed = random_seed;
    frame->ticks = game_timing.ticks;
    for (uint32 idx = 0; idx < 2; ++idx)
    {
        const BOAT *boat = boat_players[idx];
        frame->pos[idx][0] = boat->pos.x;
        frame->pos[idx][1] = boat->pos.y;
        frame->pos[idx][2] = boat->pos.z;
    }
}

static sint32 lobby_wait(const NET_SESSION_VIEW *view, uint64 start, uint64 *next, sint32 loading)
{
    online_wait(0);
    lobby_poll();
    uint64 now = xport_timer_get();
    uint32 limit = loading ? 30 : lobby.session == lobby.directory ? 115 : 20;
    uint32 elapsed = (uint32)((now - start) / 1000000);
    if (xport_isquit() || !view->admitted || view->match != lobby.match || !view->room.directory.playing || view->finished ||
        (loading && !view->prepared && view->room.directory.players < 2) || elapsed >= limit)
    {
        lobby_notice("CONNECTION LOST");
        lobby_leaving = 1;
        return 0;
    }
    if (now >= start + 500000)
    {
        if (PadRead(0) & PADRright)
        {
            lobby_leaving = 1;
            return 0;
        }
        if (now >= *next)
        {
            hud_network_wait(loading, limit - elapsed);
            *next = now + 100000;
        }
    }
    return 1;
}

static void lobby_resume(const NET_SESSION_VIEW *view)
{
    uint32 slot = online_slot ^ 1;
    for (uint32 idx = 0; idx < view->player_count; ++idx)
    {
        const NET_SESSION_PLAYER *p = &view->players[idx];
        if (p->slot != NET_SESSION_CAPACITY || !p->ready)
            continue;
        uint32 generation = net_session_connection(lobby.session, p->token);
        sint32 accept = generation && p->token == lobby.tokens[slot] && p->choice == lobby.boats[slot];
        net_session_resume_decision(lobby.session, p->token, accept);
        if (accept && net_session_player_loaded(lobby.session, p->token) && net_session_assign_slot(lobby.session, p->token, slot) == NET_OK)
        {
            lobby.sending = p->token;
            lobby.generation = generation;
            memset(lobby.state.changes, 0, sizeof(lobby.state.changes));
            memset(lobby.state.checks, 0, sizeof(lobby.state.checks));
        }
    }
}

typedef struct
{
    uint32 count, token, generation, epoch, match, slot;
} LOBBY_SNAPSHOT;

static uint32 lobby_write(uint8 *data, uint32 size)
{
    LOBBY_SNAPSHOT snapshot = {lobby.state.count, lobby.sending, lobby.generation, lobby.epoch, lobby.match, online_slot ^ 1};
    memcpy(data, &snapshot, sizeof(snapshot));
    online_world_capture(data + sizeof(snapshot));
    return size;
}

void lobby_commit(void)
{
    NET_SESSION *session = lobby.session;
    if (!session)
        return;
    net_session_flush(session);
    // Only completed simulation steps qualify for host recovery
    if (lobby.pending_ack)
    {
        net_session_state_applied(session, lobby.pending_ack);
        lobby.pending_ack = 0;
    }
    if (!lobby.sending)
        return;
    const NET_SESSION_VIEW *view = net_session_view(session);
    uint64 deadline = xport_timer_get() + 5000000;
    sint32 sent = 0;
    while (!xport_isquit() && xport_timer_get() < deadline)
    {
        lobby_poll();
        if (!view->admitted || view->match != lobby.match || view->finished || view->room.directory.epoch != lobby.epoch ||
            net_session_connection(session, lobby.sending) != lobby.generation)
            break;
        if (!sent && (view->loaded & (1u << (online_slot ^ 1))))
        {
            uint32 size = sizeof(LOBBY_SNAPSHOT) + online_world_size();
            if (net_session_state_capture(session, lobby.match, lobby.step, size, lobby_write) != NET_OK)
                break;
            sent = 1;
            if (lobby.trace)
                fprintf(stderr, "SNAPSHOT %u size %u\n", lobby.state.count, size);
        }
        if (sent && net_session_checkpoint_ack(session, lobby.sending, lobby.match) == lobby.step)
            break;
        online_wait(0);
    }
    lobby.sending = 0;
    memset(lobby.held, 0, sizeof(lobby.held));
    game_sync_frame();
}

sint32 lobby_restore(void)
{
    if (!lobby.session || !lobby.returning)
        return 0;
    NET_SESSION *session = lobby.session;
    const NET_SESSION_VIEW *view = net_session_view(session);
    uint64 start = xport_timer_get(), next = start;
    if (net_session_loaded(session, lobby.match) == NET_OK)
    {
        while (lobby_wait(view, start, &next, 1))
        {
            NET_SESSION_STATE state;
            if (view->room.directory.epoch != lobby.epoch || view->room.directory.host == view->token)
                break;
            if (!view->prepared || !(view->loaded & (1u << online_slot)) || net_session_state_read(session, lobby.match, &state) != NET_OK)
                continue;
            LOBBY_SNAPSHOT snapshot;
            if (!state.tick || state.size != sizeof(snapshot) + online_world_size())
                continue;
            memcpy(&snapshot, state.data, sizeof(snapshot));
            if (!snapshot.count || snapshot.token != view->token || snapshot.slot != online_slot || snapshot.match != lobby.match ||
                snapshot.epoch != lobby.epoch || !snapshot.generation || snapshot.generation != net_session_connection(session, view->token) ||
                !online_world_apply(state.data + sizeof(snapshot), state.size - sizeof(snapshot)))
                break;
            lobby.state.count = snapshot.count;
            lobby.restored = state.tick;
            lobby.returning = 0;
            lobby.previous = PADstart;
            net_session_state_applied(session, state.tick);
            if (lobby.trace)
                fprintf(stderr, "SYNC %u slot %u\n", snapshot.count, online_slot);
            return 1;
        }
    }
    lobby_notice("NO LIVE RACE TO RESTORE");
    lobby_leaving = 1;
    return 0;
}

// Check the pre-step race state and both accepted controls in their original order
static uint32 lobby_checksum(const LOBBY_FRAME *frame)
{
    uint32 hash = 2166136261u;
    const uint8 *bytes = (const uint8 *)frame;
    for (uint32 i = 0; i < sizeof(*frame); ++i)
        hash = (hash ^ bytes[i]) * 16777619u;
    return hash;
}

static void lobby_accept(const LOBBY_FRAME *frame)
{
    uint32 idx = lobby.state.count++ % HISTORY;
    lobby.state.checks[idx] = lobby_checksum(frame);
    for (uint32 i = 0; i < 2; ++i)
    {
        uint8 *change = lobby.state.changes[idx][i];
        if (memcmp(lobby.held[i], frame->pads[i], 8))
        {
            memcpy(change, frame->pads[i], 8);
            memcpy(lobby.held[i], change, 8);
        }
        else
            memset(change, 0, 8);
    }
}

static sint32 lobby_receive(const NET_SESSION_STATE *state, LOBBY_FRAME *frame)
{
    uint32 count;
    if (state->size != sizeof(LOBBY_STATE))
        return -1;
    memcpy(&count, state->data, sizeof(count));
    uint32 idx = lobby.state.count;
    if (count <= idx)
        return 0;
    if (count - idx > HISTORY)
        return -1;
    uint32 slot = idx % HISTORY;
    uint32 check;
    memcpy(&check, state->data + offsetof(LOBBY_STATE, checks) + slot * sizeof(check), sizeof(check));
    const uint8 *changes = state->data + offsetof(LOBBY_STATE, changes) + slot * sizeof(frame->pads);
    for (uint32 i = 0; i < 2; ++i)
    {
        const uint8 *pad = changes + i * 8;
        if (!pad[1])
            pad = lobby.held[i];
        if (pad[0] || (pad[1] != 0x41 && pad[1] != 0x73))
            return -1;
        memcpy(frame->pads[i], pad, 8);
    }
    if (check != lobby_checksum(frame))
        return -1;
    // Render normally inside one update window and acknowledge only its final step
    lobby_catching_up = count - idx > UPDATE_STEPS;
    lobby.pending_ack = count == idx + 1 ? state->tick : 0;
    return 1;
}

static sint32 lobby_publish(uint32 tick)
{
    if (tick != lobby.published)
    {
        if (net_session_state_publish(lobby.session, lobby.match, tick, (const uint8 *)&lobby.state, sizeof(lobby.state)) != NET_OK)
            return 0;
        lobby.published = tick;
    }
    return 1;
}

void lobby_exchange(uint8 *first, uint8 *second)
{
    NET_SESSION *session = lobby.session;
    const NET_SESSION_VIEW *view = net_session_view(session);
    uint64 start = xport_timer_get(), next = start;
    if (!lobby.state.count)
    {
#if defined(_DEBUG) || defined(AP_WEB)
        if (lobby.trace)
        {
            fprintf(stderr, "LOADED %d variant %d\n", race_cfg.course, race_cfg.variant);
            fflush(stderr);
        }
#endif
        if (net_session_loaded(session, lobby.match) != NET_OK)
        {
            lobby_notice("ROOM CLOSED");
            lobby_leaving = 1;
            return;
        }
        while (!view->prepared)
        {
            if (!lobby_wait(view, start, &next, 1))
                return;
        }
        start = xport_timer_get();
    }
    NET_SESSION_INPUT input = {0};
    input.buttons = input.raw_buttons = (uint16)~(first[2] | first[3] << 8);
    uint16 buttons = (uint16)(input.buttons >> 8 | input.buttons << 8);
    uint16 pressed = buttons & ~lobby.previous;
    lobby.previous = buttons;
    if (pressed & PADstart)
        lobby_paused = !lobby_paused;
    if (lobby_paused && (pressed & PADRright))
    {
        lobby_leaving = 1;
        return;
    }
    input.buttons = input.raw_buttons = lobby_paused ? 0 : input.buttons & ~(PADstart >> 8);
    input.type = first[1] == 0x73 ? 3 : 2;
    memcpy(&input.axes, first + 4, 4);
    if (lobby_paused)
        input.axes = 0x80808080;
    NET_SESSION_FRAME applied;
    LOBBY_FRAME frame = {0};
    lobby_state(&frame);
    for (;;)
    {
        lobby_poll();
        if (!view->admitted || view->match != lobby.match || !view->room.directory.playing || view->finished)
        {
            lobby_leaving = 1;
            if (!view->finished)
                lobby_notice("ROOM CLOSED");
            return;
        }
        if (net_session_handoff_wait(session, xport_frame()))
        {
            if (!lobby_wait(view, start, &next, 0))
                return;
            continue;
        }
        if (view->room.directory.epoch != lobby.epoch)
        {
            if (lobby.trace)
                fprintf(stderr, "EPOCH %u owner %d count %u\n", view->room.directory.epoch, view->token == view->room.directory.host, lobby.state.count);
            lobby.epoch = view->room.directory.epoch;
            lobby.step = lobby.restored = lobby.published = 0;
            memset(lobby.held, 0, sizeof(lobby.held));
            lobby.sending = 0;
        }
        // The new authority may announce its epoch before publishing the loaded slots
        if (!view->prepared || !(view->loaded & (1u << online_slot)))
        {
            if (!lobby_wait(view, start, &next, 0))
                return;
            continue;
        }
        lobby_catching_up = 0;
        sint32 owner = view->room.directory.host == view->token;
        uint32 tick = lobby.step + 1;
        if (owner)
            lobby_resume(view);
        // Button edges never shift the periodic update schedule
        sint32 periodic = tick % UPDATE_STEPS == 0;
        NET_SESSION_INPUT wire = input;
        if (tick > 1 && !periodic && input.buttons == lobby.wire.buttons && input.type == lobby.wire.type)
            wire.axes = lobby.wire.axes;
        if (net_session_step(session, lobby.match, tick, &wire, &applied) != NET_OK)
        {
            if (lobby.trace)
                fprintf(stderr, "STEP FAILED tick %u loaded %u slot %u prepared %d\n", tick, view->loaded, online_slot, view->prepared);
            lobby_notice("RACE CONNECTION LOST");
            lobby_leaving = 1;
            return;
        }
        lobby.wire = wire;
        if (owner)
        {
            sint32 urgent = tick == 1;
            for (uint32 idx = 0; idx < 2; ++idx)
            {
                lobby_encode(frame.pads[idx], &applied.commands[idx]);
                if (memcmp(frame.pads[idx], lobby.held[idx], 4))
                    urgent = 1;
            }
            lobby_accept(&frame);
            if (!lobby.sending && (periodic || urgent) && !lobby_publish(tick))
            {
                lobby_notice("CANNOT SYNC RACE");
                lobby_leaving = 1;
                return;
            }
            lobby_poll();
        }
        else
        {
            for (;;)
            {
                NET_SESSION_STATE state;
                if (net_session_state_read(session, lobby.match, &state) == NET_OK && state.tick > lobby.restored)
                {
                    sint32 result = lobby_receive(&state, &frame);
                    if (result > 0)
                        break;
                    if (result < 0)
                    {
                        lobby_notice("RACE SYNC FAILED");
                        lobby_leaving = 1;
                        return;
                    }
                }
                if (!lobby_wait(view, start, &next, 0))
                    return;
                if (lobby.epoch != view->room.directory.epoch)
                    break;
            }
            if (lobby.epoch != view->room.directory.epoch)
                continue;
            lobby_accept(&frame);
        }
        lobby.step = tick;
        break;
    }
    memcpy(first, frame.pads[0], 8);
    memcpy(second, frame.pads[1], 8);
#if defined(_DEBUG) || defined(AP_WEB)
    if (lobby.trace && lobby.step && lobby.step % 200 == 0)
    {
        NET_STATS stats;
        if (net_session_peer_stats(session, lobby.tokens[online_slot ^ 1], &stats) == NET_OK)
            fprintf(stderr, "ROUTE relay=%d sent=%llu received=%llu\n", stats.relay, stats.sent_bytes, stats.received_bytes);
    }
    if (lobby.trace && lobby.step && lobby.step % 50 == 0)
        fprintf(stderr, "VIEW %u %s\n", online_slot, xport_hd ? "HD" : "OG");
    if (lobby.trace && lobby.step && lobby.step % 10 == 0)
    {
        fprintf(stderr, "ROOM %u ticks %u pos %d %d buttons %02x %02x\n", lobby.step, frame.ticks, frame.pos[0][0], frame.pos[1][0], first[3], second[3]);
        fflush(stderr);
    }
#endif
}

void lobby_finish(void)
{
    if (!lobby.session || !online_active)
        return;
    const NET_SESSION_VIEW *view = net_session_view(lobby.session);
    if (lobby_leaving && !view->finished)
    {
        net_session_leave(lobby.session);
        lobby_poll();
        lobby.configured = 0;
    }
    else if (!view->finished && view->token == view->room.directory.host)
    {
        NET_SESSION_STANDINGS standings = {0};
        standings.elapsed = lobby.step;
        standings.winner = boat_players[1]->menu.rank < boat_players[0]->menu.rank;
        for (uint32 idx = 0; idx < 2; ++idx)
        {
            standings.choices[idx] = lobby.boats[idx];
            standings.scores[idx] = boat_players[idx]->menu.rank;
        }
        if (!lobby_publish(lobby.step) || net_session_finish(lobby.session, lobby.match, lobby.step, lobby.tokens, &standings) != NET_OK)
        {
            lobby_notice("CANNOT CONFIRM RESULTS");
            net_session_leave(lobby.session);
            lobby.configured = 0;
        }
    }
    lobby_paused = lobby_leaving = lobby.ready = 0;
    online_active = lobby_catching_up = 0;
    lobby_visible = 1;
    game_selection.ready = 0;
    input_stop_vibration();
    input_init();
}
#endif
