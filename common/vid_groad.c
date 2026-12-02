#include <GL/gl.h>

#include "common.h"
#include "console.h"
#include "glquake.h"
#include "groad_gl1_compat.h"
#include "groad_umd.h"
#ifdef GROAD_TANG_LIVE
#include "groad_tang_present.h"
#endif
#include "input.h"
#include "quakedef.h"
#include "sys.h"
#include "vid.h"
#include "vid_groad.h"

#ifdef NQ_HACK
#include "host.h"
#endif

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WARP_WIDTH 320
#define WARP_HEIGHT 200
#ifdef GROAD_TANG_LIVE
#define DEFAULT_WIDTH TAAU_INPUT_WIDTH
#define DEFAULT_HEIGHT TAAU_INPUT_HEIGHT
#else
#define DEFAULT_WIDTH 1280
#define DEFAULT_HEIGHT 720
#endif

viddef_t vid;
int vid_modenum = VID_MODE_WINDOWED;

unsigned short d_8to16table[256];
unsigned d_8to24table[256];
unsigned char d_15to8table[65536];

void (*VID_SetGammaRamp)(unsigned short ramp[3][256]) = NULL;

float gldepthmin;
float gldepthmax;
qboolean gl_mtexable;
cvar_t gl_ztrick = { "gl_ztrick", "0" };

const char *gl_vendor;
const char *gl_renderer;
const char *gl_version;
const char *gl_extensions;

static cvar_t vid_mode = { "vid_mode", "0" };
static struct groad_window *groad_window;
static struct groad_context *groad_context;

struct groad_window *GROAD_VID_Window(void)
{
    return groad_window;
}

qboolean VID_CheckAdequateMem(int width, int height)
{
    (void)width;
    (void)height;
    return true;
}

qboolean VID_IsFullScreen(void)
{
    return false;
}

qboolean window_visible(void)
{
    return groad_window && !groad_window_should_close(groad_window);
}

void VID_LockBuffer(void)
{
}

void VID_UnlockBuffer(void)
{
}

void VID_Update(vrect_t *rects)
{
    (void)rects;
}

void D_BeginDirectRect(int x, int y, const byte *bitmap,
                       int width, int height)
{
    (void)x;
    (void)y;
    (void)bitmap;
    (void)width;
    (void)height;
}

void D_EndDirectRect(int x, int y, int width, int height)
{
    (void)x;
    (void)y;
    (void)width;
    (void)height;
}

void VID_ShiftPalette(const byte *palette)
{
    (void)palette;
}

void VID_SetPalette(const byte *palette)
{
    const byte *source = palette;

    if (!source) {
        return;
    }
    for (unsigned i = 0; i < 256; ++i) {
        unsigned value = (255u << 24) | (unsigned)source[0] |
                         ((unsigned)source[1] << 8) |
                         ((unsigned)source[2] << 16);
        d_8to24table[i] = LittleLong(value);
        source += 3;
    }

    for (unsigned i = 0; i < (1u << 15); ++i) {
        int red = (int)(((i & 0x1fu) << 3) + 4);
        int green = (int)(((i & 0x03e0u) >> 2) + 4);
        int blue = (int)(((i & 0x7c00u) >> 7) + 4);
        int best_distance = 10000 * 10000;
        int best = 0;

        source = (const byte *)d_8to24table;
        for (int color = 0; color < 256; ++color, source += 4) {
            int dr = red - source[0];
            int dg = green - source[1];
            int db = blue - source[2];
            int distance = dr * dr + dg * dg + db * db;

            if (distance < best_distance) {
                best_distance = distance;
                best = color;
            }
        }
        d_15to8table[i] = (unsigned char)best;
    }
}

static void GROAD_GL_Init(void)
{
    gl_vendor = (const char *)glGetString(GL_VENDOR);
    gl_renderer = (const char *)glGetString(GL_RENDERER);
    gl_version = (const char *)glGetString(GL_VERSION);
    gl_extensions = (const char *)glGetString(GL_EXTENSIONS);

    Con_Printf("GL_VENDOR: %s\n", gl_vendor);
    Con_Printf("GL_RENDERER: %s\n", gl_renderer);
    Con_Printf("GL_VERSION: %s\n", gl_version);
    Con_DPrintf("GL_EXTENSIONS: %s\n", gl_extensions);

    gl_mtexable = false;
    qglMultiTexCoord2fARB = NULL;
    qglActiveTextureARB = NULL;
    GL_ExtensionCheck_NPoT();

    glClearColor(0.5f, 0.5f, 0.5f, 0.0f);
    glCullFace(GL_FRONT);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.666f);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glShadeModel(GL_FLAT);
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
}

static void destroy_video_objects(void)
{
    if (groad_context) {
        if (groad_gl1_frame_active()) {
            groad_gl1_detach();
        } else {
            if (groad_gl1_drain() != 0) {
                fprintf(stderr, "GROAD final presentation failed: %s\n",
                        strerror(errno));
            }
            groad_context_flush(groad_context);
            groad_context_finish(groad_context, groad_gl1_presented_frame_count());
            groad_gl1_detach();
        }
        groad_destroy_context(groad_context);
        groad_context = NULL;
    }
    if (groad_window) {
        groad_window_destroy(groad_window);
        groad_window = NULL;
    }
}

qboolean VID_SetMode(const qvidmode_t *mode, const byte *palette)
{
    struct groad_window_config config = {0};

    if (!mode || mode->width <= 0 || mode->height <= 0) {
        return false;
    }
#ifdef GROAD_TANG_LIVE
    if ((unsigned)mode->width != TAAU_INPUT_WIDTH ||
        (unsigned)mode->height != TAAU_INPUT_HEIGHT)
        return false;
#endif
    destroy_video_objects();

#ifdef GROAD_BACKEND_SOFTWARE
    config.title = "TyrQuake on GROAD Software";
    config.app_id = "groad-tyrquake-software";
#else
    config.title = "TyrQuake on GROAD FPGA";
    config.app_id = "groad-tyrquake-fpga";
#endif
    config.width = mode->width;
    config.height = mode->height;
#ifdef GROAD_TANG_LIVE
    config.title = "TyrQuake on KU5P + Tang hardware upscaler (spatial)";
    config.app_id = "groad-tyrquake-tang";
    if (groad_tang_output_size(&config.width, &config.height) != 0)
        Sys_Error("VID_SetMode: invalid Tang output dimensions: %s", strerror(errno));
#endif
    if (groad_window_create(&groad_window, &config) != 0) {
        Sys_Error("VID_SetMode: could not create GROAD Wayland window: %s",
                  strerror(errno));
    }
    groad_context = groad_create_context(mode->width, mode->height);
    if (!groad_context) {
        Sys_Error("VID_SetMode: could not create GROAD context: %s",
                  strerror(errno));
    }
#ifdef GROAD_BACKEND_SOFTWARE
    if (groad_context_use_software(groad_context, "quake-software", false) != 0) {
        Sys_Error("VID_SetMode: could not initialize GROAD software context: %s",
                  strerror(errno));
    }
#else
    if (groad_context_use_fpga(groad_context, "quake-fpga", false) != 0) {
        Sys_Error("VID_SetMode: could not open GROAD DRM device: %s",
                  strerror(errno));
    }
#endif
#ifdef GROAD_TANG_LIVE
    int attach_rc = groad_gl1_attach_tang(groad_context, groad_window, &groad_tang_present_ops);
#else
    int attach_rc = groad_gl1_attach(groad_context, groad_window);
#endif
    if (attach_rc != 0) {
        Sys_Error("VID_SetMode: could not attach OpenGL compatibility layer");
    }

    vid.numpages = 2;
    vid.width = vid.conwidth = mode->width;
    vid.height = vid.conheight = mode->height;
    vid.maxwarpwidth = WARP_WIDTH;
    vid.maxwarpheight = WARP_HEIGHT;
    vid.aspect = ((float)vid.height / (float)vid.width) * (320.0f / 240.0f);
    vid.colormap = host_colormap;
    vid.fullbright = 256 - LittleLong(*((int *)vid.colormap + 2048));
    vid_modenum = VID_MODE_WINDOWED;
    Cvar_SetValue("vid_mode", vid_modenum);
    vid.recalc_refdef = 1;

    GROAD_GL_Init();
    VID_SetPalette(palette);
    Con_SafePrintf("GROAD video mode %dx%d initialized.\n",
                   mode->width, mode->height);
    return true;
}

void VID_Init(const byte *palette)
{
    const qvidmode_t *setmode;
    qvidmode_t *mode = &modelist[0];

    VID_InitModeCvars();
    Cvar_RegisterVariable(&vid_mode);
    Cvar_RegisterVariable(&gl_npot);
    Cvar_RegisterVariable(&gl_ztrick);

    mode->modenum = VID_MODE_WINDOWED;
    mode->width = DEFAULT_WIDTH;
    mode->height = DEFAULT_HEIGHT;
    mode->bpp = 32;
    mode->refresh = 0;
    nummodes = 1;

    setmode = VID_GetCmdlineMode();
    if (!setmode) {
        setmode = mode;
    }
#ifdef GROAD_TANG_LIVE
    if (!VID_SetMode(setmode, palette))
        Sys_Error("Tang supports only 640x360 rendering and 1280x720 output");
#else
    VID_SetMode(setmode, palette);
#endif
    vid_menudrawfn = VID_MenuDraw;
    vid_menukeyfn = VID_MenuKey;
}

void VID_Shutdown(void)
{
    destroy_video_objects();
}

void GL_BeginRendering(int *x, int *y, int *width, int *height)
{
    if (!groad_window || groad_window_should_close(groad_window)) {
        Sys_Quit();
    }
    if (gl_ztrick.value != 0.0f) {
        Cvar_Set("gl_ztrick", "0");
    }
    if (Cvar_VariableValue("gl_zfix") != 0.0f) {
        Cvar_Set("gl_zfix", "0");
    }
    if (groad_gl1_begin_frame(vid.width, vid.height) != 0) {
        Sys_Error("GL_BeginRendering: GROAD frame begin failed: %s",
                  strerror(errno));
    }
    *x = *y = 0;
    *width = vid.width;
    *height = vid.height;
}

void GL_EndRendering(void)
{
    if (groad_gl1_end_frame() != 0) {
        Sys_Error("GL_EndRendering: GROAD render/present failed: %s",
                  strerror(errno));
    }
}

void Sys_SendKeyEvents(void)
{
    IN_ProcessEvents();
    if (groad_window && groad_window_should_close(groad_window)) {
        Sys_Quit();
    }
}
