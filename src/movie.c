#include "online.h"
#include "movie.h"
#include "game.h"
#include "menu.h"
#include "input.h"
#include "sprite.h"
#include "sound.h"
#include "cd.h"
#include "disp.h"
#include "hd.h"
#include "psx_gpu.h"
#include "psx_spu.h"
#include "xport.h"
#include <stdio.h>

typedef struct
{
    const char *path;
    uint32 frames;
    uint16 width;
} MOVIE;

typedef struct
{
    const MOVIE *movie;
    sint32 idx;
    sint32 started;
} MOVIE_PLAY;

static SPRITE_IMAGE movie_intro_image = {.path = "INTRO.TIM"};

static const MOVIE intro_movies[] = {
    {"DATA/STREAMS/INTRO.STR", 418, 320},
    {"DATA/STREAMS/CHMP_E.STR", 1615, 320},
    {"DATA/STREAMS/CHMP_M.STR", 1622, 320},
    {"DATA/STREAMS/CHMP_H.STR", 1622, 320},
    {"DATA/STREAMS/YOUWIN.STR", 1450, 320},
    {"DATA/STREAMS/YOULOSE1.STR", 99, 512},
    {"DATA/STREAMS/YOULOSE2.STR", 128, 512},
    {"DATA/STREAMS/YOULOSE3.STR", 74, 512},
    {"DATA/STREAMS/YOULOSE4.STR", 121, 512},
    {"DATA/STREAMS/YOULOSE5.STR", 126, 512},
    {"DATA/STREAMS/YOULOSE6.STR", 91, 512},
    {"DATA/STREAMS/YOULOSE7.STR", 100, 512},
};

static sint32 movie_frame(void *context, uint32 number)
{
    MOVIE_PLAY *play = context;
    if (!play->started)
    {
        SpuCommonAttr attr = {0};
        attr.mask = SPU_COMMON_CDVOLL | SPU_COMMON_CDVOLR;
        attr.cd.volume.left = attr.cd.volume.right = 127 << 8;
        SpuSetCommonAttr(&attr);
        if (play->idx >= 5)
            sound_start_special_voice(12);
        play->started = 1;
    }
    if (play->idx >= 1 && play->idx < 5 && number > play->movie->frames - 20)
        cd_adjust_audio_volume(1);
    return 1;
}

sint32 movie_play(sint16 selection)
{
    SpuCommonAttr attr = {0};
    sint32 idx = selection - 1;
    sint32 result;

    FUNCTION_MARKER(0x80062718, "MAIN.EXE");
    if (idx < 0 || idx >= sizeof(intro_movies) / sizeof(intro_movies[0]))
        return 0;
    if (online_active || lobby_visible)
        return idx < 5 ? 0 : 3;
    MOVIE_PLAY play = {&intro_movies[idx], idx, 0};
    XportFmvPresentation presentation = {0};
    presentation.width = play.movie->width;
    presentation.height = 256;
    presentation.video_y = 8;
    presentation.screen_y = 18;
    presentation.screen_height = 256;
    presentation.controllers = 1;
    presentation.skip_buttons = PADstart | PADRdown;
    presentation.context = &play;
    presentation.frame = movie_frame;
    disp_clear_quadrants();
    result = xport_fmv_play_presented(play.movie->path, play.movie->frames, 0, &presentation);
    if (idx >= 5)
        SpuSetKey(SPU_OFF, 0x1000u);
    attr.mask = SPU_COMMON_CDVOLL | SPU_COMMON_CDVOLR;
    attr.cd.volume.left = sound_mix.music << 9;
    attr.cd.volume.right = attr.cd.volume.left;
    SpuSetCommonAttr(&attr);
    input_update_states();
    input_pads[0].pressed = 0;
    hd_reset();
    game_sync_frame();
    if (result < 0)
    {
#ifdef _DEBUG
        fprintf(stderr, "Movie playback failed: %s\n", play.movie->path);
#endif
        return -1;
    }
    if (idx < 5)
        return 0;
    VSync(0);
    SetDispMask(0);
    return 3;
}

static sint32 movie_show_image(SPRITE_IMAGE *state)
{
    PSX_RECT rect;

    FUNCTION_MARKER(0x80063750, "MAIN.EXE");
    menu_set_resource_prefix();
    menu_load_tex(state, "\\DATA\\");
    setRECT(&rect, 512, 0, 512, 240);
    MoveImage(&rect, 0, 0);
    MoveImage(&rect, 0, 240);
    VSync(0);
    DrawSync(0);
    SetDispMask(1);
    // Host display adapter after original 0x800637D0 display enable
    gpu_present();
    return 0;
}

sint32 movie_show_intro(void)
{
    sint16 counter;

    FUNCTION_MARKER(0x80063694, "MAIN.EXE");
    menu_state.cutscene = 0;
    if (game_selection.ready != 0)
        return game_selection.ready;
    if (online_active || lobby_visible)
        return 1;
    movie_show_image(&movie_intro_image);
    counter = 150;
    while (counter != 0)
    {
        sint16 next = counter - 1;
        VSync(0);
        DrawSync(0);
        input_update_states();
        counter = next;
        if ((input_pads[0].cur & 0x40u) != 0 && 150 - next >= 3)
            counter = 0;
    }
    menu_state.cutscene = 1;
    return 1;
}
