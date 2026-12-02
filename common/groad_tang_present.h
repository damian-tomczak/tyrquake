#ifndef GROAD_TANG_PRESENT_H
#define GROAD_TANG_PRESENT_H

#include "groad_umd.h"
#include "taau_geometry.h"

struct groad_tang_present;
struct groad_gl1_tang_ops;
extern const struct groad_gl1_tang_ops groad_tang_present_ops;

/* KU5P renders 640x360; Tang always produces a 1280x720 Wayland surface. */
int groad_tang_output_size(int *width, int *height);
int groad_tang_present_create(struct groad_tang_present **out,
                              struct groad_context *ctx,
                              struct groad_window *window,
                              unsigned input_width, unsigned input_height);
int groad_tang_present_begin(struct groad_tang_present *present,
                             struct groad_framebuffer *render);
/* READ_STREAM defaults to asynchronous owned input snapshots.
 * GROAD_TANG_ASYNC=0 keeps synchronous submission. Progress/drain publish later.
 * Asynchronous source frame IDs stay strictly increasing. */
int groad_tang_present_end(struct groad_tang_present *present,
                           const struct groad_framebuffer *render,
                           uint64_t frame_id);
/* These calls run on the window thread. Progress retires at most one queued
 * frame, optionally waiting for Tang. Drain retires every accepted frame. */
int groad_tang_present_progress(struct groad_tang_present *present, bool wait);
int groad_tang_present_drain(struct groad_tang_present *present);
/* Successful window submissions, independent of source frame ID numbering. */
uint64_t groad_tang_present_completed(const struct groad_tang_present *present);
unsigned groad_tang_present_pending(const struct groad_tang_present *present);
bool groad_tang_present_async_enabled(const struct groad_tang_present *present);
void groad_tang_present_destroy(struct groad_tang_present *present);

#endif
