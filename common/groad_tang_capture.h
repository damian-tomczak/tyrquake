/* SPDX-License-Identifier: GPL-2.0 */
#ifndef GROAD_TANG_CAPTURE_H
#define GROAD_TANG_CAPTURE_H
#include "groad_window.h"
#include <stdint.h>
struct groad_tang_capture;
int groad_tang_capture_create(struct groad_tang_capture **out);
int groad_tang_capture_input(struct groad_tang_capture *capture,
                             const struct groad_framebuffer *input,
                             uint64_t frame_id);
int groad_tang_capture_output(struct groad_tang_capture *capture,
                              const struct groad_framebuffer *output);
void groad_tang_capture_abort(struct groad_tang_capture *capture, int error);
void groad_tang_capture_destroy(struct groad_tang_capture *capture);
#endif
