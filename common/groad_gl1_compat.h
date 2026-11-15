#ifndef GROAD_GL1_COMPAT_H
#define GROAD_GL1_COMPAT_H

#include <stdbool.h>
#include <stdint.h>

struct groad_context;
struct groad_window;
struct groad_framebuffer;

int groad_gl1_attach(struct groad_context *ctx, struct groad_window *window);
void groad_gl1_detach(void);
int groad_gl1_begin_frame(int width, int height);
int groad_gl1_end_frame(void);
bool groad_gl1_frame_active(void);
unsigned groad_gl1_frame_count(void);
/* Flush submitted Tang jobs before final accounting or context destruction. */
int groad_gl1_drain(void);
unsigned groad_gl1_presented_frame_count(void);

/* Optional GROAD_TAAU_CAPTURE_DIR sequence recording. These hooks only record
 * metadata and a draw-prefix boundary; they never change projection jitter. */
void groad_gl1_taau_view(const float origin[3], const float angles[3],
                         float fov_x, float fov_y, double time,
                         bool mirrored, bool environment_map);
int groad_gl1_taau_pre_hud(void);

/* Offscreen test transport for the production gl* entry points. The caller
 * selects the context backend first. CPU pixels remain caller-owned; FPGA
 * pixels must come from groad_context_begin_offscreen_frame() and remain
 * context-owned. Neither pixels nor context may be released before detach.
 * These hooks never submit implicitly through glFlush/glFinish/glReadPixels.
 * Like the window path, CPU draws immediately; FPGA captures a scene and
 * executes it only at explicit submit. Compile with the same backend define.
 */
int groad_gl1_attach_test_framebuffer(
    struct groad_context *ctx, const struct groad_framebuffer *fb);
int groad_gl1_begin_test_frame(void);
int groad_gl1_execute_test_frame(void);
/* Copy the borrowed framebuffer description after a successful execution.
 * This does not copy pixels or execute queued drawing. */
int groad_gl1_test_framebuffer_snapshot(struct groad_framebuffer *fb);
/* End an active frame without submission; keep the attachment for reuse.
 * CPU writes already performed are retained. */
int groad_gl1_drop_test_frame(void);

int groad_gl1_tex_image_2d_indexed8(
    int width, int height, int row_stride, const uint8_t *indices,
    const uint8_t *palette_rgba, int transparent_index);

#endif
