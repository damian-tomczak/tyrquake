#define _POSIX_C_SOURCE 200809L
#include "groad_tang_present.h"
#include "groad_gl1_compat.h"
#include "groad_tang_capture.h"
#include "taau_live.h"
#include "taau_native_live.h"
#include "taau_profile_log.h"
#ifdef GROAD_TANG_BULK
#include "taau_bulk_live.h"
#endif

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(GROAD_TANG_READ_STREAM) && defined(GROAD_TANG_DMABUF)
#define TANG_ASYNC_SUPPORTED 1
#include <pthread.h>
#endif

enum present_phase {
    PERF_RENDER, PERF_CAPTURE_INPUT, PERF_ACQUIRE, PERF_TANG,
    PERF_CAPTURE_OUTPUT, PERF_READY, PERF_SUBMIT,
#ifdef GROAD_TANG_DMABUF
    PERF_CPU_READ_BEGIN, PERF_CPU_READ_END,
#endif
    PERF_PHASE_COUNT
};
struct present_profile {
    bool enabled, valid;
    uint64_t start, ns[PERF_PHASE_COUNT];
    const char *stage;
};

#ifdef TANG_ASYNC_SUPPORTED
enum job_state { JOB_FREE, JOB_QUEUED, JOB_RUNNING, JOB_DONE };
struct present_job {
    unsigned char *snapshot;
    struct groad_framebuffer input, output;
    struct present_profile profile;
    uint64_t frame_id, render_begin, render_end, queued_at;
    uint64_t worker_begin, worker_end, snapshot_ns, handoff_ns, submitted_at;
    enum job_state state;
    unsigned output_slot;
    int error;
};
#endif

struct groad_tang_present {
    struct groad_context *ctx;
    struct groad_window *window;
    struct taau_live *client;
    struct groad_tang_capture *capture;
#ifdef GROAD_TANG_DMABUF
    struct taau_present_buffer buffers[2];
#endif
    unsigned input_width, input_height, output_width, output_height;
    bool failed, profile, async;
    int failure_errno;
    uint64_t completed;
#ifdef TANG_ASYNC_SUPPORTED
    struct present_job jobs[2];
    pthread_t worker;
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    unsigned head, tail, job_count;
    bool worker_started, worker_stop;
    int worker_error;
    uint64_t last_frame_id, accepted;
#endif
};
static const char *const present_phase_names[PERF_PHASE_COUNT] = {
    "ku5p_render_readback", "capture_input", "window_acquire", "tang_process",
    "capture_output", "frame_ready", "present_submit",
#ifdef GROAD_TANG_DMABUF
    "output_cpu_read_begin", "output_cpu_read_end"
#endif
};

static uint64_t profile_clock(struct present_profile *profile)
{
    const int saved = errno;
    struct timespec t;
    uint64_t result = 0;
    if (profile->enabled) {
        if (clock_gettime(CLOCK_MONOTONIC, &t) || t.tv_sec < 0 || t.tv_nsec < 0 ||
            t.tv_nsec >= 1000000000L || (uint64_t)t.tv_sec > UINT64_MAX / UINT64_C(1000000000))
            profile->valid = false;
        else {
            result = (uint64_t)t.tv_sec * UINT64_C(1000000000);
            if ((uint64_t)t.tv_nsec > UINT64_MAX - result) profile->valid = false;
            else result += (uint64_t)t.tv_nsec;
        }
    }
    errno = saved;
    return result;
}

static void profile_phase_end(struct present_profile *profile, unsigned phase, uint64_t start)
{
    const uint64_t end = profile_clock(profile);
    if (profile->enabled && profile->valid) {
        if (end < start) profile->valid = false;
        else profile->ns[phase] = end - start;
    }
}

static void profile_finish(struct present_profile *profile, uint64_t frame_id, int result)
{
    const int saved = errno;
    if (profile->enabled) {
        const uint64_t end = profile_clock(profile);
        uint64_t sum = 0, total = 0;
        if (end < profile->start) profile->valid = false;
        else total = end - profile->start;
        for (unsigned i = 0; i < PERF_PHASE_COUNT; ++i) {
            if (profile->ns[i] > UINT64_MAX - sum) profile->valid = false;
            else sum += profile->ns[i];
        }
        if (sum > total) profile->valid = false;
        struct taau_profile_line line;
        taau_profile_line_init(&line);
        taau_profile_line_add(&line,
            "TAAU_PROFILE {\"schema\":\"groad-taau-present-profile-v1\","
#ifdef GROAD_TANG_READ_STREAM
            "\"output_transport\":\"dmabuf-v6\","
#elif defined(GROAD_TANG_HOST_BURST)
            "\"output_transport\":\"dmabuf-v5\","
#elif defined(GROAD_TANG_DMABUF)
            "\"output_transport\":\"dmabuf-v4\","
#endif
            "\"frame_id\":\"0x%016" PRIx64 "\",\"result\":\"%s\",\"errno\":%d,"
            "\"failed_phase\":\"%s\",\"timing_valid\":%s,\"overflow\":false,"
            "\"total_ns\":%" PRIu64 ",\"phases_ns\":{",
            frame_id, result ? "error" : "success", result ? saved : 0,
            result ? profile->stage : "", profile->valid ? "true" : "false", total);
        for (unsigned i = 0; i < PERF_PHASE_COUNT; ++i)
            taau_profile_line_add(&line, "%s\"%s\":%" PRIu64,
                                   i ? "," : "", present_phase_names[i], profile->ns[i]);
        taau_profile_line_add(&line,
            ",\"overhead\":%" PRIu64 "},\"scope\":\"present_end CPU wall; "
            "render includes KU5P fence/C2H; submit is not display latency\"}\n",
            profile->valid ? total - sum : 0);
        taau_profile_line_emit(&line);
    }
    errno = saved;
}

#ifdef TANG_ASYNC_SUPPORTED
static void async_profile_finish(struct groad_tang_present *p,
                                  struct present_job *job, int result)
{
    const int saved = errno;
    struct present_profile *profile = &job->profile;
    if (profile->enabled) {
        const uint64_t end = job->submitted_at ? job->submitted_at : profile_clock(profile);
        uint64_t sum = job->snapshot_ns, total = 0;
        if (job->handoff_ns > UINT64_MAX - sum) profile->valid = false;
        else sum += job->handoff_ns;
        if (end < profile->start) profile->valid = false;
        else total = end - profile->start;
        for (unsigned i = 0; i < PERF_PHASE_COUNT; ++i) {
            if (profile->ns[i] > UINT64_MAX - sum) profile->valid = false;
            else sum += profile->ns[i];
        }
        if (sum > total || job->worker_begin < job->queued_at ||
            job->worker_end < job->worker_begin) profile->valid = false;
        struct taau_profile_line line;
        taau_profile_line_init(&line);
        taau_profile_line_add(&line,
            "TAAU_PROFILE {\"schema\":\"groad-taau-present-async-profile-v1\","
            "\"output_transport\":\"dmabuf-v6\",\"frame_id\":\"0x%016" PRIx64 "\","
            "\"result\":\"%s\",\"errno\":%d,\"failed_phase\":\"%s\","
            "\"timing_valid\":%s,\"overflow\":false,\"total_ns\":%" PRIu64 ","
            "\"latency_ns\":%" PRIu64 ",\"completed_frames\":%" PRIu64 ","
            "\"accepted_frames\":%" PRIu64 ",\"pending_frames\":%u,"
            "\"render_begin_ns\":%" PRIu64 ",\"render_end_ns\":%" PRIu64 ","
            "\"queued_ns\":%" PRIu64 ",\"worker_begin_ns\":%" PRIu64 ","
            "\"worker_end_ns\":%" PRIu64 ",\"submitted_ns\":%" PRIu64 ","
            "\"source_snapshot_ns\":%" PRIu64 ",\"handoff_wait_ns\":%" PRIu64 ","
            "\"input_cpu_copy_bytes\":%u,"
            "\"output_cpu_copy_bytes\":0,\"phases_ns\":{",
            job->frame_id, result ? "error" : "success", result ? saved : 0,
            result ? profile->stage : "", profile->valid ? "true" : "false",
            total, total, p->completed, p->accepted,
            p->job_count - (result ? 0u : 1u), job->render_begin, job->render_end,
            job->queued_at, job->worker_begin, job->worker_end, job->submitted_at,
            job->snapshot_ns, job->handoff_ns,
            job->input.pixels ? TAAU_INPUT_WIDTH * TAAU_INPUT_HEIGHT * 4u : 0u);
        for (unsigned i = 0; i < PERF_PHASE_COUNT; ++i)
            taau_profile_line_add(&line, "%s\"%s\":%" PRIu64,
                i ? "," : "", present_phase_names[i], profile->ns[i]);
        taau_profile_line_add(&line,
            ",\"source_snapshot\":%" PRIu64 ",\"handoff_wait\":%" PRIu64 ","
            "\"overhead\":%" PRIu64 "},"
            "\"scope\":\"per-job render-to-submit wall latency; "
            "includes previous-frame handoff and queue residence; jobs overlap; "
            "output is direct DMA-BUF\"}\n",
            job->snapshot_ns, job->handoff_ns, profile->valid ? total - sum : 0);
        taau_profile_line_emit(&line);
    }
    errno = saved;
}

static void *tang_worker(void *argument)
{
    struct groad_tang_present *p = argument;
    unsigned next = 0;
    pthread_mutex_lock(&p->mutex);
    for (;;) {
        struct present_job *job = &p->jobs[next];
        while (!p->worker_stop && job->state != JOB_QUEUED) {
            const int error = pthread_cond_wait(&p->changed, &p->mutex);
            if (error) {
                p->worker_error = error;
                p->worker_stop = true;
            }
        }
        if (p->worker_stop) break;
        job->state = JOB_RUNNING;
        pthread_mutex_unlock(&p->mutex);
        job->profile.stage = present_phase_names[PERF_TANG];
        job->worker_begin = profile_clock(&job->profile);
        const int result = taau_live_process_present(p->client, job->input.pixels,
            job->input.stride, job->output_slot, job->frame_id);
        const int error = result ? (errno ? errno : EIO) : 0;
        job->worker_end = profile_clock(&job->profile);
        profile_phase_end(&job->profile, PERF_TANG, job->worker_begin);
        pthread_mutex_lock(&p->mutex);
        job->error = error;
        job->state = JOB_DONE;
        if (result) {
            p->worker_error = error;
            p->worker_stop = true;
        }
        pthread_cond_broadcast(&p->changed);
        next = (next + 1u) % 2u;
    }
    pthread_cond_broadcast(&p->changed);
    pthread_mutex_unlock(&p->mutex);
    return NULL;
}

static int stop_worker(struct groad_tang_present *p)
{
    if (!p->worker_started) return 0;
    pthread_mutex_lock(&p->mutex);
    p->worker_stop = true;
    pthread_cond_broadcast(&p->changed);
    pthread_mutex_unlock(&p->mutex);
    /* An active ioctl owns DMA lifetime. Wait for its ordinary completion. */
    const int error = pthread_join(p->worker, NULL);
    if (error) { errno = error; return -1; }
    p->worker_started = false;
    return 0;
}

static int async_fail(struct groad_tang_present *p, int error)
{
    if (!p->failed) {
        p->failure_errno = error ? error : EIO;
        p->failed = true;
        groad_tang_capture_abort(p->capture, p->failure_errno);
    }
    if (stop_worker(p) == 0) {
        for (unsigned i = 0; i < 2u; ++i) {
            if (p->jobs[i].state != JOB_FREE)
                groad_window_cancel_frame(p->window, &p->jobs[i].output);
            p->jobs[i].state = JOB_FREE;
        }
        p->job_count = 0;
    }
    errno = p->failure_errno;
    return -1;
}

static int start_worker(struct groad_tang_present *p)
{
    int error = pthread_mutex_init(&p->mutex, NULL);
    if (error) { errno = error; return -1; }
    error = pthread_cond_init(&p->changed, NULL);
    if (error) {
        pthread_mutex_destroy(&p->mutex);
        errno = error;
        return -1;
    }
    for (unsigned i = 0; i < 2u; ++i) {
        p->jobs[i].snapshot = malloc((size_t)TAAU_INPUT_WIDTH * TAAU_INPUT_HEIGHT * 4u);
        if (!p->jobs[i].snapshot) goto fail;
    }
    error = pthread_create(&p->worker, NULL, tang_worker, p);
    if (error) { errno = error; goto fail; }
    p->worker_started = true;
    return 0;
fail:
    error = errno;
    for (unsigned i = 0; i < 2u; ++i) free(p->jobs[i].snapshot);
    pthread_cond_destroy(&p->changed);
    pthread_mutex_destroy(&p->mutex);
    errno = error;
    return -1;
}

static int publish_job(struct groad_tang_present *p, struct present_job *job)
{
    struct present_profile *profile = &job->profile;
#define ASYNC_STEP(phase, expression) do { \
        profile->stage = present_phase_names[phase]; \
        const uint64_t start = profile_clock(profile); \
        const int result = (expression); \
        const int saved = errno; \
        profile_phase_end(profile, phase, start); \
        errno = saved; \
        if (result) goto fail; \
    } while (0)
    /* Capture input and output together on the window thread. The capture
     * writer has one active frame and uses the immutable queued snapshot. */
    ASYNC_STEP(PERF_CAPTURE_INPUT,
        groad_tang_capture_input(p->capture, &job->input, job->frame_id));
    ASYNC_STEP(PERF_CPU_READ_BEGIN,
        groad_window_frame_cpu_access(p->window, &job->output, true));
    ASYNC_STEP(PERF_CAPTURE_OUTPUT,
        groad_tang_capture_output(p->capture, &job->output));
    ASYNC_STEP(PERF_READY, groad_context_frame_ready(p->ctx, &job->output));
    ASYNC_STEP(PERF_CPU_READ_END,
        groad_window_frame_cpu_access(p->window, &job->output, false));
    ASYNC_STEP(PERF_SUBMIT, groad_window_submit_frame(p->window, &job->output));
    job->submitted_at = profile_clock(profile);
    ++p->completed;
    groad_context_finish_presented_frame(p->ctx, (unsigned)p->completed);
    async_profile_finish(p, job, 0);
#undef ASYNC_STEP
    return 0;
fail:
    async_profile_finish(p, job, -1);
    return async_fail(p, errno);
}

static int enqueue_frame(struct groad_tang_present *p,
                          const struct groad_framebuffer *render, uint64_t frame_id)
{
    if (!frame_id || frame_id <= p->last_frame_id)
        return async_fail(p, EINVAL);
    if (p->accepted == UINT_MAX) return async_fail(p, EOVERFLOW);
    if (groad_tang_present_progress(p, false)) return -1;
    struct present_job *job = &p->jobs[p->tail];
    pthread_mutex_lock(&p->mutex);
    unsigned char *snapshot = job->snapshot;
    memset(job, 0, sizeof *job);
    job->snapshot = snapshot;
    pthread_mutex_unlock(&p->mutex);
    job->frame_id = frame_id;
    job->profile = (struct present_profile){.enabled = p->profile, .valid = true,
                                           .stage = "ku5p_render_readback"};
    struct present_profile *profile = &job->profile;
    profile->start = profile_clock(profile);
    job->render_begin = profile_clock(profile);
    if (groad_context_render_captured_scene(p->ctx, render)) goto fail;
    job->render_end = profile_clock(profile);
    profile_phase_end(profile, PERF_RENDER, job->render_begin);
    profile->stage = "source_snapshot";
    const uint64_t snapshot_start = profile_clock(profile);
    const size_t row_bytes = (size_t)p->input_width * 4u;
    if (!render->pixels || render->stride < row_bytes ||
        render->width != (int)p->input_width || render->height != (int)p->input_height) {
        errno = EPROTO;
        goto fail;
    }
    for (unsigned y = 0; y < p->input_height; ++y)
        memcpy(snapshot + (size_t)y * row_bytes,
            (const unsigned char *)render->pixels + (size_t)y * render->stride, row_bytes);
    const uint64_t snapshot_end = profile_clock(profile);
    if (snapshot_end < snapshot_start) profile->valid = false;
    else job->snapshot_ns = snapshot_end - snapshot_start;
    job->input = (struct groad_framebuffer){.pixels = snapshot, .stride = (unsigned)row_bytes,
        .width = (int)p->input_width, .height = (int)p->input_height};
    /* A compositor may retain its current front buffer until the next submit.
     * Publish older Tang output before a blocking acquire of the other slot.
     * Its processing has already overlapped this frame's render and snapshot. */
    const uint64_t handoff_start = profile_clock(profile);
    while (p->job_count)
        if (groad_tang_present_progress(p, true)) return -1;
    const uint64_t handoff_end = profile_clock(profile);
    if (handoff_end < handoff_start) profile->valid = false;
    else job->handoff_ns = handoff_end - handoff_start;
    profile->stage = present_phase_names[PERF_ACQUIRE];
    const uint64_t acquire_start = profile_clock(profile);
    if (groad_window_begin_dma_frame(p->window, &job->output)) goto fail;
    profile_phase_end(profile, PERF_ACQUIRE, acquire_start);
    if (job->output.width != (int)p->output_width ||
        job->output.height != (int)p->output_height) { errno = EPROTO; goto cancel; }
    if (job->output.handle == &p->buffers[0]) job->output_slot = 0;
    else if (job->output.handle == &p->buffers[1]) job->output_slot = 1;
    else { errno = EPROTO; goto cancel; }
    pthread_mutex_lock(&p->mutex);
    if (p->worker_error || p->worker_stop) {
        const int error = p->worker_error ? p->worker_error : EIO;
        pthread_mutex_unlock(&p->mutex);
        errno = error;
        goto cancel;
    }
    job->queued_at = profile_clock(profile);
    job->state = JOB_QUEUED;
    p->tail = (p->tail + 1u) % 2u;
    ++p->job_count;
    ++p->accepted;
    p->last_frame_id = frame_id;
    pthread_cond_broadcast(&p->changed);
    pthread_mutex_unlock(&p->mutex);
    return 0;
cancel: {
    const int saved = errno;
    groad_window_cancel_frame(p->window, &job->output);
    errno = saved;
}
fail:
    async_profile_finish(p, job, -1);
    return async_fail(p, errno);
}
#endif

int groad_tang_output_size(int *width, int *height)
{
    if (!width || !height) { errno = EINVAL; return -1; }
    *width = TAAU_OUTPUT_WIDTH;
    *height = TAAU_OUTPUT_HEIGHT;
    return 0;
}

#ifdef GROAD_TANG_DMABUF
static int create_present_buffers(struct groad_tang_present *p,
                                  struct groad_window *window,
                                  const char *device)
{
    struct groad_window_surface_layout layout;
    struct groad_window_dmabuf imported[2] = {0};

    if (groad_window_get_surface_layout(window, &layout)) return -1;
    if (layout.content_width != TAAU_OUTPUT_WIDTH ||
        layout.content_height != TAAU_OUTPUT_HEIGHT ||
        layout.surface_width != TAAU_OUTPUT_WIDTH ||
        layout.content_y > 48u ||
        layout.surface_height != TAAU_OUTPUT_HEIGHT + layout.content_y) {
        errno = EINVAL; return -1;
    }
    if (taau_native_live_create_present(&p->client, device,
                                        layout.surface_height,
                                        layout.content_y)) return -1;
    for (unsigned i = 0; i < 2u; ++i) {
        struct taau_present_buffer *buffer = &p->buffers[i];
        if (taau_live_present_buffer(p->client, i, buffer)) return -1;
        if (buffer->fd < 0 || !buffer->map || buffer->slot != i ||
            buffer->width != layout.surface_width ||
            buffer->height != layout.surface_height ||
            buffer->content_y != layout.content_y ||
            buffer->stride != TAAU_OUTPUT_WIDTH * 4u ||
            buffer->size < (size_t)buffer->stride * buffer->height) {
            errno = EPROTO; return -1;
        }
        imported[i].fd = buffer->fd;
        imported[i].map = buffer->map;
        imported[i].size = buffer->size;
        imported[i].width = buffer->width;
        imported[i].height = buffer->height;
        imported[i].stride = buffer->stride;
        imported[i].modifier = 0; /* DRM_FORMAT_MOD_LINEAR */
        imported[i].handle = buffer;
    }
    return groad_window_import_dmabufs(window, imported, 2u);
}
#endif

int groad_tang_present_create(struct groad_tang_present **out,
                              struct groad_context *ctx,
                              struct groad_window *window,
                              unsigned input_width, unsigned input_height)
{
    struct groad_framebuffer surface;
    const char *device = getenv("GROAD_TANG_DEVICE");
    int width, height;
    if (!out || !ctx || !window) {
        errno = EINVAL; return -1;
    }
    *out = NULL;
    const char *async_env = getenv("GROAD_TANG_ASYNC");
    if (async_env && strcmp(async_env, "0") && strcmp(async_env, "1")) {
        errno = EINVAL;
        return -1;
    }
#ifdef TANG_ASYNC_SUPPORTED
    const bool async_requested = !async_env || !strcmp(async_env, "1");
#else
    const bool async_requested = async_env && !strcmp(async_env, "1");
    if (async_requested) { errno = ENOTSUP; return -1; }
#endif
    if (input_width != TAAU_INPUT_WIDTH || input_height != TAAU_INPUT_HEIGHT) {
        errno = EINVAL; return -1;
    }
    if (!device || !*device || groad_tang_output_size(&width, &height) ||
        groad_window_get_framebuffer_info(window, &surface) ||
        surface.width != width || surface.height != height) {
        errno = EINVAL; return -1;
    }
    struct groad_tang_present *p = calloc(1, sizeof *p);
    if (!p) return -1;
    const char *profile = getenv("GROAD_TANG_PROFILE");
    p->profile = profile && !strcmp(profile, "1");
    if (groad_tang_capture_create(&p->capture)) {
        const int saved = errno; free(p); errno = saved; return -1;
    }
#ifdef GROAD_TANG_DMABUF
    const int create_rc = create_present_buffers(p, window, device);
#elif defined(GROAD_TANG_BULK)
    const int create_rc = taau_bulk_live_create(&p->client, device, input_width, input_height,
                                               (unsigned)width, (unsigned)height);
#else
    const int create_rc = taau_native_live_create(&p->client, device, input_width, input_height,
                                                 (unsigned)width, (unsigned)height);
#endif
    if (create_rc) {
        int saved = errno; taau_live_destroy(p->client);
        groad_tang_capture_abort(p->capture, saved);
        groad_tang_capture_destroy(p->capture); free(p); errno = saved; return -1;
    }
    p->ctx = ctx; p->window = window;
    p->input_width = input_width; p->input_height = input_height;
    p->output_width = (unsigned)width; p->output_height = (unsigned)height;
    p->async = async_requested;
#ifdef TANG_ASYNC_SUPPORTED
    if (p->async && start_worker(p)) {
        const int saved = errno;
        taau_live_destroy(p->client);
        groad_tang_capture_abort(p->capture, saved);
        groad_tang_capture_destroy(p->capture);
        free(p);
        errno = saved;
        return -1;
    }
#endif
    *out = p;
    fprintf(stderr, "Quake Tang: KU5P %ux%u -> Tang %ux%u -> Wayland; "
#ifdef GROAD_TANG_DMABUF
            "direct DMA-BUF v4, hardware spatial mode, temporal history disabled.\n",
#elif defined(GROAD_TANG_BULK)
            "bulk DMA v2, hardware spatial mode, temporal history disabled.\n",
#elif defined(GROAD_TANG_READ_BATCH)
            "read-batch DMA v3 (3072-byte packets, 3008-byte payload), hardware spatial mode, temporal history disabled.\n",
#else
            "native DMA mailbox, hardware spatial mode, temporal history disabled.\n",
#endif
            input_width, input_height, p->output_width, p->output_height);
    if (p->async)
        fprintf(stderr, "Quake Tang: overlapping render/Tang processing, two owned input snapshots, one Tang worker.\n");
    return 0;
}

int groad_tang_present_begin(struct groad_tang_present *p,
                             struct groad_framebuffer *render)
{
    if (!p || !render || p->failed) {
        errno = p && p->async && p->failure_errno ? p->failure_errno : EIO;
        return -1;
    }
#ifdef TANG_ASYNC_SUPPORTED
    if (p->async) {
        if (groad_tang_present_progress(p, false)) return -1;
    }
#endif
    groad_context_begin_frame(p->ctx);
    if (groad_context_begin_offscreen_frame(p->ctx, render)) goto fail;
    if (render->width != (int)p->input_width ||
        render->height != (int)p->input_height) { errno = EPROTO; goto fail; }
    return 0;
fail:
#ifdef TANG_ASYNC_SUPPORTED
    if (p->async) return async_fail(p, errno);
#endif
    groad_tang_capture_abort(p->capture, errno);
    p->failed = true;
    return -1;
}

int groad_tang_present_end(struct groad_tang_present *p,
                           const struct groad_framebuffer *render,
                           uint64_t frame_id)
{
    struct groad_framebuffer output = {0};
    if (!p || !render || p->failed) {
        errno = p && p->async && p->failure_errno ? p->failure_errno : EIO;
        return -1;
    }
#ifdef TANG_ASYNC_SUPPORTED
    if (p->async) return enqueue_frame(p, render, frame_id);
#endif
    struct present_profile profile = {.enabled = p->profile, .valid = true, .stage = "begin"};
    profile.start = profile_clock(&profile);
#define PROFILE_STEP(phase, expression, failure_label) do { \
        profile.stage = present_phase_names[phase]; \
        const uint64_t phase_start = profile_clock(&profile); \
        const int phase_result = (expression); \
        const int phase_errno = errno; \
        profile_phase_end(&profile, (phase), phase_start); \
        errno = phase_errno; \
        if (phase_result) goto failure_label; \
    } while (0)
    /* This synchronous render waits for the KU5P fence and its genuine C2H
     * readback. Tang never sees a software replay or an unfinished framebuffer. */
    PROFILE_STEP(PERF_RENDER, groad_context_render_captured_scene(p->ctx, render), fail);
    PROFILE_STEP(PERF_CAPTURE_INPUT, groad_tang_capture_input(p->capture, render, frame_id), fail);
#ifdef GROAD_TANG_DMABUF
    PROFILE_STEP(PERF_ACQUIRE, groad_window_begin_dma_frame(p->window, &output), fail);
#else
    PROFILE_STEP(PERF_ACQUIRE, groad_window_begin_frame(p->window, &output), fail);
#endif
    profile.stage = "output_layout";
    if (output.width != (int)p->output_width ||
        output.height != (int)p->output_height) { errno = EPROTO; goto cancel; }
#ifdef GROAD_TANG_DMABUF
    unsigned slot;
    if (output.handle == &p->buffers[0]) slot = 0;
    else if (output.handle == &p->buffers[1]) slot = 1;
    else { errno = EPROTO; goto cancel; }
    PROFILE_STEP(PERF_TANG, taau_live_process_present(p->client, render->pixels,
                                                    render->stride, slot, frame_id), cancel);
    PROFILE_STEP(PERF_CPU_READ_BEGIN,
                 groad_window_frame_cpu_access(p->window, &output, true), cancel);
#else
    PROFILE_STEP(PERF_TANG, taau_live_process(p->client, render->pixels, render->stride,
                                             output.pixels, output.stride, frame_id), cancel);
#endif
    PROFILE_STEP(PERF_CAPTURE_OUTPUT, groad_tang_capture_output(p->capture, &output), cancel);
    PROFILE_STEP(PERF_READY, groad_context_frame_ready(p->ctx, &output), cancel);
#ifdef GROAD_TANG_DMABUF
    PROFILE_STEP(PERF_CPU_READ_END,
                 groad_window_frame_cpu_access(p->window, &output, false), cancel);
#endif
    PROFILE_STEP(PERF_SUBMIT, groad_window_submit_frame(p->window, &output), cancel);
    ++p->completed;
    profile_finish(&profile, frame_id, 0);
    return 0;
cancel: {
    int saved = errno;
    groad_window_cancel_frame(p->window, &output);
    errno = saved;
}
fail:
    groad_tang_capture_abort(p->capture, errno);
    p->failed = true;
    profile_finish(&profile, frame_id, -1);
#undef PROFILE_STEP
    return -1;
}

int groad_tang_present_progress(struct groad_tang_present *p, bool wait)
{
    if (!p) { errno = EINVAL; return -1; }
    if (p->failed) { errno = p->failure_errno ? p->failure_errno : EIO; return -1; }
#ifdef TANG_ASYNC_SUPPORTED
    if (p->async) {
        pthread_mutex_lock(&p->mutex);
        if (!p->job_count) {
            pthread_mutex_unlock(&p->mutex);
            return 0;
        }
        struct present_job *job = &p->jobs[p->head];
        while (job->state != JOB_DONE && !p->worker_error) {
            if (!wait) {
                pthread_mutex_unlock(&p->mutex);
                return 0;
            }
            const int error = pthread_cond_wait(&p->changed, &p->mutex);
            if (error) {
                pthread_mutex_unlock(&p->mutex);
                return async_fail(p, error);
            }
        }
        const int error = job->state == JOB_DONE ? job->error : p->worker_error;
        pthread_mutex_unlock(&p->mutex);
        if (error) {
            /* Preserve the failed input just as the synchronous path does.
             * An optional capture error must keep the original Tang errno. */
            const uint64_t start = profile_clock(&job->profile);
            (void)groad_tang_capture_input(p->capture, &job->input, job->frame_id);
            profile_phase_end(&job->profile, PERF_CAPTURE_INPUT, start);
            errno = error;
            async_profile_finish(p, job, -1);
            return async_fail(p, error);
        }
        if (publish_job(p, job)) return -1;
        pthread_mutex_lock(&p->mutex);
        job->state = JOB_FREE;
        p->head = (p->head + 1u) % 2u;
        --p->job_count;
        pthread_cond_broadcast(&p->changed);
        pthread_mutex_unlock(&p->mutex);
    }
#else
    (void)wait;
#endif
    return 0;
}

int groad_tang_present_drain(struct groad_tang_present *p)
{
    if (!p) { errno = EINVAL; return -1; }
    if (p->failed) { errno = p->failure_errno ? p->failure_errno : EIO; return -1; }
    while (groad_tang_present_pending(p))
        if (groad_tang_present_progress(p, true)) return -1;
    return 0;
}

uint64_t groad_tang_present_completed(const struct groad_tang_present *p)
{
    return p ? p->completed : 0;
}

unsigned groad_tang_present_pending(const struct groad_tang_present *p)
{
#ifdef TANG_ASYNC_SUPPORTED
    return p && p->async ? p->job_count : 0;
#else
    (void)p;
    return 0;
#endif
}

bool groad_tang_present_async_enabled(const struct groad_tang_present *p)
{
    return p && p->async;
}

void groad_tang_present_destroy(struct groad_tang_present *p)
{
    if (!p) return;
#ifdef TANG_ASYNC_SUPPORTED
    if (p->async) {
        (void)groad_tang_present_drain(p);
        if (stop_worker(p)) {
            /* Keep the client and its buffers alive if joining did not finish. */
            fprintf(stderr, "Quake Tang: worker join failed: %s\n", strerror(errno));
            return;
        }
        for (unsigned i = 0; i < 2u; ++i) free(p->jobs[i].snapshot);
        pthread_cond_destroy(&p->changed);
        pthread_mutex_destroy(&p->mutex);
    }
#endif
    taau_live_destroy(p->client);
    groad_tang_capture_destroy(p->capture);
    free(p);
}

const struct groad_gl1_tang_ops groad_tang_present_ops = {
    .create = groad_tang_present_create,
    .begin = groad_tang_present_begin,
    .end = groad_tang_present_end,
    .drain = groad_tang_present_drain,
    .completed = groad_tang_present_completed,
    .async_enabled = groad_tang_present_async_enabled,
    .destroy = groad_tang_present_destroy,
};
