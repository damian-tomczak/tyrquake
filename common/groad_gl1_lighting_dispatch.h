#ifndef GROAD_GL1_LIGHTING_DISPATCH_H
#define GROAD_GL1_LIGHTING_DISPATCH_H

#include "groad_gl1_lighting.h"
#include "groad_light_packet.h"
#include <stdint.h>

struct groad_context;
int gl1_prepare_lighting(uint32_t words[GROAD_LIGHT_PACKET_WORDS],
                         const struct gl1_lighting_state *state);
int gl1_shade_vertex(struct groad_context *ctx, uint32_t words[GROAD_LIGHT_PACKET_WORDS],
                     const struct gl1_lighting_state *state, const GLfloat eye[4],
                     const GLfloat normal[3], bool back, GLubyte rgba[4]);

#endif
