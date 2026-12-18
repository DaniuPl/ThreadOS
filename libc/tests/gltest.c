/*
 * gltest: OpenGL on ThreadOS, through Mesa and OSMesa (apps/mesa).
 *
 * Draws scenes whose every pixel can be worked out by hand and checks
 * each pixel against that, so a driver that draws something plausible
 * but wrong is caught.  It asks for what Minecraft asks for: a core
 * profile 3.3 context, GLSL 330 shaders, vertex arrays, a texture and a
 * depth buffer.  "gltest softpipe" or "gltest llvmpipe" picks the
 * driver (llvmpipe compiles the shaders to machine code with LLVM at
 * run time, so it also proves that code made at run time runs here).
 *
 * Output, for t_gl: one "[gltest] ..." line per check, then
 * "[gltest] done <failures>".
 */
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/osmesa.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define W 256
#define H 192

static unsigned char px[W * H * 4];
static int failures;

static void result(const char *what, int bad, long checked)
{
    printf("[gltest] %s: %s (%ld pixels checked, %d wrong)\n", what,
           bad ? "FAIL" : "ok", checked, bad);
    if (bad)
        failures++;
}

/* px[] is bottom row first (OSMESA_Y_UP, GL's own order) */
static const unsigned char *at(int x, int y)
{
    return px + ((size_t)y * W + x) * 4;
}

static int near(int a, int b, int slack)
{
    return abs(a - b) <= slack;
}

static int bad_report;
static void wrong(const char *what, int x, int y, const unsigned char *p,
                  int r, int g, int b)
{
    if (bad_report++ < 4)
        printf("[gltest]   %s at %d,%d: %d %d %d, wanted %d %d %d\n", what,
               x, y, p[0], p[1], p[2], r, g, b);
}

static GLuint shader(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    GLint ok = 0;
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        printf("[gltest] shader did not compile: %s\n", log);
        failures++;
    }
    return s;
}

static GLuint program(const char *vs, const char *fs)
{
    GLuint p = glCreateProgram();
    GLint ok = 0;
    glAttachShader(p, shader(GL_VERTEX_SHADER, vs));
    glAttachShader(p, shader(GL_FRAGMENT_SHADER, fs));
    glBindAttribLocation(p, 0, "pos");
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetProgramInfoLog(p, sizeof log, NULL, log);
        printf("[gltest] program did not link: %s\n", log);
        failures++;
    }
    return p;
}

/* pixel x (a pixel edge) to normalized device coordinates */
static float ndc_x(float x) { return x / W * 2.0f - 1.0f; }
static float ndc_y(float y) { return y / H * 2.0f - 1.0f; }

/* Twice the signed area: > 0 when (px,py) is left of a->b */
static float edge(const float *a, const float *b, float x, float y)
{
    return (b[0] - a[0]) * (y - a[1]) - (b[1] - a[1]) * (x - a[0]);
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void finish(void)
{
    glFinish();     /* OSMesa copies the picture into px[] here */
}

static const char *vs_pos =
    "#version 330 core\n"
    "in vec2 pos;\n"
    "uniform float depth;\n"
    "void main() { gl_Position = vec4(pos, depth, 1.0); }\n";

/* the colour of a pixel follows from where it is: the test can work it
 * out for every pixel the triangle covers */
static const char *fs_ramp =
    "#version 330 core\n"
    "out vec4 colour;\n"
    "void main() {\n"
    "  colour = vec4(gl_FragCoord.x / 256.0, gl_FragCoord.y / 192.0,\n"
    "                0.25, 1.0);\n"
    "}\n";

static const char *fs_flat =
    "#version 330 core\n"
    "uniform vec4 tint;\n"
    "out vec4 colour;\n"
    "void main() { colour = tint; }\n";

static const char *vs_tex =
    "#version 330 core\n"
    "in vec2 pos;\n"
    "out vec2 uv;\n"
    "void main() { uv = pos * 0.5 + 0.5; gl_Position = vec4(pos, 0.0, 1.0); }\n";

static const char *fs_tex =
    "#version 330 core\n"
    "in vec2 uv;\n"
    "uniform sampler2D tex;\n"
    "out vec4 colour;\n"
    "void main() { colour = texture(tex, uv); }\n";

static GLuint vbo, vao;

static void draw(const float *xy, int n)
{
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, n * 2 * sizeof(float), xy, GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, n);
}

/* 1. glClear: every pixel the clear colour, exactly */
static void test_clear(void)
{
    long bad = 0;
    bad_report = 0;
    glClearColor(0.2f, 0.4f, 0.6f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    finish();
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            const unsigned char *p = at(x, y);
            if (p[0] != 51 || p[1] != 102 || p[2] != 153 || p[3] != 255) {
                wrong("clear", x, y, p, 51, 102, 153);
                bad++;
            }
        }
    result("clear", bad, (long)W * H);
}

/* 2. A triangle drawn by a shader: inside, the shader's ramp; outside,
 * the clear colour.  Pixels whose centre is within a pixel of an edge are
 * left out: which of them a rasterizer takes is its own business. */
static void test_triangle(GLuint ramp)
{
    static const float v[3][2] = { { 20, 15 }, { 230, 40 }, { 90, 175 } };
    float xy[6];
    long bad = 0, checked = 0, inside = 0;
    bad_report = 0;
    for (int i = 0; i < 3; i++) {
        xy[i * 2] = ndc_x(v[i][0]);
        xy[i * 2 + 1] = ndc_y(v[i][1]);
    }
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glUseProgram(ramp);
    glUniform1f(glGetUniformLocation(ramp, "depth"), 0.0f);
    draw(xy, 3);
    finish();

    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            float cx = x + 0.5f, cy = y + 0.5f, d = 1e9f;
            int in = 1;
            for (int e = 0; e < 3; e++) {
                const float *a = v[e], *b = v[(e + 1) % 3];
                float len = hypotf(b[0] - a[0], b[1] - a[1]);
                float s = edge(a, b, cx, cy) / len;  /* distance, signed */
                if (s < 0)
                    in = 0;
                if (fabsf(s) < d)
                    d = fabsf(s);
            }
            if (d < 1.0f)
                continue;
            const unsigned char *p = at(x, y);
            int r, g, b;
            if (in) {
                r = (int)lrintf(cx / 256.0f * 255.0f);
                g = (int)lrintf(cy / 192.0f * 255.0f);
                b = 64;
                inside++;
            } else {
                r = 51, g = 102, b = 153;
            }
            checked++;
            if (!near(p[0], r, 1) || !near(p[1], g, 1) || !near(p[2], b, 1)) {
                wrong(in ? "triangle" : "outside", x, y, p, r, g, b);
                bad++;
            }
        }
    printf("[gltest] triangle covers %ld pixels\n", inside);
    result("triangle", bad, checked);
}

/* 3. The depth buffer: a near red square drawn first, a far green one
 * over it after.  Where they overlap the red one must stay. */
static void test_depth(GLuint flat)
{
    static const int red[4] = { 40, 30, 150, 130 };    /* x0 y0 x1 y1 */
    static const int green[4] = { 100, 70, 220, 170 };
    long bad = 0, checked = 0;
    bad_report = 0;
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glUseProgram(flat);
    GLint tint = glGetUniformLocation(flat, "tint");
    GLint depth = glGetUniformLocation(flat, "depth");
    const int *sq[2] = { red, green };
    for (int i = 0; i < 2; i++) {
        float x0 = ndc_x(sq[i][0]), y0 = ndc_y(sq[i][1]);
        float x1 = ndc_x(sq[i][2]), y1 = ndc_y(sq[i][3]);
        float xy[12] = { x0, y0, x1, y0, x1, y1, x0, y0, x1, y1, x0, y1 };
        if (i == 0)
            glUniform4f(tint, 1, 0, 0, 1);
        else
            glUniform4f(tint, 0, 1, 0, 1);
        glUniform1f(depth, i == 0 ? -0.5f : 0.5f);
        draw(xy, 6);
    }
    glDisable(GL_DEPTH_TEST);
    finish();
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int inr = x >= red[0] && x < red[2] && y >= red[1] && y < red[3];
            int ing = x >= green[0] && x < green[2] && y >= green[1] &&
                      y < green[3];
            int r = 51, g = 102, b = 153;
            if (inr)
                r = 255, g = 0, b = 0;
            else if (ing)
                r = 0, g = 255, b = 0;
            const unsigned char *p = at(x, y);
            checked++;
            if (p[0] != r || p[1] != g || p[2] != b) {
                wrong("depth", x, y, p, r, g, b);
                bad++;
            }
        }
    result("depth", bad, checked);
}

/* 4. A texture: an 8x8 checkerboard of four colours, sampled nearest,
 * over the whole buffer - each pixel takes the texel under its centre */
static void test_texture(GLuint texprog)
{
    static const unsigned char pal[4][4] = {
        { 255, 255, 255, 255 }, { 0, 0, 0, 255 },
        { 200, 30, 90, 255 }, { 10, 140, 250, 255 },
    };
    unsigned char tex[8 * 8 * 4];
    long bad = 0;
    GLuint t;
    bad_report = 0;
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++)
            memcpy(tex + (y * 8 + x) * 4, pal[(x + y * 3) % 4], 4);
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(texprog);
    glUniform1i(glGetUniformLocation(texprog, "tex"), 0);
    float xy[12] = { -1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1 };
    draw(xy, 6);
    finish();
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            /* W/8 = 32 and H/8 = 24 pixels a texel: no centre is near a
             * texel's edge, so there is one right answer */
            int tx = x / 32, ty = y / 24;
            const unsigned char *want = pal[(tx + ty * 3) % 4];
            const unsigned char *p = at(x, y);
            if (memcmp(p, want, 3)) {
                wrong("texture", x, y, p, want[0], want[1], want[2]);
                bad++;
            }
        }
    result("texture", bad, (long)W * H);
}

int main(int argc, char **argv)
{
    const char *driver = argc > 1 ? argv[1] : "llvmpipe";
    setvbuf(stdout, NULL, _IOLBF, 0);   /* each line as it comes */
    setenv("GALLIUM_DRIVER", driver, 1);

    static const int attribs[] = {
        OSMESA_FORMAT, OSMESA_RGBA,
        OSMESA_DEPTH_BITS, 24,
        OSMESA_STENCIL_BITS, 8,
        OSMESA_PROFILE, OSMESA_CORE_PROFILE,
        OSMESA_CONTEXT_MAJOR_VERSION, 3,
        OSMESA_CONTEXT_MINOR_VERSION, 3,
        0,
    };
    OSMesaContext ctx = OSMesaCreateContextAttribs(attribs, NULL);
    if (!ctx) {
        printf("[gltest] no context\n[gltest] done 1\n");
        return 1;
    }
    if (!OSMesaMakeCurrent(ctx, px, GL_UNSIGNED_BYTE, W, H)) {
        printf("[gltest] could not make the context current\n"
               "[gltest] done 1\n");
        return 1;
    }
    printf("[gltest] renderer: %s\n", (const char *)glGetString(GL_RENDERER));
    printf("[gltest] version: %s\n", (const char *)glGetString(GL_VERSION));
    printf("[gltest] glsl: %s\n",
           (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION));

    glViewport(0, 0, W, H);
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);

    double t0 = now();
    GLuint ramp = program(vs_pos, fs_ramp);
    GLuint flat = program(vs_pos, fs_flat);
    GLuint texprog = program(vs_tex, fs_tex);

    test_clear();
    test_triangle(ramp);
    test_depth(flat);
    test_texture(texprog);

    GLenum err = glGetError();
    if (err != GL_NO_ERROR) {
        printf("[gltest] GL error 0x%x\n", err);
        failures++;
    }
    printf("[gltest] took %d ms\n", (int)((now() - t0) * 1000));
    printf("[gltest] done %d\n", failures);
    OSMesaDestroyContext(ctx);
    return failures != 0;
}
