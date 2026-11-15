/* SPDX-License-Identifier: GPL-2.0 */
#define _POSIX_C_SOURCE 200809L
#include "groad_tang_capture.h"
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct groad_tang_capture {
    char *directory;
    unsigned limit, skip, seen, written;
    bool active, aborted;
    uint64_t frame_id;
    int width, height;
};
static int number(const char *name, unsigned fallback, unsigned max, unsigned *out)
{
    const char *s = getenv(name); char *end;
    *out = fallback;
    if (!s) return 0;
    if (!*s || *s < '0' || *s > '9') { errno = EINVAL; return -1; }
    errno = 0; const unsigned long n = strtoul(s, &end, 10);
    if (errno || *end || n > max) { errno = EINVAL; return -1; }
    *out = (unsigned)n; return 0;
}
static FILE *new_file(struct groad_tang_capture *c, const char *name)
{
    const size_t size = strlen(c->directory) + strlen(name) + 2;
    char *path = malloc(size);
    if (!path) return NULL;
    (void)snprintf(path, size, "%s/%s", c->directory, name);
    const int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    const int saved = errno; free(path); errno = saved;
    if (fd < 0) return NULL;
    FILE *f = fdopen(fd, "wb");
    if (!f) { const int error = errno; (void)close(fd); errno = error; }
    return f;
}
static int finish(FILE *f)
{
    const bool error = ferror(f) != 0;
    const int result = fclose(f);
    if (error || result) { if (!errno) errno = EIO; return -1; }
    return 0;
}
static int plane(struct groad_tang_capture *c, const char *name,
                  const struct groad_framebuffer *fb)
{
    if (!fb || !fb->pixels || fb->width <= 0 || fb->height <= 0 ||
        fb->width > 8192 || fb->height > 8192 ||
        (uint64_t)(unsigned)fb->width * (unsigned)fb->height > 4194304 ||
        (uint64_t)(unsigned)fb->width * 4 > fb->stride ||
        (uint64_t)fb->stride * (unsigned)fb->height > SIZE_MAX) {
        errno = EINVAL; return -1;
    }
    FILE *f = new_file(c, name);
    if (!f) return -1;
    const size_t row = (size_t)fb->width * 4;
    for (int y = 0; y < fb->height; ++y)
        if (fwrite((const unsigned char *)fb->pixels + (size_t)y * fb->stride,
                    1, row, f) != row) break;
    return finish(f);
}
int groad_tang_capture_create(struct groad_tang_capture **out)
{
    if (!out) { errno = EINVAL; return -1; }
    *out = NULL;
    const char *path = getenv("GROAD_TANG_CAPTURE_DIR");
    if (!path || !*path) return 0;
    struct groad_tang_capture *c = calloc(1, sizeof *c);
    if (!c) return -1;
    if (number("GROAD_TANG_CAPTURE_FRAMES", 2, 120, &c->limit) || !c->limit ||
        number("GROAD_TANG_CAPTURE_SKIP", 0, 1000000, &c->skip)) {
        free(c); errno = EINVAL; return -1;
    }
    c->directory = strdup(path);
    if (!c->directory) { free(c); return -1; }
    if (mkdir(path, 0700)) { const int saved = errno; groad_tang_capture_destroy(c); errno = saved; return -1; }
    FILE *f = new_file(c, "capture.json");
    if (!f) goto error;
    fprintf(f, "{\"schema\":\"groad-tang-live-capture-v1\",\"requested_frames\":%u,"
               "\"skip\":%u,\"mode\":\"hardware-spatial\",\"flags\":1,"
               "\"trace_scope\":\"complete-frame-including-HUD\","
               "\"image_identity_verified\":false,\"timing_qualified\":false,"
               "\"capture_hashes_computed\":false}\n", c->limit, c->skip);
    if (finish(f)) goto error;
    *out = c; return 0;
error:
    { const int saved = errno; groad_tang_capture_destroy(c); errno = saved; return -1; }
}
int groad_tang_capture_input(struct groad_tang_capture *c,
                             const struct groad_framebuffer *fb, uint64_t frame_id)
{
    if (!c) return 0;
    if (c->active || c->aborted) { errno = EIO; return -1; }
    if (!frame_id) { errno = EINVAL; return -1; }
    if (c->written == c->limit) return 0;
    if (c->seen++ < c->skip) return 0;
    c->active = true; c->frame_id = frame_id;
    char name[64]; (void)snprintf(name, sizeof name, "frame-%06u-input.xrgb", c->written);
    if (plane(c, name, fb)) return -1;
    c->width = fb->width; c->height = fb->height;
    return 0;
}
int groad_tang_capture_output(struct groad_tang_capture *c,
                              const struct groad_framebuffer *fb)
{
    if (!c || !c->active) return 0;
    char name[64]; (void)snprintf(name, sizeof name, "frame-%06u-output.xrgb", c->written);
    if (plane(c, name, fb)) return -1;
    (void)snprintf(name, sizeof name, "frame-%06u.json", c->written);
    FILE *f = new_file(c, name);
    if (!f) return -1;
    fprintf(f, "{\"schema\":\"groad-tang-live-frame-v1\",\"complete\":true,"
               "\"sequence_index\":%u,\"frame_id\":%" PRIu64 ",\"groad_source_frame_index\":%" PRIu64 ",\"flags\":1,"
               "\"mode\":\"hardware-spatial\",\"history_weight\":0,"
               "\"depth_valid\":false,\"motion_valid\":false,\"temporal\":false,"
               "\"jitter_x\":0,\"jitter_y\":0,"
               "\"input\":{\"file\":\"frame-%06u-input.xrgb\",\"width\":%d,\"height\":%d,\"bytes\":%" PRIu64 "},"
               "\"output\":{\"file\":\"frame-%06u-output.xrgb\",\"width\":%d,\"height\":%d,\"bytes\":%" PRIu64 "},"
               "\"source\":\"completed-KU5P-C2H-color\",\"output_source\":\"Tang-readback-after-EXEC-and-RELEASE\","
               "\"trace_scope\":\"complete-frame-including-HUD\","
               "\"presentation_verified\":false,\"image_identity_verified\":false,"
               "\"hardware_identity_cryptographically_bound\":false}\n",
               c->written, c->frame_id, c->frame_id - 1, c->written, c->width, c->height,
               (uint64_t)(unsigned)c->width * (unsigned)c->height * 4,
               c->written, fb->width, fb->height,
               (uint64_t)(unsigned)fb->width * (unsigned)fb->height * 4);
    if (finish(f)) return -1;
    c->active = false; ++c->written;
    if (c->written == c->limit) {
        f = new_file(c, "complete.json");
        if (!f) return -1;
        fprintf(f, "{\"schema\":\"groad-tang-live-complete-v1\",\"complete\":true,\"frames\":%u}\n", c->written);
        if (finish(f)) return -1;
    }
    return 0;
}
void groad_tang_capture_abort(struct groad_tang_capture *c, int error)
{
    if (!c || c->aborted) return;
    const int saved = errno;
    c->aborted = true;
    FILE *f = new_file(c, "failure.json");
    if (f) {
        fprintf(f, "{\"schema\":\"groad-tang-live-failure-v1\",\"errno\":%d,"
                   "\"sealed_frames\":%u,\"partial_input\":%s,\"frame_id\":%" PRIu64 "}\n",
                   error, c->written, c->active ? "true" : "false", c->frame_id);
        (void)finish(f);
    }
    errno = saved;
}
void groad_tang_capture_destroy(struct groad_tang_capture *c)
{ if (c) { free(c->directory); free(c); } }
