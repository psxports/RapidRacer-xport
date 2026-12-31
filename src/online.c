#include "online.h"

#if RR_LAN && defined(AP_WEB)
#include "game.h"
#include <emscripten.h>

sint32 online_active;
uint32 online_slot;

void online_run(void)
{
    game_start();
}

void online_close(void)
{
    lobby_close();
}

void online_wait(uint64 deadline)
{
    xport_poll();
    emscripten_sleep(1);
}

void online_exchange(uint8 *first, uint8 *second)
{
    lobby_exchange(first, second);
}
#elif RR_LAN
#include "net.h"
#include "game.h"
#include "boat.h"
#include "menu.h"
#include "utils.h"
#include <corecrt_startup.h>
#include <setjmp.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

sint32 online_active;
uint32 online_slot;

static NET_LAN *lan;
static NET_PEER *peer;
static jmp_buf online_exit;
static uint32 serial;
#ifdef _DEBUG
static sint32 trace_enabled;
#endif
static const char signature[] = "RR-2P-3";
static uint8 signal_data[NET_LAN_MESSAGE_LIMIT];

typedef struct
{
    uint32 serial, seed, ticks, menu_frame;
    uint32 players, course;
    sint32 pos[2][3];
    sint16 scr, selection;
    uint8 packet[8];
} ONLINE_FRAME;

void online_close(void)
{
    lobby_close();
    if (lan)
        net_lan_close(lan);
    if (peer)
        net_destroy(peer);
    lan = NULL;
    peer = NULL;
}

void online_error(const char *message)
{
    online_close();
    xport_set_exit_code(1);
    fprintf(stderr, "%s\n", message);
    fflush(stderr);
    xport_message_error("Rapid Racer LAN", message);
    longjmp(online_exit, 1);
}

static void online_disconnected(void)
{
    online_close();
    fprintf(stderr, "Player disconnected.\n");
    fflush(stderr);
    longjmp(online_exit, 1);
}

void online_wait(uint64 deadline)
{
    xport_poll();
    if (deadline && xport_isquit())
        online_disconnected();
    if (deadline && xport_timer_get() >= deadline)
        online_error("Timed out waiting for the other player.");
    Sleep(1);
}

static void online_title(const char *title)
{
    static const uint32 black[4] = {0};
    xport_present(black, 2, 2, 0, 0, 2, 2, title);
}

static sint32 online_poll(NET_EVENT *event, void *data, uint32 size)
{
    sint32 result = net_poll(peer, event, data, size);
    if (result < 0 || (result == NET_OK && (event->kind == NET_EVENT_ERROR || (event->kind == NET_EVENT_STATE && event->state >= NET_DISCONNECTED))))
        online_disconnected();
    return result;
}

static void online_connect(uint32 ip)
{
    uint32 id = 0;
    uint64 query = 0, deadline = xport_timer_get() + 120000000;
    lan = net_lan_open(0x52523250, 37843, !online_slot);
    if (!lan || (!online_slot && net_lan_publish(lan, signature, sizeof(signature)) != NET_OK))
        online_error("Cannot open Rapid Racer LAN on UDP port 37843.");
    online_title(online_slot ? "Rapid Racer LAN - searching for host" : "Rapid Racer LAN - waiting for player 2");

    for (;;)
    {
        if (online_slot && !id && xport_timer_get() >= query)
        {
            if (net_lan_query(lan, ip) != NET_OK)
                online_error("LAN discovery failed.");
            query = xport_timer_get() + 750000;
        }
        NET_LAN_EVENT event;
        sint32 result = net_lan_poll(lan, &event, signal_data, sizeof(signal_data));
        if (result < 0)
            online_error("LAN connection failed.");
        if (result == NET_OK)
        {
            if (event.kind == NET_LAN_ROOM && online_slot && !id && (!ip || ip == event.address.ip) &&
                event.size == sizeof(signature) && !memcmp(signal_data, signature, sizeof(signature)))
            {
                sint32 connection = net_lan_connect(lan, event.address);
                if (connection <= 0)
                    online_error("Cannot connect to host.");
                id = (uint32)connection;
                deadline = xport_timer_get() + 20000000;
            }
            else if (event.kind == NET_LAN_CONNECTED)
            {
                if (peer || (online_slot && event.connection != id))
                {
                    net_lan_disconnect(lan, event.connection);
                    continue;
                }
                id = event.connection;
                deadline = xport_timer_get() + 20000000;
                online_title("Rapid Racer LAN - connecting");
                NET_CONFIG ice = {0};
#ifdef _DEBUG
                NET_ICE_SERVER servers[] = {
                    {"stun:127.0.0.2:18795"},
                    {"turn:127.0.0.2:18795", "racer", getenv("RR_TEST_TURN")}
                };
                if (trace_enabled && servers[1].password)
                {
                    ice.ice_servers = servers;
                    ice.ice_server_count = 2;
                    ice.relay_only = getenv("RR_RELAY_ONLY") != NULL;
                }
#endif
                peer = net_create(&ice);
                if (!peer || (!online_slot && net_connect(peer) != NET_OK))
                    online_error("Cannot start WebRTC.");
                if (!online_slot)
                    net_lan_publish(lan, NULL, 0);
            }
            else if (event.connection == id && event.kind == NET_LAN_MESSAGE)
            {
                if (!peer || net_signal(peer, online_slot ? NET_OFFER : NET_ANSWER, signal_data, event.size) != NET_OK)
                    online_error("Invalid WebRTC handshake.");
            }
            else if (event.connection == id && event.kind == NET_LAN_DISCONNECTED && !peer)
                online_disconnected();
        }
        if (peer)
        {
            NET_EVENT rtc;
            result = online_poll(&rtc, signal_data, sizeof(signal_data));
#ifdef _DEBUG
            if (trace_enabled && result == NET_OK && rtc.kind == NET_EVENT_SIGNAL)
                fprintf(stderr, "ICE host=%d srflx=%d relay=%d\n", strstr((char *)signal_data, " typ host") != NULL,
                        strstr((char *)signal_data, " typ srflx") != NULL,
                        strstr((char *)signal_data, " typ relay") != NULL);
#endif
            if (result == NET_OK && rtc.kind == NET_EVENT_SIGNAL && net_lan_send(lan, id, signal_data, rtc.size) != NET_OK)
                online_error("Cannot send WebRTC handshake.");
            if (result == NET_OK && rtc.kind == NET_EVENT_STATE && rtc.state == NET_CONNECTED)
                break;
        }
        online_wait(deadline);
    }
    net_lan_close(lan);
    lan = NULL;
    online_title(online_slot ? "Rapid Racer LAN - player 2" : "Rapid Racer LAN - player 1");
}

void online_exchange(uint8 *first, uint8 *second)
{
    if (!peer)
    {
        lobby_exchange(first, second);
        return;
    }
    // Compare the previous step before applying either controller packet
    ONLINE_FRAME local = {++serial, random_seed, game_timing.ticks, menu_state.frame, race_cfg.players, race_cfg.course};
    local.scr = menu_state.scr;
    local.selection = menu_state.selection;
    for (uint32 idx = 0; idx < race_cfg.players && idx < 2; ++idx)
    {
        const BOAT *boat = boat_players[idx];
        if (boat)
        {
            local.pos[idx][0] = boat->pos.x;
            local.pos[idx][1] = boat->pos.y;
            local.pos[idx][2] = boat->pos.z;
        }
    }
    ONLINE_FRAME remote;
    uint64 deadline = xport_timer_get() + 30000000;
    memcpy(local.packet, first, sizeof(local.packet));
    if (net_send(peer, NET_RELIABLE, &local, sizeof(local)) != NET_OK)
        online_disconnected();
    for (;;)
    {
        NET_EVENT event;
        sint32 result = online_poll(&event, &remote, sizeof(remote));
        if (result == NET_OK && event.kind == NET_EVENT_MESSAGE)
        {
            if (event.channel != NET_RELIABLE || event.size != sizeof(remote) || remote.packet[0] ||
                (remote.packet[1] != 0x41 && remote.packet[1] != 0x73))
                online_error("Invalid input packet.");
            if (memcmp(&local, &remote, offsetof(ONLINE_FRAME, packet)))
                online_error("Game state mismatch. Use the same version on both computers.");
            break;
        }
        online_wait(deadline);
    }
#ifdef _DEBUG
    if (trace_enabled && serial % 10 == 0)
    {
        if (serial % 200 == 0)
        {
            NET_STATS stats;
            net_get_stats(peer, &stats);
            fprintf(stderr, "ROUTE relay=%d sent=%llu received=%llu\n", stats.relay, stats.sent_bytes, stats.received_bytes);
        }
        fprintf(stderr, "LAN %u menu %d/%d players %u ticks %u pos %d %d buttons %02x %02x\n", serial, local.scr, local.selection,
                local.players, local.ticks, local.pos[0][0], local.pos[1][0], local.packet[3], remote.packet[3]);
        fflush(stderr);
    }
#endif
    memcpy(first, online_slot ? remote.packet : local.packet, sizeof(local.packet));
    memcpy(second, online_slot ? local.packet : remote.packet, sizeof(local.packet));
}

void online_run(void)
{
    if (setjmp(online_exit))
        return;
    const char *args = _get_narrow_winmain_command_line();
    uint32 ip = 0;
    online_slot = !strncmp(args, "--join", 6) && (!args[6] || args[6] == ' ');
    if (!online_slot && strcmp(args, "--host"))
    {
        game_start();
        return;
    }
    if (online_slot && args[6])
    {
        uint32 a, b, c, d;
        char tail;
        if (sscanf(args + 6, " %3u.%3u.%3u.%3u %c", &a, &b, &c, &d, &tail) != 4 || !a || a >= 224 || b > 255 || c > 255 || d > 255)
            online_error("Use --join or --join followed by the host IPv4 address.");
        ip = a << 24 | b << 16 | c << 8 | d;
    }
#ifdef _DEBUG
    trace_enabled = getenv("RR_NET_TRACE") != NULL;
#endif
    online_active = 1;
    xport_set_cleanup(online_close);
    if (!xport_window_init())
        return;
    online_connect(ip);
    game_start();
}
#endif
