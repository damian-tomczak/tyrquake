/* Private implementation included by groad_gl1_compat.c. All state belongs
 * to its attached GL context, including color and normal between draws. */
static void gl1_lighting_init(struct gl1_lighting_state *s)
{
    *s = (struct gl1_lighting_state){
        .color_face = GL_FRONT_AND_BACK, .color_mode = GL_AMBIENT_AND_DIFFUSE,
        .normal = {0, 0, 1}, .current_color = {1, 1, 1, 1},
        .scene_ambient = {0.2f, 0.2f, 0.2f, 1}
    };
    s->material[0] = (struct gl1_material){
        .ambient = {0.2f, 0.2f, 0.2f, 1}, .diffuse = {0.8f, 0.8f, 0.8f, 1},
        .specular = {0, 0, 0, 1}, .emission = {0, 0, 0, 1}, .indexes = {0, 1, 1}
    };
    s->material[1] = s->material[0];
    for (unsigned i = 0; i < GL1_LIGHT_COUNT; ++i) {
        GLfloat white = i == 0 ? 1.0f : 0.0f;
        s->light[i] = (struct gl1_light){
            .ambient = {0, 0, 0, 1},
            .diffuse = {white, white, white, 1}, .specular = {white, white, white, 1},
            .position = {0, 0, 1, 0}, .spot_direction = {0, 0, -1},
            .spot_cutoff = 180, .constant_attenuation = 1
        };
    }
}

static bool *gl1_capability(GLenum cap)
{
    if (cap >= GL_LIGHT0 && cap < GL_LIGHT0 + GL1_LIGHT_COUNT)
        return &gl1.lighting.light[cap - GL_LIGHT0].enabled;
    switch (cap) {
    case GL_LIGHTING:       return &gl1.lighting.enabled;
    case GL_NORMALIZE:      return &gl1.lighting.normalize;
    case GL_COLOR_MATERIAL: return &gl1.lighting.color_material;
    default:               return NULL;
    }
}

struct gl1_parameter {
    GLfloat *value;
    unsigned count;
};

static struct gl1_parameter gl1_material_param(struct gl1_material *m, GLenum pname)
{
    switch (pname) {
    case GL_AMBIENT:       return (struct gl1_parameter){m->ambient, 4};
    case GL_DIFFUSE:       return (struct gl1_parameter){m->diffuse, 4};
    case GL_SPECULAR:      return (struct gl1_parameter){m->specular, 4};
    case GL_EMISSION:      return (struct gl1_parameter){m->emission, 4};
    case GL_SHININESS:     return (struct gl1_parameter){&m->shininess, 1};
    case GL_COLOR_INDEXES: return (struct gl1_parameter){m->indexes, 3};
    default:               return (struct gl1_parameter){0};
    }
}

static bool gl1_face_matches(unsigned side, GLenum face)
{
    return face == GL_FRONT_AND_BACK || face == (side == 0 ? GL_FRONT : GL_BACK);
}

static void gl1_write_material(GLenum face, GLenum pname, const GLfloat *values)
{
    for (unsigned side = 0; side < 2; ++side) {
        if (!gl1_face_matches(side, face))
            continue;
        struct gl1_material *material = &gl1.lighting.material[side];
        if (pname == GL_AMBIENT_AND_DIFFUSE) {
            memcpy(material->ambient, values, sizeof(material->ambient));
            memcpy(material->diffuse, values, sizeof(material->diffuse));
        } else {
            struct gl1_parameter param = gl1_material_param(material, pname);
            memcpy(param.value, values, param.count * sizeof(GLfloat));
        }
    }
}

static void gl1_track_current_color(void)
{
    if (gl1.lighting.color_material)
        gl1_write_material(gl1.lighting.color_face, gl1.lighting.color_mode,
                           gl1.lighting.current_color);
}

static void gl1_lighting_color(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    GLfloat *color = gl1.lighting.current_color;
    color[0] = r;
    color[1] = g;
    color[2] = b;
    color[3] = a;
    gl1_track_current_color();
}

static bool gl1_lighting_enable(GLenum cap, bool enable)
{
    bool *flag = gl1_capability(cap);
    if (!flag)
        return false;
    *flag = enable;
    if (cap == GL_COLOR_MATERIAL && enable)
        gl1_track_current_color();
    return true;
}

static bool gl1_lighting_is_enabled(GLenum cap, GLboolean *enabled)
{
    bool *flag = gl1_capability(cap);
    if (!flag)
        return false;
    *enabled = *flag ? GL_TRUE : GL_FALSE;
    return true;
}

static unsigned gl1_lighting_query(GLenum pname, GLfloat values[4], bool *normalized)
{
    *normalized = false;
    GLboolean enabled;
    if (gl1_lighting_is_enabled(pname, &enabled)) {
        values[0] = enabled;
        return 1;
    }
    switch (pname) {
    case GL_MAX_LIGHTS:               values[0] = GL1_LIGHT_COUNT; break;
    case GL_COLOR_MATERIAL_FACE:      values[0] = gl1.lighting.color_face; break;
    case GL_COLOR_MATERIAL_PARAMETER: values[0] = gl1.lighting.color_mode; break;
    case GL_LIGHT_MODEL_TWO_SIDE:     values[0] = gl1.lighting.two_side; break;
    case GL_LIGHT_MODEL_LOCAL_VIEWER: values[0] = gl1.lighting.local_viewer; break;
    case GL_LIGHT_MODEL_AMBIENT:
        *normalized = true;
        memcpy(values, gl1.lighting.scene_ambient, sizeof(gl1.lighting.scene_ambient));
        return 4;
    case GL_CURRENT_COLOR:
        *normalized = true;
        memcpy(values, gl1.lighting.current_color, sizeof(gl1.lighting.current_color));
        return 4;
    case GL_CURRENT_NORMAL:
        *normalized = true;
        memcpy(values, gl1.lighting.normal, sizeof(gl1.lighting.normal));
        return 3;
    default: return 0;
    }
    return 1;
}

/* GL 1.0 table 2.3 maps both endpoints of signed integer types exactly.
 * Double intermediates also keep the 32-bit endpoints representable. */
static GLfloat gl1_signed_component(GLint v, double unsigned_max)
{
    return (GLfloat)((2.0 * v + 1.0) / unsigned_max);
}

static GLint gl1_query_integer(GLfloat value, bool normalized)
{
    double converted = value;
    if (normalized)
        converted = (UINT32_MAX * converted - 1.0) * 0.5;
    if (converted <= INT32_MIN)
        return INT32_MIN;
    if (converted >= INT32_MAX)
        return INT32_MAX;
    return (GLint)lrint(converted);
}

static bool gl1_color_parameter(GLenum pname)
{
    return pname == GL_AMBIENT || pname == GL_DIFFUSE || pname == GL_SPECULAR ||
           pname == GL_EMISSION || pname == GL_AMBIENT_AND_DIFFUSE ||
           pname == GL_LIGHT_MODEL_AMBIENT;
}

static void gl1_read_params(GLenum pname, unsigned count, const GLfloat *f,
                            const GLint *i, GLfloat values[4])
{
    if (f) {
        memcpy(values, f, count * sizeof(*f));
        return;
    }
    bool color = gl1_color_parameter(pname);
    for (unsigned k = 0; k < count; ++k)
        values[k] = color ? gl1_signed_component(i[k], UINT32_MAX) : (GLfloat)i[k];
}

static void gl1_query_param(GLenum pname, struct gl1_parameter param,
                            GLfloat *f, GLint *i)
{
    if (!outside_begin())
        return;
    if (!param.count) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (f) {
        memcpy(f, param.value, param.count * sizeof(*f));
    } else if (i) {
        bool color = gl1_color_parameter(pname);
        for (unsigned k = 0; k < param.count; ++k)
            i[k] = gl1_query_integer(param.value[k], color);
    }
}

static struct gl1_parameter gl1_light_param(GLenum light, GLenum pname)
{
    if (light < GL_LIGHT0 || light >= GL_LIGHT0 + GL1_LIGHT_COUNT)
        return (struct gl1_parameter){0};
    struct gl1_light *l = &gl1.lighting.light[light - GL_LIGHT0];
    switch (pname) {
    case GL_AMBIENT:               return (struct gl1_parameter){l->ambient, 4};
    case GL_DIFFUSE:               return (struct gl1_parameter){l->diffuse, 4};
    case GL_SPECULAR:              return (struct gl1_parameter){l->specular, 4};
    case GL_POSITION:              return (struct gl1_parameter){l->position, 4};
    case GL_SPOT_DIRECTION:        return (struct gl1_parameter){l->spot_direction, 3};
    case GL_SPOT_EXPONENT:         return (struct gl1_parameter){&l->spot_exponent, 1};
    case GL_SPOT_CUTOFF:           return (struct gl1_parameter){&l->spot_cutoff, 1};
    case GL_CONSTANT_ATTENUATION:  return (struct gl1_parameter){&l->constant_attenuation, 1};
    case GL_LINEAR_ATTENUATION:    return (struct gl1_parameter){&l->linear_attenuation, 1};
    case GL_QUADRATIC_ATTENUATION: return (struct gl1_parameter){&l->quadratic_attenuation, 1};
    default:                       return (struct gl1_parameter){0};
    }
}

static void gl1_set_light(GLenum light, GLenum pname, const GLfloat *f,
                          const GLint *i, unsigned available)
{
    if (!outside_begin())
        return;
    struct gl1_parameter p = gl1_light_param(light, pname);
    if (!p.count || p.count > available) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (!f && !i)
        return;
    GLfloat v[4];
    gl1_read_params(pname, p.count, f, i, v);
    if (p.count == 1) {
        /* Every scalar light parameter is nonnegative. */
        if (v[0] < 0 || (pname == GL_SPOT_EXPONENT && v[0] > 128) ||
            (pname == GL_SPOT_CUTOFF && v[0] > 90 && v[0] != 180)) {
            set_error(GL_INVALID_VALUE);
            return;
        }
    }
    if (pname == GL_POSITION || pname == GL_SPOT_DIRECTION) {
        GLfloat mv[16];
        if (!gl1.ctx)
            return;
        groadGetFloatv(gl1.ctx, GROAD_MODELVIEW_MATRIX, mv);
        if (pname == GL_POSITION)
            gl1_transform_position(mv, v, p.value);
        else {
            GLfloat normal_matrix[12];
            gl1_normal_matrix(mv, normal_matrix);
            gl1_transform_normal(normal_matrix, v, NULL, p.value);
        }
    } else {
        memcpy(p.value, v, p.count * sizeof(*v));
    }
}

void glLightf(GLenum light, GLenum pname, GLfloat value)
{ gl1_set_light(light, pname, &value, NULL, 1); }
void glLighti(GLenum light, GLenum pname, GLint value)
{ gl1_set_light(light, pname, NULL, &value, 1); }
void glLightfv(GLenum light, GLenum pname, const GLfloat *values)
{ gl1_set_light(light, pname, values, NULL, 4); }
void glLightiv(GLenum light, GLenum pname, const GLint *values)
{ gl1_set_light(light, pname, NULL, values, 4); }
void glGetLightfv(GLenum light, GLenum pname, GLfloat *values)
{ gl1_query_param(pname, gl1_light_param(light, pname), values, NULL); }
void glGetLightiv(GLenum light, GLenum pname, GLint *values)
{ gl1_query_param(pname, gl1_light_param(light, pname), NULL, values); }

static bool gl1_valid_face(GLenum face)
{
    return face == GL_FRONT || face == GL_BACK || face == GL_FRONT_AND_BACK;
}

static void gl1_set_material(GLenum face, GLenum pname, const GLfloat *f,
                             const GLint *i, unsigned available)
{
    unsigned count = pname == GL_AMBIENT_AND_DIFFUSE ? 4 :
        gl1_material_param(&gl1.lighting.material[0], pname).count;
    if (!gl1_valid_face(face) || !count || count > available) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (!f && !i)
        return;
    GLfloat v[4];
    gl1_read_params(pname, count, f, i, v);
    if (pname == GL_SHININESS && (v[0] < 0 || v[0] > 128)) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    gl1_write_material(face, pname, v);
    /* Material updates are legal between Begin and End. Tracked channels
     * retain the current color even on a partially overlapping update. */
    gl1_track_current_color();
}

void glMaterialf(GLenum face, GLenum pname, GLfloat value)
{ gl1_set_material(face, pname, &value, NULL, 1); }
void glMateriali(GLenum face, GLenum pname, GLint value)
{ gl1_set_material(face, pname, NULL, &value, 1); }
void glMaterialfv(GLenum face, GLenum pname, const GLfloat *values)
{ gl1_set_material(face, pname, values, NULL, 4); }
void glMaterialiv(GLenum face, GLenum pname, const GLint *values)
{ gl1_set_material(face, pname, NULL, values, 4); }

static struct gl1_parameter gl1_get_material(GLenum face, GLenum pname)
{
    if (face != GL_FRONT && face != GL_BACK)
        return (struct gl1_parameter){0};
    return gl1_material_param(&gl1.lighting.material[face == GL_BACK], pname);
}

void glGetMaterialfv(GLenum face, GLenum pname, GLfloat *values)
{ gl1_query_param(pname, gl1_get_material(face, pname), values, NULL); }
void glGetMaterialiv(GLenum face, GLenum pname, GLint *values)
{ gl1_query_param(pname, gl1_get_material(face, pname), NULL, values); }

void glColorMaterial(GLenum face, GLenum mode)
{
    if (!outside_begin())
        return;
    if (!gl1_valid_face(face) || !gl1_color_parameter(mode) || mode == GL_LIGHT_MODEL_AMBIENT) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    gl1.lighting.color_face = face;
    gl1.lighting.color_mode = mode;
    gl1_track_current_color();
}

static void gl1_set_light_model(GLenum pname, const GLfloat *f, const GLint *i,
                                unsigned available)
{
    if (!outside_begin())
        return;
    if (pname != GL_LIGHT_MODEL_LOCAL_VIEWER && pname != GL_LIGHT_MODEL_TWO_SIDE &&
        !(pname == GL_LIGHT_MODEL_AMBIENT && available == 4)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (!f && !i)
        return;
    if (pname == GL_LIGHT_MODEL_AMBIENT)
        gl1_read_params(pname, 4, f, i, gl1.lighting.scene_ambient);
    else {
        bool v = f ? *f != 0 : *i != 0;
        if (pname == GL_LIGHT_MODEL_LOCAL_VIEWER)
            gl1.lighting.local_viewer = v;
        else
            gl1.lighting.two_side = v;
    }
}

void glLightModelf(GLenum pname, GLfloat value)
{ gl1_set_light_model(pname, &value, NULL, 1); }
void glLightModeli(GLenum pname, GLint value)
{ gl1_set_light_model(pname, NULL, &value, 1); }
void glLightModelfv(GLenum pname, const GLfloat *values)
{ gl1_set_light_model(pname, values, NULL, 4); }
void glLightModeliv(GLenum pname, const GLint *values)
{ gl1_set_light_model(pname, NULL, values, 4); }

void glNormal3f(GLfloat x, GLfloat y, GLfloat z)
{
    gl1.lighting.normal[0] = x;
    gl1.lighting.normal[1] = y;
    gl1.lighting.normal[2] = z;
}
void glNormal3d(GLdouble x, GLdouble y, GLdouble z)
{ glNormal3f((GLfloat)x, (GLfloat)y, (GLfloat)z); }

#define GL1_SIGNED_NORMAL(suffix, type, max_value)                              \
    void glNormal3##suffix(type x, type y, type z)                              \
    {                                                                           \
        glNormal3f(gl1_signed_component(x, max_value),                          \
                   gl1_signed_component(y, max_value),                          \
                   gl1_signed_component(z, max_value));                         \
    }
GL1_SIGNED_NORMAL(b, GLbyte, UINT8_MAX)
GL1_SIGNED_NORMAL(s, GLshort, UINT16_MAX)
GL1_SIGNED_NORMAL(i, GLint, UINT32_MAX)
#undef GL1_SIGNED_NORMAL

#define GL1_NORMAL_VECTOR(suffix, type)                                         \
    void glNormal3##suffix##v(const type *v)                                    \
    { if (v) glNormal3##suffix(v[0], v[1], v[2]); }
GL1_NORMAL_VECTOR(b, GLbyte)
GL1_NORMAL_VECTOR(s, GLshort)
GL1_NORMAL_VECTOR(i, GLint)
GL1_NORMAL_VECTOR(f, GLfloat)
GL1_NORMAL_VECTOR(d, GLdouble)
#undef GL1_NORMAL_VECTOR

/* Typed entry points converge before updating current color/color material.
 * The existing float and ubyte-vector entry points are in the adapter. */
#define GL1_COLOR_SCALARS(suffix, type, convert)                                \
    void glColor4##suffix(type r, type g, type b, type a)                       \
    { glColor4f(convert(r), convert(g), convert(b), convert(a)); }              \
    void glColor3##suffix(type r, type g, type b)                               \
    { glColor4f(convert(r), convert(g), convert(b), 1.0f); }

#define GL1_COLOR_BYTE(x)   gl1_signed_component((x), UINT8_MAX)
#define GL1_COLOR_SHORT(x)  gl1_signed_component((x), UINT16_MAX)
#define GL1_COLOR_INT(x)    gl1_signed_component((x), UINT32_MAX)
#define GL1_COLOR_USHORT(x) ((GLfloat)((x) / 65535.0))
#define GL1_COLOR_UINT(x)   ((GLfloat)((x) / 4294967295.0))
#define GL1_COLOR_DOUBLE(x) ((GLfloat)(x))
GL1_COLOR_SCALARS(b, GLbyte, GL1_COLOR_BYTE)
GL1_COLOR_SCALARS(s, GLshort, GL1_COLOR_SHORT)
GL1_COLOR_SCALARS(i, GLint, GL1_COLOR_INT)
GL1_COLOR_SCALARS(us, GLushort, GL1_COLOR_USHORT)
GL1_COLOR_SCALARS(ui, GLuint, GL1_COLOR_UINT)
GL1_COLOR_SCALARS(d, GLdouble, GL1_COLOR_DOUBLE)
#undef GL1_COLOR_SCALARS
#undef GL1_COLOR_BYTE
#undef GL1_COLOR_SHORT
#undef GL1_COLOR_INT
#undef GL1_COLOR_USHORT
#undef GL1_COLOR_UINT
#undef GL1_COLOR_DOUBLE

#define GL1_COLOR_VECTORS(suffix, type)                                         \
    void glColor3##suffix##v(const type *v)                                     \
    { if (v) glColor3##suffix(v[0], v[1], v[2]); }                             \
    void glColor4##suffix##v(const type *v)                                     \
    { if (v) glColor4##suffix(v[0], v[1], v[2], v[3]); }
GL1_COLOR_VECTORS(b, GLbyte)
GL1_COLOR_VECTORS(s, GLshort)
GL1_COLOR_VECTORS(i, GLint)
GL1_COLOR_VECTORS(us, GLushort)
GL1_COLOR_VECTORS(ui, GLuint)
GL1_COLOR_VECTORS(d, GLdouble)
#undef GL1_COLOR_VECTORS

void glColor3fv(const GLfloat *v)
{ if (v) glColor3f(v[0], v[1], v[2]); }
