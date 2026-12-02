#ifndef GROAD_GL1_LIGHTING_H
#define GROAD_GL1_LIGHTING_H

#include <GL/gl.h>
#include <stdbool.h>

#define GL1_LIGHT_COUNT 8

struct gl1_light {
    bool enabled;
    GLfloat ambient[4], diffuse[4], specular[4];
    GLfloat position[4], spot_direction[3], spot_exponent, spot_cutoff;
    GLfloat constant_attenuation, linear_attenuation, quadratic_attenuation;
};

struct gl1_material {
    GLfloat ambient[4], diffuse[4], specular[4], emission[4];
    GLfloat shininess, indexes[3];
};

struct gl1_lighting_state {
    bool enabled, normalize, local_viewer, two_side, color_material;
    GLenum color_face, color_mode;
    GLfloat normal[3], current_color[4], scene_ambient[4];
    struct gl1_material material[2]; /* Front, back. */
    struct gl1_light light[GL1_LIGHT_COUNT];
};

void gl1_transform_position(const GLfloat mv[16], const GLfloat v[4], GLfloat out[4]);
void gl1_normal_matrix(const GLfloat mv[16], GLfloat out[12]);
void gl1_transform_normal(const GLfloat matrix[12], const GLfloat n[3], const GLfloat obj[4], GLfloat out[3]);
void gl1_light_vertex(const struct gl1_lighting_state *state, const GLfloat eye[4],
                      const GLfloat eye_normal[3], bool back, GLfloat rgba[4]);

#endif
