#define _POSIX_C_SOURCE 200809L
#include "groad_gl1_compat.h"

#include "groad_umd.h"
#ifdef GROAD_TANG_LIVE
#include "groad_tang_present.h"
#endif

#include <GL/gl.h>

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

struct taau_camera {
    float origin[3], angles[3], modelview[16], projection[16];
    float fov_x, fov_y;
    double time;
    int viewport[4];
    unsigned frame_id;
    bool valid;
};

struct taau_capture {
    char *directory;
    unsigned limit, skip, written;
    bool recording, pre_hud, mirrored, environment_map;
    unsigned primary_views;
    uint32_t pre_hud_draw_count;
    struct taau_camera current, previous;
};

struct groad_gl1_state {
    struct groad_context *ctx;
    struct groad_window *window;
    struct groad_framebuffer framebuffer;
    GLenum error;
    GLbitfield enabled;
    GLenum shade_model;
    GLenum cull_face;
    GLenum draw_buffer;
    GLenum read_buffer;
    bool frame_active;
    bool test_framebuffer;
    bool test_frame_ready;
    unsigned frame_count;
    bool scene_capture;
    int viewport[4];
    struct taau_capture taau;
#ifdef GROAD_TANG_LIVE
    struct groad_tang_present *tang;
#endif
};

enum {
    ENABLE_ALPHA_TEST = 1u << 0,
    ENABLE_BLEND = 1u << 1,
    ENABLE_CULL_FACE = 1u << 2,
    ENABLE_DEPTH_TEST = 1u << 3,
    ENABLE_POLYGON_OFFSET = 1u << 4,
    ENABLE_TEXTURE_2D = 1u << 5,
};

static struct groad_gl1_state gl1 = {
    .shade_model = GL_FLAT,
    .cull_face = GL_FRONT,
    .draw_buffer = GL_BACK,
    .read_buffer = GL_BACK,
};

static int taau_unsigned_env(const char *name, unsigned fallback,
                              unsigned maximum, unsigned *out)
{
    const char *value = getenv(name);
    char *end;
    unsigned long parsed;
    *out = fallback;
    if (!value)
        return 0;
    errno = 0;
    parsed = strtoul(value, &end, 10);
    if (errno || !*value || *end || value[0] == '-' || parsed > maximum) {
        errno = EINVAL;
        return -1;
    }
    *out = (unsigned)parsed;
    return 0;
}

static int taau_capture_init(void)
{
    const char *directory = getenv("GROAD_TAAU_CAPTURE_DIR");
    struct taau_capture *c = &gl1.taau;
    if (!directory || !*directory)
        return 0;
    if (taau_unsigned_env("GROAD_TAAU_CAPTURE_FRAMES", 8, 120, &c->limit) ||
        taau_unsigned_env("GROAD_TAAU_CAPTURE_SKIP", 0, 1000000, &c->skip) ||
        c->limit == 0) {
        fprintf(stderr, "TAAU capture: FRAMES must be 1..120; SKIP 0..1000000.\n");
        errno = EINVAL;
        return -1;
    }
    c->directory = strdup(directory);
    if (!c->directory)
        return -1;
    /* Require a new directory, including when an existing directory is empty.
     * The caller owns creation of parent directories. Never reuse regressions. */
    if (mkdir(directory, 0700) != 0) {
        int saved_errno = errno;
        fprintf(stderr, "TAAU capture requires a new directory %s: %s\n",
                directory, strerror(saved_errno));
        free(c->directory);
        c->directory = NULL;
        errno = saved_errno;
        return -1;
    }
    fprintf(stderr, "TAAU input capture: %s, up to %u frames after frame %u; "
            "jitter off, depth/motion unavailable.\n", directory, c->limit, c->skip);
    return 0;
}

static void taau_begin_frame(void)
{
    struct taau_capture *c = &gl1.taau;
    c->recording = c->directory && c->written < c->limit &&
        gl1.frame_count >= c->skip;
    c->pre_hud = c->mirrored = c->environment_map = false;
    c->primary_views = 0;
    memset(&c->current, 0, sizeof(c->current));
}

/* Quake enables -ffast-math, under which isfinite() can become constant true.
 * Inspect representations instead; never serialize NaN/Inf as JSON numbers. */
_Static_assert(sizeof(float) == sizeof(uint32_t) && FLT_RADIX == 2 &&
               FLT_MANT_DIG == 24 && FLT_MAX_EXP == 128,
               "TAAU capture requires IEEE binary32 float");
_Static_assert(sizeof(double) == sizeof(uint64_t) && DBL_MANT_DIG == 53 &&
               DBL_MAX_EXP == 1024,
               "TAAU capture requires IEEE binary64 double");

static bool taau_finite_float(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    return (bits & UINT32_C(0x7f800000)) != UINT32_C(0x7f800000);
}

static bool taau_finite_double(double value)
{
    uint64_t bits;
    memcpy(&bits, &value, sizeof bits);
    return (bits & UINT64_C(0x7ff0000000000000)) != UINT64_C(0x7ff0000000000000);
}

void groad_gl1_taau_view(const float origin[3], const float angles[3],
                         float fov_x, float fov_y, double time,
                         bool mirrored, bool environment_map)
{
    struct taau_capture *c = &gl1.taau;
    if (!c->directory || c->written >= c->limit || !gl1.frame_active)
        return;
    c->mirrored |= mirrored;
    c->environment_map |= environment_map;
    if (mirrored)
        return;
    ++c->primary_views;
    if (c->primary_views != 1)
        return;
    memcpy(c->current.origin, origin, sizeof(c->current.origin));
    memcpy(c->current.angles, angles, sizeof(c->current.angles));
    memcpy(c->current.viewport, gl1.viewport, sizeof(c->current.viewport));
    groadGetFloatv(gl1.ctx, GROAD_MODELVIEW_MATRIX, c->current.modelview);
    groadGetFloatv(gl1.ctx, GROAD_PROJECTION_MATRIX, c->current.projection);
    c->current.fov_x = fov_x;
    c->current.fov_y = fov_y;
    c->current.time = time;
    c->current.frame_id = gl1.frame_count;
    c->current.valid = taau_finite_double(time) && taau_finite_float(fov_x) &&
                       taau_finite_float(fov_y);
    for (unsigned i = 0; i < 3; ++i)
        c->current.valid &= taau_finite_float(origin[i]) && taau_finite_float(angles[i]);
    for (unsigned i = 0; i < 16; ++i)
        c->current.valid &= taau_finite_float(c->current.modelview[i]) &&
                            taau_finite_float(c->current.projection[i]);
}

int groad_gl1_taau_pre_hud(void)
{
    struct taau_capture *c = &gl1.taau;
    if (!c->recording)
        return 0;
    if (!gl1.frame_active || !gl1.scene_capture || c->pre_hud) {
        errno = EINVAL;
        return -1;
    }
    if (groad_context_captured_draw_count(gl1.ctx, &c->pre_hud_draw_count))
        return -1;
    c->pre_hud = true;
    return 0;
}

static void taau_float_array(FILE *file, const float *values, unsigned count)
{
    fputc('[', file);
    for (unsigned i = 0; i < count; ++i)
        fprintf(file, "%s%.9g", i ? ", " : "", (double)values[i]);
    fputc(']', file);
}

static void taau_write_camera(FILE *file, const struct taau_camera *camera)
{
    if (!camera->valid) {
        fputs("null", file);
        return;
    }
    fprintf(file, "{\"frame_id\": %u, \"time_seconds\": %.17g, \"origin\": ",
            camera->frame_id, camera->time);
    taau_float_array(file, camera->origin, 3);
    fputs(", \"angles_degrees\": ", file);
    taau_float_array(file, camera->angles, 3);
    fprintf(file, ", \"fov_degrees\": [%.9g, %.9g], \"viewport_gl\": [%d, %d, %d, %d], "
            "\"near\": 4, \"far\": 6144, \"modelview_column_major\": ",
            (double)camera->fov_x, (double)camera->fov_y,
            camera->viewport[0], camera->viewport[1], camera->viewport[2], camera->viewport[3]);
    taau_float_array(file, camera->modelview, 16);
    fputs(", \"projection_column_major\": ", file);
    taau_float_array(file, camera->projection, 16);
    fputs(", \"jitter_pixels\": [0, 0], \"jitter_enabled\": false}", file);
}

static int taau_save_frame(void)
{
    struct taau_capture *c = &gl1.taau;
    char *path;
    size_t size;
    FILE *file;
    /* Startup/loading/console-only frames have no main camera. Retain only
     * frames with a real 3D view, without guessing a camera or auxiliary data. */
    if (!c->recording || !c->pre_hud || !c->current.valid)
        return 0;
    size = strlen(c->directory) + 80;
    path = malloc(size);
    if (!path)
        return -1;
    snprintf(path, size, "%s/frame-%06u.gtrace", c->directory, c->written);
    if (groad_context_save_captured_trace(gl1.ctx, path)) {
        free(path);
        return -1;
    }
    snprintf(path, size, "%s/frame-%06u.json", c->directory, c->written);
    file = fopen(path, "wx");
    free(path);
    if (!file)
        return -1;
    bool previous_valid = c->previous.valid &&
        c->previous.frame_id + 1 == c->current.frame_id;
    fprintf(file, "{\n  \"schema\": \"groad-quake-taau-input-v1\",\n"
            "  \"sequence_index\": %u, \"frame_id\": %u,\n"
            "  \"requested_frame_count\": %u, \"capture_skip\": %u,\n"
            "  \"sequence_complete_after_this_frame\": %s,\n"
            "  \"trace\": \"frame-%06u.gtrace\", \"trace_scope\": \"complete_frame\",\n"
            "  \"width\": %d, \"height\": %d,\n"
            "  \"pre_hud_draw_count\": %u,\n"
            "  \"pre_hud_boundary\": \"after_V_RenderView_before_GL_Set2D\",\n"
            "  \"color_format\": \"XRGB8888\", \"color_plane_available\": false,\n"
            "  \"depth_available\": false, \"motion_available\": false,\n"
            "  \"reactive_available\": false, \"reactive_fallback\": \"reject_all_history\",\n"
            "  \"temporal_inputs_valid\": false, \"history_reset\": true,\n"
            "  \"hardware_execution_verified\": false,\n"
            "  \"previous_camera_consecutive\": %s,\n"
            "  \"primary_view_count\": %u, \"mirror_view_present\": %s,\n"
            "  \"environment_map\": %s,\n"
            "  \"limitations\": [\"no_depth_or_motion_export\", "
            "\"viewmodel_and_transparency_in_pre_hud\", \"polyblend_in_pre_hud\", "
            "\"camera_cuts_not_classified\", \"camera_metadata_is_not_motion\"],\n"
            "  \"current_camera\": ",
            c->written, gl1.frame_count, c->limit, c->skip,
            c->written + 1 == c->limit ? "true" : "false", c->written,
            gl1.framebuffer.width, gl1.framebuffer.height, c->pre_hud_draw_count,
            previous_valid ? "true" : "false", c->primary_views,
            c->mirrored ? "true" : "false", c->environment_map ? "true" : "false");
    taau_write_camera(file, &c->current);
    fputs(",\n  \"previous_camera\": ", file);
    if (previous_valid)
        taau_write_camera(file, &c->previous);
    else
        fputs("null", file);
    fputs("\n}\n", file);
    int failed = ferror(file);
    if (fclose(file) != 0)
        failed = 1;
    if (failed) {
        if (!errno) errno = EIO;
        return -1;
    }
    ++c->written;
    if (c->written == c->limit)
        fprintf(stderr, "TAAU capture complete: %u frames in %s (rendering continues).\n",
                c->written, c->directory);
    return 0;
}

static void taau_finish_frame(void)
{
    gl1.taau.previous = gl1.taau.current;
}

static int begin_frame_drawing(void)
{
    taau_begin_frame();
    gl1.scene_capture = false;
#ifdef GROAD_BACKEND_SOFTWARE
    if (!gl1.taau.recording) {
        groad_context_begin_software_draw(gl1.ctx);
        groad_bind_framebuffer(gl1.ctx, &gl1.framebuffer);
        return 0;
    }
#endif
    groad_context_begin_build(gl1.ctx);
    if (groad_context_begin_scene(gl1.ctx) != 0) {
        int saved_errno = errno;
        groad_context_end_build(gl1.ctx);
        errno = saved_errno;
        return -1;
    }
    gl1.scene_capture = true;
    return 0;
}

static int finish_frame_drawing(void)
{
    if (gl1.scene_capture) {
        int rc = groad_context_end_scene(gl1.ctx);
        int saved_errno = errno;
        groad_context_end_build(gl1.ctx);
        gl1.scene_capture = false;
        errno = saved_errno;
        if (rc == 0)
            rc = taau_save_frame();
#ifdef GROAD_BACKEND_SOFTWARE
        /* Replay must not replace the live game's textures and matrices. */
        if (rc == 0)
            rc = groad_context_render_captured_reference(gl1.ctx, &gl1.framebuffer);
#endif
        return rc;
    }
#ifdef GROAD_BACKEND_SOFTWARE
    groad_context_end_software_draw(gl1.ctx);
#endif
    return 0;
}

static void set_error(GLenum error)
{
    if (gl1.error == GL_NO_ERROR) {
        gl1.error = error;
    }
}

static uint8_t float_to_unorm8(GLfloat value)
{
    if (value <= 0.0f) {
        return 0;
    }
    if (value >= 1.0f) {
        return 255;
    }
    return (uint8_t)lrintf(value * 255.0f);
}

static GLbitfield cap_bit(GLenum cap)
{
    switch (cap) {
    case GL_ALPHA_TEST:
        return ENABLE_ALPHA_TEST;
    case GL_BLEND:
        return ENABLE_BLEND;
    case GL_CULL_FACE:
        return ENABLE_CULL_FACE;
    case GL_DEPTH_TEST:
        return ENABLE_DEPTH_TEST;
    case GL_POLYGON_OFFSET_FILL:
        return ENABLE_POLYGON_OFFSET;
    case GL_TEXTURE_2D:
        return ENABLE_TEXTURE_2D;
    default:
        return 0;
    }
}

static bool map_cap(GLenum cap, enum groad_cap *out)
{
    switch (cap) {
    case GL_ALPHA_TEST:
        *out = GROAD_ALPHA_TEST;
        return true;
    case GL_BLEND:
        *out = GROAD_BLEND;
        return true;
    case GL_DEPTH_TEST:
        *out = GROAD_DEPTH_TEST;
        return true;
    case GL_TEXTURE_2D:
        *out = GROAD_TEXTURE_2D;
        return true;
    default:
        return false;
    }
}

static bool map_primitive(GLenum mode, enum groad_primitive *out)
{
    switch (mode) {
    case GL_TRIANGLES:
        *out = GROAD_TRIANGLES;
        return true;
    case GL_QUADS:
        *out = GROAD_QUADS;
        return true;
    case GL_TRIANGLE_STRIP:
        *out = GROAD_TRIANGLE_STRIP;
        return true;
    case GL_TRIANGLE_FAN:
        *out = GROAD_TRIANGLE_FAN;
        return true;
    case GL_POLYGON:
        *out = GROAD_POLYGON;
        return true;
    default:
        return false;
    }
}

int groad_gl1_attach(struct groad_context *ctx, struct groad_window *window)
{
    if (!ctx || !window || gl1.frame_active) {
        errno = EINVAL;
        return -1;
    }
#ifdef GROAD_TANG_LIVE
    groad_tang_present_destroy(gl1.tang);
#endif
    free(gl1.taau.directory);
    memset(&gl1, 0, sizeof(gl1));
    gl1.ctx = ctx;
    gl1.window = window;
    gl1.shade_model = GL_FLAT;
    gl1.cull_face = GL_FRONT;
    gl1.draw_buffer = GL_BACK;
    gl1.read_buffer = GL_BACK;
    return taau_capture_init();
}

void groad_gl1_detach(void)
{
    if (gl1.test_framebuffer) {
        (void)groad_gl1_drop_test_frame();
    }
    if (gl1.frame_active && gl1.window) {
        if (gl1.scene_capture) {
            (void)groad_context_end_scene(gl1.ctx);
            groad_context_end_build(gl1.ctx);
        }
#ifndef GROAD_TANG_LIVE
        groad_window_cancel_frame(gl1.window, &gl1.framebuffer);
#endif
    }
#ifdef GROAD_TANG_LIVE
    groad_tang_present_destroy(gl1.tang);
#endif
    free(gl1.taau.directory);
    memset(&gl1, 0, sizeof(gl1));
}

int groad_gl1_begin_frame(int width, int height)
{
    if (!gl1.ctx || !gl1.window || gl1.frame_active || width <= 0 ||
        height <= 0) {
        errno = EINVAL;
        return -1;
    }

    memset(&gl1.framebuffer, 0, sizeof(gl1.framebuffer));
#ifdef GROAD_TANG_LIVE
    if (!gl1.tang && groad_tang_present_create(&gl1.tang, gl1.ctx,
            gl1.window, (unsigned)width, (unsigned)height) != 0)
        return -1;
    if (groad_tang_present_begin(gl1.tang, &gl1.framebuffer) != 0)
        return -1;
#else
    if (groad_context_begin_window_frame(gl1.ctx, gl1.window,
                                         &gl1.framebuffer) != 0) {
        return -1;
    }
#endif
    if (begin_frame_drawing() != 0) {
#ifndef GROAD_TANG_LIVE
        groad_window_cancel_frame(gl1.window, &gl1.framebuffer);
#endif
        memset(&gl1.framebuffer, 0, sizeof(gl1.framebuffer));
        return -1;
    }
    gl1.frame_active = true;
    gl1.viewport[0] = gl1.viewport[1] = 0;
    gl1.viewport[2] = width;
    gl1.viewport[3] = height;
    groadViewport(gl1.ctx, 0, 0, width, height);
    return 0;
}

int groad_gl1_end_frame(void)
{
    int rc;

    if (!gl1.ctx || !gl1.window || !gl1.frame_active) {
        errno = EINVAL;
        return -1;
    }
    rc = finish_frame_drawing();
#ifdef GROAD_TANG_LIVE
    if (rc == 0)
        rc = groad_tang_present_end(gl1.tang, &gl1.framebuffer,
                                     (uint64_t)gl1.frame_count + 1u);
#elif defined(GROAD_BACKEND_SOFTWARE)
    if (rc == 0)
        rc = groad_context_frame_ready(gl1.ctx, &gl1.framebuffer);
    if (rc == 0) {
        groad_context_submit_frame(gl1.ctx, gl1.window);
    } else {
        groad_window_cancel_frame(gl1.window, &gl1.framebuffer);
    }
#else
    if (rc == 0) {
        rc = groad_context_present_captured_scene(
            gl1.ctx, gl1.window, &gl1.framebuffer);
    } else {
        groad_window_cancel_frame(gl1.window, &gl1.framebuffer);
    }
#endif
    gl1.frame_active = false;
    memset(&gl1.framebuffer, 0, sizeof(gl1.framebuffer));
    if (rc == 0) {
        taau_finish_frame();
        ++gl1.frame_count;
#if defined(GROAD_BACKEND_SOFTWARE)
        groad_context_finish_frame(gl1.ctx, gl1.frame_count);
#elif defined(GROAD_TANG_LIVE)
        if (groad_tang_present_async_enabled(gl1.tang)) {
            const uint64_t limit = groad_context_submission_limit(gl1.ctx);
            if (limit && gl1.frame_count >= limit) {
                rc = groad_tang_present_drain(gl1.tang);
            }
        } else {
            groad_context_finish_frame(gl1.ctx, gl1.frame_count);
        }
#endif
        if (rc == 0 && groad_context_should_stop(gl1.ctx)) {
            groad_window_set_should_close(gl1.window, true);
        }
    }
    return rc;
}

bool groad_gl1_frame_active(void)
{
    return gl1.frame_active;
}

unsigned groad_gl1_frame_count(void)
{
    return gl1.frame_count;
}

int groad_gl1_drain(void)
{
#ifdef GROAD_TANG_LIVE
    if (gl1.tang) {
        return groad_tang_present_drain(gl1.tang);
    }
#endif
    return 0;
}

unsigned groad_gl1_presented_frame_count(void)
{
#ifdef GROAD_TANG_LIVE
    if (groad_tang_present_async_enabled(gl1.tang)) {
        return (unsigned)groad_tang_present_completed(gl1.tang);
    }
#endif
    return gl1.frame_count;
}

int groad_gl1_attach_test_framebuffer(
    struct groad_context *ctx, const struct groad_framebuffer *fb)
{
    if (!ctx || !fb || !fb->pixels || gl1.frame_active ||
        fb->width <= 0 || fb->height <= 0 ||
        (uint64_t)(unsigned)fb->width * sizeof(uint32_t) > fb->stride ||
        fb->stride % sizeof(uint32_t) != 0 ||
        (uintptr_t)fb->pixels % _Alignof(uint32_t) != 0 ||
        (uint64_t)fb->stride * (unsigned)fb->height > SIZE_MAX) {
        errno = EINVAL;
        return -1;
    }
    free(gl1.taau.directory);
    memset(&gl1, 0, sizeof(gl1));
    gl1.ctx = ctx;
    gl1.framebuffer = *fb;
    gl1.test_framebuffer = true;
    gl1.shade_model = GL_FLAT;
    gl1.cull_face = GL_FRONT;
    gl1.draw_buffer = GL_BACK;
    gl1.read_buffer = GL_BACK;
    return taau_capture_init();
}

int groad_gl1_begin_test_frame(void)
{
    if (!gl1.ctx || !gl1.test_framebuffer || gl1.frame_active) {
        errno = EINVAL;
        return -1;
    }
    gl1.test_frame_ready = false;
    groad_context_begin_frame(gl1.ctx);
    if (begin_frame_drawing() != 0)
        return -1;
    gl1.frame_active = true;
    gl1.viewport[0] = gl1.viewport[1] = 0;
    gl1.viewport[2] = gl1.framebuffer.width;
    gl1.viewport[3] = gl1.framebuffer.height;
    groadViewport(gl1.ctx, 0, 0, gl1.framebuffer.width,
                  gl1.framebuffer.height);
    return 0;
}

int groad_gl1_execute_test_frame(void)
{
    int rc;

    if (!gl1.ctx || !gl1.test_framebuffer || !gl1.frame_active) {
        errno = EINVAL;
        return -1;
    }
    rc = finish_frame_drawing();
#ifdef GROAD_BACKEND_SOFTWARE
    if (rc == 0)
        rc = groad_context_frame_ready(gl1.ctx, &gl1.framebuffer);
#else
    if (rc == 0) {
        rc = groad_context_render_captured_scene(gl1.ctx, &gl1.framebuffer);
    }
#endif
    gl1.frame_active = false;
    gl1.test_frame_ready = false;
    if (rc == 0) {
        gl1.test_frame_ready = true;
        taau_finish_frame();
        ++gl1.frame_count;
        groad_context_finish_frame(gl1.ctx, gl1.frame_count);
    }
    /* Preserve the borrowed mapping for the production glReadPixels path.
     * In FPGA mode the UMD has already waited for the actual DRM fence. */
    return rc;
}

int groad_gl1_test_framebuffer_snapshot(struct groad_framebuffer *fb)
{
    if (!fb || !gl1.ctx || !gl1.test_framebuffer) {
        errno = EINVAL;
        return -1;
    }
    if (!gl1.test_frame_ready || gl1.frame_active) {
        errno = ENODATA;
        return -1;
    }
    *fb = gl1.framebuffer;
    return 0;
}

int groad_gl1_drop_test_frame(void)
{
    int rc = 0;

    if (!gl1.ctx || !gl1.test_framebuffer) {
        errno = EINVAL;
        return -1;
    }
    gl1.test_frame_ready = false;
    if (gl1.frame_active) {
        if (gl1.scene_capture) {
            rc = groad_context_end_scene(gl1.ctx);
            int saved_errno = errno;
            groad_context_end_build(gl1.ctx);
            gl1.scene_capture = false;
            errno = saved_errno;
        } else {
            groad_context_end_software_draw(gl1.ctx);
        }
        gl1.frame_active = false;
    }
    return rc;
}

int groad_gl1_tex_image_2d_indexed8(
    int width, int height, int row_stride, const uint8_t *indices,
    const uint8_t *palette_rgba, int transparent_index)
{
    if (!gl1.ctx || width <= 0 || height <= 0 || row_stride < width ||
        !indices || !palette_rgba) {
        set_error(GL_INVALID_VALUE);
        errno = EINVAL;
        return -1;
    }
    if (groadTexImage2DIndexed8(
            gl1.ctx, GROAD_TEXTURE_2D, width, height, row_stride, indices,
            palette_rgba, transparent_index) != 0) {
        set_error(GL_OUT_OF_MEMORY);
        return -1;
    }
    return 0;
}

void glViewport(GLint x, GLint y, GLsizei width, GLsizei height)
{
    GLint top_y;

    if (width < 0 || height < 0) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (gl1.ctx) {
        gl1.viewport[0] = x;
        gl1.viewport[1] = y;
        gl1.viewport[2] = width;
        gl1.viewport[3] = height;
        top_y = y;
        if (gl1.frame_active && gl1.framebuffer.height > 0) {
            top_y = gl1.framebuffer.height - y - height;
        }
        groadViewport(gl1.ctx, x, top_y, width, height);
    }
}

void glClearColor(GLclampf red, GLclampf green, GLclampf blue, GLclampf alpha)
{
    (void)alpha;
    if (gl1.ctx) {
        groadClearColor(gl1.ctx, float_to_unorm8(red),
                        float_to_unorm8(green), float_to_unorm8(blue));
    }
}

void glClear(GLbitfield mask)
{
    if ((mask & ~(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)) != 0) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (gl1.ctx && mask != 0) {
        groad_clear_buffers(gl1.ctx,
                            (mask & GL_COLOR_BUFFER_BIT) != 0,
                            (mask & GL_DEPTH_BUFFER_BIT) != 0);
    }
}

void glMatrixMode(GLenum mode)
{
    if (!gl1.ctx) {
        return;
    }
    if (mode == GL_MODELVIEW) {
        groadMatrixMode(gl1.ctx, GROAD_MODELVIEW);
    } else if (mode == GL_PROJECTION) {
        groadMatrixMode(gl1.ctx, GROAD_PROJECTION);
    } else {
        set_error(GL_INVALID_ENUM);
    }
}

void glLoadIdentity(void)
{
    if (gl1.ctx) {
        groadLoadIdentity(gl1.ctx);
    }
}

void glPushMatrix(void)
{
    if (gl1.ctx) {
        groadPushMatrix(gl1.ctx);
    }
}

void glPopMatrix(void)
{
    if (gl1.ctx) {
        groadPopMatrix(gl1.ctx);
    }
}

void glLoadMatrixf(const GLfloat *m)
{
    if (gl1.ctx && m) {
        groadLoadMatrixf(gl1.ctx, m);
    }
}

void glGetFloatv(GLenum pname, GLfloat *params)
{
    if (!gl1.ctx || !params) {
        return;
    }
    if (pname == GL_MODELVIEW_MATRIX) {
        groadGetFloatv(gl1.ctx, GROAD_MODELVIEW_MATRIX, params);
    } else if (pname == GL_PROJECTION_MATRIX) {
        groadGetFloatv(gl1.ctx, GROAD_PROJECTION_MATRIX, params);
    } else {
        set_error(GL_INVALID_ENUM);
    }
}

void glScalef(GLfloat x, GLfloat y, GLfloat z)
{
    if (gl1.ctx) {
        groadScalef(gl1.ctx, x, y, z);
    }
}

void glFrustum(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top,
               GLdouble near_value, GLdouble far_value)
{
    if (gl1.ctx) {
        groadFrustum(gl1.ctx, left, right, bottom, top,
                     near_value, far_value);
    }
}

void glOrtho(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top,
             GLdouble near_value, GLdouble far_value)
{
    if (gl1.ctx) {
        groadOrtho(gl1.ctx, left, right, bottom, top,
                   near_value, far_value);
    }
}

void glTranslatef(GLfloat x, GLfloat y, GLfloat z)
{
    if (gl1.ctx) {
        groadTranslatef(gl1.ctx, x, y, z);
    }
}

void glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z)
{
    if (gl1.ctx) {
        groadRotatef(gl1.ctx, angle, x, y, z);
    }
}

void glBegin(GLenum mode)
{
    enum groad_primitive primitive;

    if (!gl1.ctx) {
        return;
    }
    if (!map_primitive(mode, &primitive)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    groadBegin(gl1.ctx, primitive);
}

void glEnd(void)
{
    if (gl1.ctx) {
        groadEnd(gl1.ctx);
    }
}

void glVertex2f(GLfloat x, GLfloat y)
{
    if (gl1.ctx) {
        groadVertex3f(gl1.ctx, x, y, 0.0f);
    }
}

void glVertex3f(GLfloat x, GLfloat y, GLfloat z)
{
    if (gl1.ctx) {
        groadVertex3f(gl1.ctx, x, y, z);
    }
}

void glVertex3fv(const GLfloat *v)
{
    if (v) {
        glVertex3f(v[0], v[1], v[2]);
    }
}

void glColor3f(GLfloat red, GLfloat green, GLfloat blue)
{
    if (gl1.ctx) {
        groadColor4ub(gl1.ctx, float_to_unorm8(red),
                      float_to_unorm8(green), float_to_unorm8(blue), 255);
    }
}

void glColor4f(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha)
{
    if (gl1.ctx) {
        groadColor4ub(gl1.ctx, float_to_unorm8(red),
                      float_to_unorm8(green), float_to_unorm8(blue),
                      float_to_unorm8(alpha));
    }
}

void glColor4fv(const GLfloat *v)
{
    if (v) {
        glColor4f(v[0], v[1], v[2], v[3]);
    }
}

void glColor4ubv(const GLubyte *v)
{
    if (gl1.ctx && v) {
        groadColor4ub(gl1.ctx, v[0], v[1], v[2], v[3]);
    }
}

void glColor3ubv(const GLubyte *v)
{
    if (gl1.ctx && v) {
        groadColor4ub(gl1.ctx, v[0], v[1], v[2], 255);
    }
}

void glTexCoord2f(GLfloat s, GLfloat t)
{
    if (gl1.ctx) {
        groadTexCoord2f(gl1.ctx, s, t);
    }
}

void glTexCoord2fv(const GLfloat *v)
{
    if (v) {
        glTexCoord2f(v[0], v[1]);
    }
}

void glEnable(GLenum cap)
{
    enum groad_cap groad_capability;
    GLbitfield bit = cap_bit(cap);

    if (!bit) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    gl1.enabled |= bit;
    if (gl1.ctx && map_cap(cap, &groad_capability)) {
        groadEnable(gl1.ctx, groad_capability);
    }
}

void glDisable(GLenum cap)
{
    enum groad_cap groad_capability;
    GLbitfield bit = cap_bit(cap);

    if (!bit) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    gl1.enabled &= ~bit;
    if (gl1.ctx && map_cap(cap, &groad_capability)) {
        groadDisable(gl1.ctx, groad_capability);
    }
}

GLboolean glIsEnabled(GLenum cap)
{
    GLbitfield bit = cap_bit(cap);

    if (!bit) {
        set_error(GL_INVALID_ENUM);
        return GL_FALSE;
    }
    return (gl1.enabled & bit) ? GL_TRUE : GL_FALSE;
}

void glAlphaFunc(GLenum func, GLclampf ref)
{
    if (func < GL_NEVER || func > GL_ALWAYS) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (gl1.ctx) {
        groadAlphaFunc(gl1.ctx, (enum groad_compare_func)func, ref);
    }
}

void glBlendFunc(GLenum sfactor, GLenum dfactor)
{
    if (gl1.ctx &&
        groadBlendFunc(gl1.ctx, (enum groad_blend_factor)sfactor,
                       (enum groad_blend_factor)dfactor) != 0) {
        set_error(GL_INVALID_ENUM);
    }
}

void glDepthFunc(GLenum func)
{
    if (func < GL_NEVER || func > GL_ALWAYS) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (gl1.ctx) {
        groadDepthFunc(gl1.ctx, (enum groad_compare_func)func);
    }
}

void glDepthMask(GLboolean flag)
{
    if (gl1.ctx) {
        groadDepthMask(gl1.ctx, flag != GL_FALSE);
    }
}

void glDepthRange(GLclampd near_value, GLclampd far_value)
{
    if (gl1.ctx) {
        groadDepthRange(gl1.ctx, near_value, far_value);
    }
}

void glGenTextures(GLsizei count, GLuint *textures)
{
    if (count < 0 || !textures) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (gl1.ctx && groadGenTextures(gl1.ctx, count, textures) != 0) {
        set_error(GL_OUT_OF_MEMORY);
    }
}

void glBindTexture(GLenum target, GLuint texture)
{
    if (target != GL_TEXTURE_2D) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (gl1.ctx &&
        groadBindTexture(gl1.ctx, GROAD_TEXTURE_2D, texture) != 0) {
        set_error(GL_INVALID_VALUE);
    }
}

void glTexParameterf(GLenum target, GLenum pname, GLfloat param)
{
    if (target != GL_TEXTURE_2D) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (gl1.ctx &&
        groadTexParameterf(gl1.ctx, GROAD_TEXTURE_2D,
                           (enum groad_texture_parameter)pname, param) != 0) {
        set_error(GL_INVALID_ENUM);
    }
}

void glTexEnvf(GLenum target, GLenum pname, GLfloat param)
{
    if (gl1.ctx &&
        groadTexEnvf(gl1.ctx, (enum groad_texture_env_target)target,
                     (enum groad_texture_env_parameter)pname,
                     (enum groad_texture_env_mode)(GLenum)param) != 0) {
        set_error(GL_INVALID_ENUM);
    }
}

void glPixelStorei(GLenum pname, GLint param)
{
    if (gl1.ctx &&
        groadPixelStorei(gl1.ctx, (enum groad_pixel_store_parameter)pname,
                         param) != 0) {
        set_error(GL_INVALID_ENUM);
    }
}

void glTexImage2D(GLenum target, GLint level, GLint internal_format,
                  GLsizei width, GLsizei height, GLint border,
                  GLenum format, GLenum type, const GLvoid *pixels)
{
    if (target == GL_PROXY_TEXTURE_2D) {
        return;
    }
    if (target != GL_TEXTURE_2D || width < 0 || height < 0) {
        set_error(target == GL_TEXTURE_2D ? GL_INVALID_VALUE : GL_INVALID_ENUM);
        return;
    }
    if (gl1.ctx &&
        groadTexImage2D(gl1.ctx, GROAD_TEXTURE_2D, level, internal_format,
                        width, height, border, (enum groad_pixel_format)format,
                        (enum groad_pixel_type)type, pixels) != 0) {
        set_error(errno == ENOMEM ? GL_OUT_OF_MEMORY : GL_INVALID_VALUE);
    }
}

void glTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset,
                     GLsizei width, GLsizei height, GLenum format,
                     GLenum type, const GLvoid *pixels)
{
    if (target != GL_TEXTURE_2D || width < 0 || height < 0) {
        set_error(target == GL_TEXTURE_2D ? GL_INVALID_VALUE : GL_INVALID_ENUM);
        return;
    }
    if (gl1.ctx &&
        groadTexSubImage2D(gl1.ctx, GROAD_TEXTURE_2D, level, xoffset, yoffset,
                           width, height, (enum groad_pixel_format)format,
                           (enum groad_pixel_type)type, pixels) != 0) {
        set_error(GL_INVALID_VALUE);
    }
}

void glCullFace(GLenum mode)
{
    if (mode != GL_FRONT && mode != GL_BACK && mode != GL_FRONT_AND_BACK) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    gl1.cull_face = mode;
}

void glShadeModel(GLenum mode)
{
    if (mode != GL_FLAT && mode != GL_SMOOTH) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    gl1.shade_model = mode;
}

void glPolygonMode(GLenum face, GLenum mode)
{
    if ((face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) ||
        mode != GL_FILL) {
        set_error(GL_INVALID_ENUM);
    }
}

void glPolygonOffset(GLfloat factor, GLfloat units)
{
    (void)factor;
    (void)units;
}

void glHint(GLenum target, GLenum mode)
{
    if (target != GL_PERSPECTIVE_CORRECTION_HINT ||
        (mode != GL_FASTEST && mode != GL_NICEST && mode != GL_DONT_CARE)) {
        set_error(GL_INVALID_ENUM);
    }
}

void glDrawBuffer(GLenum mode)
{
    if (mode != GL_FRONT && mode != GL_BACK) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    gl1.draw_buffer = mode;
}

void glReadBuffer(GLenum mode)
{
    if (mode != GL_FRONT && mode != GL_BACK) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    gl1.read_buffer = mode;
}

void glReadPixels(GLint x, GLint y, GLsizei width, GLsizei height,
                  GLenum format, GLenum type, GLvoid *pixels)
{
    uint8_t *dst = pixels;
    int components;

    if (!pixels || width < 0 || height < 0 || type != GL_UNSIGNED_BYTE ||
        (format != GL_RGB && format != GL_RGBA)) {
        set_error(type == GL_UNSIGNED_BYTE ? GL_INVALID_VALUE : GL_INVALID_ENUM);
        return;
    }
    components = format == GL_RGB ? 3 : 4;
    memset(dst, 0, (size_t)width * (size_t)height * (size_t)components);
    if (!gl1.framebuffer.pixels) {
        return;
    }

    for (int row = 0; row < height; ++row) {
        int source_y = gl1.framebuffer.height - 1 - (y + row);

        if (source_y < 0 || source_y >= gl1.framebuffer.height) {
            continue;
        }
        const uint32_t *source = (const uint32_t *)(
            (const uint8_t *)gl1.framebuffer.pixels +
            (size_t)source_y * gl1.framebuffer.stride);
        for (int column = 0; column < width; ++column) {
            int source_x = x + column;
            uint8_t *pixel = dst +
                ((size_t)row * (size_t)width + (size_t)column) * components;

            if (source_x < 0 || source_x >= gl1.framebuffer.width) {
                continue;
            }
            uint32_t value = source[source_x];
            pixel[0] = (uint8_t)((value >> 16) & 0xffu);
            pixel[1] = (uint8_t)((value >> 8) & 0xffu);
            pixel[2] = (uint8_t)(value & 0xffu);
            if (components == 4) {
                pixel[3] = 255;
            }
        }
    }
}

void glGetIntegerv(GLenum pname, GLint *params)
{
    if (!params) {
        return;
    }
    switch (pname) {
    case GL_MAX_TEXTURE_SIZE:
        *params = 1024;
        break;
    case GL_MAX_TEXTURE_UNITS:
        *params = 1;
        break;
    default:
        *params = 0;
        set_error(GL_INVALID_ENUM);
        break;
    }
}

const GLubyte *glGetString(GLenum name)
{
    switch (name) {
    case GL_VENDOR:
        return (const GLubyte *)"GROAD";
    case GL_RENDERER:
#ifdef GROAD_BACKEND_SOFTWARE
        return (const GLubyte *)"GROAD CPU fixed-pipeline reference";
#else
        return (const GLubyte *)"KU5P fixed-pipeline rasterizer";
#endif
    case GL_VERSION:
        return (const GLubyte *)"1.1 GROAD";
    case GL_EXTENSIONS:
        return (const GLubyte *)"";
    default:
        set_error(GL_INVALID_ENUM);
        return NULL;
    }
}

GLenum glGetError(void)
{
    GLenum error = gl1.error;

    gl1.error = GL_NO_ERROR;
    return error;
}

void glFlush(void)
{
}

void glFinish(void)
{
    if (gl1.ctx && groad_context_flush(gl1.ctx) != 0) {
        set_error(GL_INVALID_OPERATION);
    }
}
