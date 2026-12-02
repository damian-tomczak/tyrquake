#include "groad_gl1_lighting_dispatch.h"
#include "groad_umd.h"

#include <errno.h>
#include <math.h>
#include <string.h>

/* -ffast-math is used by the game. Inspect the representation before any
 * conversion to a fixed-point integer rather than assuming isfinite works. */
static bool finite_double(double value)
{
    uint64_t bits;
    _Static_assert(sizeof(value) == sizeof(bits), "requires IEEE binary64");
    memcpy(&bits, &value, sizeof(bits));
    return (bits & UINT64_C(0x7ff0000000000000)) != UINT64_C(0x7ff0000000000000);
}

static int put_q16(uint32_t *word, double value)
{
    if (!finite_double(value) || value < -32768.0 || value > INT32_MAX / 65536.0) {
        errno = ERANGE;
        return -1;
    }
    *word = (uint32_t)(int32_t)llround(value * 65536.0);
    return 0;
}

static int pack_vector(uint32_t *words, const GLfloat *v, unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        if (put_q16(&words[i], v[i]) != 0)
            return -1;
    return 0;
}

static int pack_point(uint32_t *words, const GLfloat xyzw[4])
{
    double w = xyzw[3] == 0 ? 1.0 : xyzw[3];
    if (!finite_double(w)) {
        errno = ERANGE;
        return -1;
    }
    for (unsigned i = 0; i < 3; ++i)
        if (put_q16(&words[i], (double)xyzw[i] / w) != 0)
            return -1;
    return 0;
}

static int pack_source(uint32_t *words, const struct gl1_light *light)
{
    words[GROAD_LS_POSITIONAL] = light->position[3] != 0;
    if (pack_point(words + GROAD_LS_POSITION, light->position) ||
        pack_vector(words + GROAD_LS_AMBIENT, light->ambient, 3) ||
        pack_vector(words + GROAD_LS_DIFFUSE, light->diffuse, 3) ||
        pack_vector(words + GROAD_LS_SPECULAR, light->specular, 3))
        return -1;
    if (words[GROAD_LS_POSITIONAL] &&
        (put_q16(words + GROAD_LS_ATTEN_CONSTANT, light->constant_attenuation) ||
         put_q16(words + GROAD_LS_ATTEN_LINEAR, light->linear_attenuation) ||
         put_q16(words + GROAD_LS_ATTEN_QUADRATIC, light->quadratic_attenuation)))
        return -1;
    /* Convert the light's invariant cone parameters once per Begin. The
     * per-vertex angle test, spot exponent and attenuation execute on KU5P. */
    if (light->spot_cutoff == 180.0f) {
        words[GROAD_LS_SPOT_COS] = (uint32_t)-65536;
        return 0;
    }
    const GLfloat *axis = light->spot_direction;
    double length = sqrt((double)axis[0] * axis[0] + (double)axis[1] * axis[1] +
                         (double)axis[2] * axis[2]);
    for (unsigned i = 0; i < 3; ++i)
        if (put_q16(words + GROAD_LS_SPOT_AXIS + i, length == 0 ? 0 : axis[i] / length))
            return -1;
    if (put_q16(words + GROAD_LS_SPOT_COS, cos(light->spot_cutoff * 0.017453292519943296)) ||
        put_q16(words + GROAD_LS_SPOT_EXPONENT, light->spot_exponent))
        return -1;
    return 0;
}

int gl1_prepare_lighting(uint32_t words[GROAD_LIGHT_PACKET_WORDS],
                         const struct gl1_lighting_state *state)
{
    memset(words, 0, GROAD_LIGHT_PACKET_WORDS * sizeof(*words));
    words[GROAD_LIGHT_FLAGS] = (state->normalize ? GROAD_LIGHT_NORMALIZE : 0) |
                               (state->local_viewer ? GROAD_LIGHT_LOCAL_VIEWER : 0);
    if (pack_vector(words + GROAD_LIGHT_SCENE_AMBIENT, state->scene_ambient, 3))
        return -1;
    for (unsigned i = 0; i < GL1_LIGHT_COUNT; ++i) {
        if (state->light[i].enabled) {
            words[GROAD_LIGHT_FLAGS] |= 1u << i;
            if (pack_source(words + GROAD_LIGHT_ARRAY + i * GROAD_LIGHT_STRIDE,
                            &state->light[i]))
                return -1;
        }
    }
    return 0;
}

int gl1_shade_vertex(struct groad_context *ctx, uint32_t words[GROAD_LIGHT_PACKET_WORDS],
                     const struct gl1_lighting_state *state, const GLfloat eye[4],
                     const GLfloat normal[3], bool back, GLubyte rgba[4])
{
    /* Material may change between vertices, including through ColorMaterial. */
    const struct gl1_material *m = &state->material[back];
    if (back)
        words[GROAD_LIGHT_FLAGS] |= GROAD_LIGHT_BACK_NORMAL;
    else
        words[GROAD_LIGHT_FLAGS] &= ~GROAD_LIGHT_BACK_NORMAL;
    if (pack_point(words + GROAD_LIGHT_EYE, eye) ||
        pack_vector(words + GROAD_LIGHT_NORMAL, normal, 3) ||
        pack_vector(words + GROAD_LIGHT_MAT_DIFFUSE, m->diffuse, 4) ||
        pack_vector(words + GROAD_LIGHT_MAT_AMBIENT, m->ambient, 3) ||
        pack_vector(words + GROAD_LIGHT_MAT_SPECULAR, m->specular, 3) ||
        pack_vector(words + GROAD_LIGHT_MAT_EMISSION, m->emission, 3) ||
        put_q16(words + GROAD_LIGHT_MAT_SHININESS, m->shininess))
        return -1;

    uint32_t color;
    if (groad_context_light_vertex(ctx, words, &color) != 0)
        return -1;
    rgba[0] = (GLubyte)(color >> 16);
    rgba[1] = (GLubyte)(color >> 8);
    rgba[2] = (GLubyte)color;
    rgba[3] = (GLubyte)(color >> 24);
    return 0;
}
