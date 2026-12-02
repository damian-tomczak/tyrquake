#include "groad_gl1_lighting.h"

#include <math.h>
#include <string.h>

void gl1_transform_position(const GLfloat mv[16], const GLfloat v[4],
                            GLfloat out[4])
{
    for (unsigned row = 0; row < 4; ++row)
        out[row] = mv[row] * v[0] + mv[4 + row] * v[1] +
                   mv[8 + row] * v[2] + mv[12 + row] * v[3];
}

void gl1_normal_matrix(const GLfloat mv[16], GLfloat out[12])
{
    double rows[4][8];

    /* Invert ModelView once per primitive. A projective ModelView requires
     * the fourth plane coefficient as well (OpenGL 1.0, section 2.9.3). */
    for (unsigned r = 0; r < 4; ++r) {
        for (unsigned c = 0; c < 4; ++c) {
            rows[r][c] = mv[4 * c + r];
            rows[r][4 + c] = r == c;
        }
    }
    for (unsigned c = 0; c < 4; ++c) {
        unsigned pivot = c;
        for (unsigned r = c + 1; r < 4; ++r) {
            if (fabs(rows[r][c]) > fabs(rows[pivot][c]))
                pivot = r;
        }
        if (rows[pivot][c] == 0.0) {
            /* A singular ModelView has an undefined transformed normal. */
            memset(out, 0, 12 * sizeof(*out));
            return;
        }
        if (pivot != c) {
            for (unsigned i = 0; i < 8; ++i) {
                double tmp = rows[c][i];
                rows[c][i] = rows[pivot][i];
                rows[pivot][i] = tmp;
            }
        }
        double diagonal = rows[c][c];
        for (unsigned i = 0; i < 8; ++i)
            rows[c][i] /= diagonal;
        for (unsigned r = 0; r < 4; ++r) {
            if (r != c) {
                double factor = rows[r][c];
                for (unsigned i = 0; i < 8; ++i)
                    rows[r][i] -= factor * rows[c][i];
            }
        }
    }
    for (unsigned r = 0; r < 3; ++r) {
        for (unsigned c = 0; c < 4; ++c)
            out[4 * r + c] = rows[c][4 + r];
    }
}

void gl1_transform_normal(const GLfloat matrix[12], const GLfloat n[3],
                          const GLfloat obj[4], GLfloat out[3])
{
    double q = 0.0;
    if (obj && obj[3] != 0.0f)
        q = -((double)n[0] * obj[0] + (double)n[1] * obj[1] +
              (double)n[2] * obj[2]) / obj[3];
    for (unsigned r = 0; r < 3; ++r)
        out[r] = matrix[4 * r] * n[0] + matrix[4 * r + 1] * n[1] +
                 matrix[4 * r + 2] * n[2] + matrix[4 * r + 3] * q;
}

static double dot(const double a[3], const double b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static double normalize(double v[3])
{
    double length = sqrt(dot(v, v));
    if (length > 0.0) {
        for (unsigned i = 0; i < 3; ++i)
            v[i] /= length;
    }
    return length;
}

static double spotlight(const struct gl1_light *light, const double to_light[3])
{
    if (light->spot_cutoff == 180.0f)
        return 1.0;
    double axis[3] = { light->spot_direction[0], light->spot_direction[1],
                       light->spot_direction[2] };
    normalize(axis);
    double cosine = -dot(axis, to_light);
    double cutoff = light->spot_cutoff == 90.0f ? 0.0 :
                    cos((double)light->spot_cutoff * 0.01745329251994329577);
    if (cosine < cutoff)
        return 0.0;
    return pow(fmin(1.0, cosine), light->spot_exponent);
}

void gl1_light_vertex(const struct gl1_lighting_state *s, const GLfloat eye[4],
                      const GLfloat eye_normal[3], bool back, GLfloat rgba[4])
{
    bool back_material = s->two_side && back;
    const struct gl1_material *material = &s->material[back_material];
    double normal[3], point[3], rgb[3];
    double viewer[3] = { 0.0, 0.0, 1.0 };
    /* Lighting at a vertex at infinity is undefined. Avoid dividing by zero. */
    double w = eye[3] != 0.0f ? eye[3] : 1.0;
    for (unsigned c = 0; c < 3; ++c) {
        normal[c] = back_material ? -eye_normal[c] : eye_normal[c];
        point[c] = eye[c] / w;
        rgb[c] = material->emission[c] +
                 (double)material->ambient[c] * s->scene_ambient[c];
    }
    if (s->normalize)
        normalize(normal);
    if (s->local_viewer) {
        for (unsigned c = 0; c < 3; ++c)
            viewer[c] = -point[c];
        normalize(viewer);
    }

    for (unsigned i = 0; i < sizeof(s->light) / sizeof(s->light[0]); ++i) {
        const struct gl1_light *light = &s->light[i];
        if (!light->enabled)
            continue;

        double direction[3], weight = 1.0;
        if (light->position[3] == 0.0f) {
            for (unsigned c = 0; c < 3; ++c)
                direction[c] = light->position[c];
            normalize(direction);
        } else {
            for (unsigned c = 0; c < 3; ++c)
                direction[c] = (double)light->position[c] / light->position[3] -
                               point[c];
            double distance = normalize(direction);
            double attenuation = light->constant_attenuation +
                                 distance * (light->linear_attenuation +
                                             distance * light->quadratic_attenuation);
            if (attenuation == 0.0)
                continue;
            weight = 1.0 / attenuation;
        }
        weight *= spotlight(light, direction);
        double diffuse = fmax(0.0, dot(normal, direction));
        double specular = 0.0;
        if (diffuse > 0.0) {
            double half_vector[3];
            for (unsigned c = 0; c < 3; ++c)
                half_vector[c] = direction[c] + viewer[c];
            normalize(half_vector);
            specular = pow(fmax(0.0, dot(normal, half_vector)), material->shininess);
        }
        for (unsigned c = 0; c < 3; ++c)
            rgb[c] += weight * ((double)material->ambient[c] * light->ambient[c] +
                                diffuse * material->diffuse[c] * light->diffuse[c] +
                                specular * material->specular[c] * light->specular[c]);
    }

    for (unsigned c = 0; c < 3; ++c)
        rgba[c] = fmin(1.0, fmax(0.0, rgb[c]));
    rgba[3] = fminf(1.0f, fmaxf(0.0f, material->diffuse[3]));
}
