#include "online.h"

#if RR_LAN
#include "game.h"
#include "boat.h"
#include "camera.h"
#include "input.h"
#include "race.h"
#include "river.h"
#include "sound.h"
#include "race_stats.h"
#include <string.h>

// Only fixed-width fields cross the wire, never native pointers or their alignment gaps
typedef struct
{
    uint8 *dst;
    const uint8 *src;
    uint32 offset;
} WORLD_IO;

typedef struct
{
    sint32 idx, dist_sq, prev_proj;
} WORLD_CURSOR;

typedef struct
{
    RACE_CFG cfg;
    WORLD_CURSOR course, markers;
    sint32 selection;
    uint32 segments, phase, seed, first;
    sint32 locked;
    uint16 ticks, buttons[2];
    TIME_REC time, bonus, freeze, end;
    RESULT result;
    RACE_STATS stats;
    PICKUP_SNAPSHOT pickups;
    PICKUP_HUD hud[4];
} WORLD_HEADER;

static void world_bytes(WORLD_IO *io, void *field, uint32 size)
{
    if (io->src)
        memcpy(field, io->src + io->offset, size);
    if (io->dst)
        memcpy(io->dst + io->offset, field, size);
    io->offset += size;
}

#define FIELD(f) world_bytes(io, &(f), sizeof(f))
#define RANGE(a, b) world_bytes(io, &(a), (uint32)((uint8 *)&(b) - (uint8 *)&(a) + sizeof(b)))

static ROUTE_SEGMENT *world_seg(WORLD_IO *io, const ROUTE_SEGMENT *seg, sint32 *valid)
{
    uint32 idx = UINT32_MAX;
    if (io->dst && seg)
        idx = seg == &route_showcase_seg ? ROUTE_SEGMENT_CAPACITY : (uint32)(seg - route_resources.storage);
    FIELD(idx);
    if (idx == UINT32_MAX)
        return NULL;
    if (idx == ROUTE_SEGMENT_CAPACITY && race_cfg.mode == 8)
        return &route_showcase_seg;
    if (idx >= route_resources.owned_count)
    {
        *valid = 0;
        return NULL;
    }
    return &route_resources.storage[idx];
}

static sint32 world_player(WORLD_IO *io, BOAT *boat, CAMERA *camera, BOAT *dst)
{
    sint32 valid = 1;
    RANGE(boat->matrix, boat->control);
    FIELD(boat->contacts.boundary_section);
    for (uint32 i = 0; i < 5; ++i)
    {
        ROUTE_CONTACT *point = &boat->contacts.points[i];
        RANGE(point->sample, point->n);
        point->seg = world_seg(io, point->seg, &valid);
        RANGE(point->entry, point->weight);
        if (point->seg && (point->entry >= 14 || point->left >= ROUTE_VERTEX_CAPACITY || point->right >= ROUTE_VERTEX_CAPACITY))
            valid = 0;
    }
    RANGE(boat->contacts.speeds, boat->contacts.ground);
    RANGE(boat->capsule, boat->route_target);
    RANGE(boat->route.speed, boat->route.lookahead);
    RANGE(boat->route.target_seg, boat->route.link_distance);
    FIELD(boat->race);
    FIELD(boat->menu);
    BOAT_TRAIL *trail = &boat->trail;
    RANGE(trail->origin, trail->propeller);
    // Store particles in draw order and bind them to the live boat on restore
    for (uint32 i = 0; i < 2; ++i)
    {
        TRAIL_GROUP *grp = &trail->grps[i];
        RANGE(grp->intensity, grp->rear);
        for (uint32 j = 0; j < 5; ++j)
        {
            TRAIL_PARTICLE *particle = io->dst ? grp->order[j] : &grp->particles[j];
            FIELD(*particle);
            grp->order[j] = &dst->trail.grps[i].particles[j];
        }
    }
    for (uint32 j = 0; j < 5; ++j)
    {
        TRAIL_SPRAY *spray = io->dst ? trail->spray_order[j] : &trail->spray[j];
        FIELD(*spray);
        trail->spray_order[j] = &dst->trail.spray[j];
    }
    FIELD(trail->scroll);
    FIELD(trail->phase);
    camera->route = world_seg(io, camera->route, &valid);
    RANGE(camera->mode, camera->edge_offset);
    return valid && boat->contacts.points[0].seg && boat->setup.model_idx == dst->setup.model_idx &&
        boat->menu.lap_idx <= 5 && boat->menu.checkpoint_idx <= 5;
}

static uint32 world_track_size(void)
{
    if (race_cfg.mode == 8)
        return river_course.count * sizeof(sint16);
    return 3 * route_resources.owned_count * ROUTE_VERTEX_CAPACITY;
}

uint32 online_world_size(void)
{
    WORLD_IO io = {0};
    BOAT boat = {0};
    CAMERA camera = {0};
    world_player(&io, &boat, &camera, &boat);
    return sizeof(WORLD_HEADER) + 2 * io.offset + world_track_size();
}

static void world_track(WORLD_IO *io)
{
    if (race_cfg.mode == 8)
    {
        for (sint32 i = 0; i < river_course.count; ++i)
            FIELD(river_course.recs[i].kind);
        return;
    }
    for (uint32 i = 0; i < route_resources.owned_count; ++i)
    {
        for (uint32 j = 0; j < ROUTE_VERTEX_CAPACITY; ++j)
        {
            ROUTE_VERTEX *vertex = &route_resources.storage[i].vertices[j];
            uint8 flags = vertex->flags & 0xE0;
            FIELD(flags);
            FIELD(vertex->impact_tick);
            if (io->src)
                vertex->flags = (vertex->flags & 31) | (flags & 0xE0);
        }
    }
}

void online_world_capture(uint8 *data)
{
    WORLD_HEADER header = {0};
    header.cfg = race_cfg;
    if (race_cfg.mode == 8)
    {
        header.course = (WORLD_CURSOR){river_course.idx, river_course.dist_sq, river_course.prev_proj};
        header.markers = (WORLD_CURSOR){river_markers.idx, river_markers.dist_sq, river_markers.prev_proj};
        header.selection = river_selection;
    }
    header.segments = route_resources.owned_count;
    header.phase = race_start_phase;
    header.seed = random_seed;
    header.first = boat_racers[0] == boat_players[1];
    header.locked = boat_horizontal_locked;
    header.ticks = game_timing.ticks;
    header.time = race_time;
    header.bonus = race_bonus_time;
    header.freeze = race_freeze_time;
    header.end = race_end_time;
    header.result = result_state;
    header.stats = race_stats;
    pickup_capture(&header.pickups);
    memcpy(header.hud, pickup_hud, sizeof(header.hud));
    WORLD_IO io = {data, NULL, sizeof(header)};
    for (uint32 i = 0; i < 2; ++i)
    {
        header.buttons[i] = input_pads[i].cur;
        BOAT boat = *boat_players[i];
        CAMERA camera = camera_views[i];
        world_player(&io, &boat, &camera, boat_players[i]);
    }
    memcpy(data, &header, sizeof(header));
    world_track(&io);
}

sint32 online_world_apply(const uint8 *data, uint32 size)
{
    if (size != online_world_size())
        return 0;
    WORLD_HEADER header;
    memcpy(&header, data, sizeof(header));
    if (memcmp(&header.cfg, &race_cfg, sizeof(race_cfg)) || header.segments != route_resources.owned_count ||
        header.first >= 2 || header.ticks >= 65022 || (header.ticks & 1))
        return 0;
    if (race_cfg.mode == 8 && (header.course.idx < 0 || header.course.idx >= river_course.count ||
        header.markers.idx < 0 || header.markers.idx >= river_markers.count || header.selection < -1 || header.selection > 2))
        return 0;
    WORLD_IO io = {NULL, data, sizeof(header)};
    BOAT boats[2];
    CAMERA cameras[2];
    for (uint32 i = 0; i < 2; ++i)
    {
        boats[i] = *boat_players[i];
        cameras[i] = camera_views[i];
        if (!world_player(&io, &boats[i], &cameras[i], boat_players[i]))
            return 0;
    }
    // Complete validation before replacing any live state
    if (io.offset + world_track_size() != size || !pickup_apply(&header.pickups))
        return 0;
    world_track(&io);
    if (race_cfg.mode == 8)
    {
        river_course.idx = header.course.idx;
        river_course.dist_sq = header.course.dist_sq;
        river_course.prev_proj = header.course.prev_proj;
        river_markers.idx = header.markers.idx;
        river_markers.dist_sq = header.markers.dist_sq;
        river_markers.prev_proj = header.markers.prev_proj;
        river_selection = header.selection;
    }
    input_stop_vibration();
    input_init();
    for (uint32 i = 0; i < 2; ++i)
    {
        sound_reset_recs(sound_for_context(&race_views[i]));
        *boat_players[i] = boats[i];
        boat_racers[i] = boat_players[header.first ^ i];
        camera_views[i] = cameras[i];
        input_pads[i].prev = input_pads[i].cur = header.buttons[i];
    }
    race_start_phase = header.phase;
    boat_horizontal_locked = header.locked;
    game_timing.ticks = header.ticks;
    race_time = header.time;
    race_bonus_time = header.bonus;
    race_freeze_time = header.freeze;
    race_end_time = header.end;
    result_state = header.result;
    race_stats = header.stats;
    memcpy(pickup_hud, header.hud, sizeof(header.hud));
    random_seed = header.seed;
    return 1;
}
#endif
