#ifndef GROAD_GL1_COMPAT_H
#define GROAD_GL1_COMPAT_H

#include <stdbool.h>
#include <stdint.h>

struct groad_context;
struct groad_window;
struct groad_framebuffer;

struct groad_tang_present;

/* The Tang executable owns its firmware-specific transport. The adapter
 * borrows this immutable table until detach and owns the presenter instance. */
struct groad_gl1_tang_ops {
    int (*create)(struct groad_tang_present **, struct groad_context *,
                  struct groad_window *, unsigned width, unsigned height);
    int (*begin)(struct groad_tang_present *, struct groad_framebuffer *);
    int (*end)(struct groad_tang_present *, const struct groad_framebuffer *, uint64_t frame_id);
    int (*drain)(struct groad_tang_present *);
    uint64_t (*completed)(const struct groad_tang_present *);
    bool (*async_enabled)(const struct groad_tang_present *);
    void (*destroy)(struct groad_tang_present *);
};

int groad_gl1_attach(struct groad_context *ctx, struct groad_window *window);
int groad_gl1_attach_tang(struct groad_context *ctx, struct groad_window *window,
                          const struct groad_gl1_tang_ops *ops);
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
 * Reads and glFinish may synchronously render a prefix. Drawing can then
 * continue in the same frame; explicit execution finishes that frame.
 */
int groad_gl1_attach_test_framebuffer(
    struct groad_context *ctx, const struct groad_framebuffer *fb);
int groad_gl1_begin_test_frame(void);
int groad_gl1_execute_test_frame(void);
uint64_t groad_gl1_test_completed_submissions(void);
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
