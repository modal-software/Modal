// gpu.c: the same jobs on the CPU (src/tear) and on the GPU (a compute shader), the same answer.
//
// A map: out[i] = f(in[i]), f a few integer steps repeated `work` times. Every job writes only its own
// element, which is all either machine asks. What is measured: for how much work an element the GPU
// pays for the trip. Times are the median of RUNS, with the wait for the GPU in them.
//
//   gcc -O3 -march=native -std=gnu17 -I ../../src gpu.c ../../src/tear/tear.c -lEGL -lGLESv2 -pthread -o gpu && ./gpu
#include "tear/tear.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl31.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define RUNS 7
#define BLOCK 4096 // elements in a job of the CPU

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static int by_value(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

typedef struct
{
    const uint32_t *in;
    uint32_t *out;
    uint32_t n, work;
} Map;

static void map_job(void *ctx, uint32_t b, uint32_t worker)
{
    (void)worker;
    const Map *m = ctx;
    uint32_t from = b * BLOCK, to = from + BLOCK < m->n ? from + BLOCK : m->n;
    const uint32_t *restrict in = m->in;
    uint32_t *restrict out = m->out, x[8];
    for (uint32_t i = from; i < to; i += 8) // (n is a multiple of 8: a vector's elements side by side)
    {
        memcpy(x, in + i, sizeof x);
        for (uint32_t k = 0; k < m->work; k++)
        {
            for (int v = 0; v < 8; v++)
            {
                x[v] = (x[v] ^ x[v] >> 15) * 0x2c1b3c6du + k;
            }
        }
        memcpy(out + i, x, sizeof x);
    }
}

static const char shader[] = "#version 310 es\n"
                             "layout(local_size_x = 128) in;\n"
                             "layout(std430, binding = 0) readonly buffer A { uint a[]; };\n"
                             "layout(std430, binding = 1) writeonly buffer B { uint b[]; };\n"
                             "layout(location = 0) uniform uint work;\n"
                             "void main() {\n"
                             "    uint i = gl_GlobalInvocationID.x, x = a[i];\n"
                             "    for (uint k = 0u; k < work; k++) x = (x ^ x >> 15) * 0x2c1b3c6du + k;\n"
                             "    b[i] = x;\n"
                             "}\n";

static void need(int ok, const char *what)
{
    if (!ok)
    {
        fprintf(stderr, "gpu: %s\n", what);
        exit(1);
    }
}

static GLuint gpu_open(void)
{
    PFNEGLGETPLATFORMDISPLAYEXTPROC display = (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
    need(display != NULL, "no eglGetPlatformDisplayEXT");
    EGLDisplay d = display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    need(eglInitialize(d, NULL, NULL), "eglInitialize");
    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint config[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, 0, EGL_NONE};
    const EGLint context[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 1, EGL_NONE};
    EGLConfig c;
    EGLint n = 0;
    need(eglChooseConfig(d, config, &c, 1, &n) && n, "no config");
    EGLContext x = eglCreateContext(d, c, EGL_NO_CONTEXT, context);
    need(x != EGL_NO_CONTEXT && eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, x), "no context");
    printf("gpu: %s\n", glGetString(GL_RENDERER));
    GLuint s = glCreateShader(GL_COMPUTE_SHADER), p = glCreateProgram();
    const char *text = shader;
    glShaderSource(s, 1, &text, NULL);
    glCompileShader(s);
    glAttachShader(p, s);
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    need(ok, "the shader does not link");
    glUseProgram(p);
    return p;
}

int main(void)
{
    gpu_open();
    Tear *one = tear_open(1), *all = tear_open(0);
    printf("%9s %5s | %9s %9s %9s %9s | %s\n", "elements", "work", "1 core", "cores", "gpu", "+copies", "same");
    static const uint32_t sizes[] = {4096, 65536, 1u << 20, 1u << 22}, works[] = {1, 16, 256};
    int bad = 0;
    for (int s = 0; s < 4; s++)
    {
        uint32_t n = sizes[s];
        uint32_t *in = aligned_alloc(4096, n * 4), *out = aligned_alloc(4096, n * 4), *back = aligned_alloc(4096, n * 4);
        for (uint32_t i = 0; i < n; i++)
        {
            in[i] = i * 2654435761u;
        }
        GLuint buf[2];
        glGenBuffers(2, buf);
        for (int b = 0; b < 2; b++)
        {
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, (GLuint)b, buf[b]);
            glBufferData(GL_SHADER_STORAGE_BUFFER, n * 4, NULL, GL_DYNAMIC_COPY);
        }
        for (int w = 0; w < 3; w++)
        {
            Map m = {in, out, n, works[w]};
            double t[4][RUNS];
            for (int r = 0; r < RUNS; r++)
            {
                double a = now();
                tear_run(one, (n + BLOCK - 1) / BLOCK, 1, map_job, &m);
                double b = now();
                tear_run(all, (n + BLOCK - 1) / BLOCK, 1, map_job, &m);
                double c = now();
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, buf[0]);
                glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, n * 4, in);
                glFinish();
                double d = now();
                glUniform1ui(0, works[w]);
                glDispatchCompute(n / 128, 1, 1); // (4 M elements: 32768 groups, of the 65535 there can be)
                glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
                glFinish();
                double e = now();
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, buf[1]);
                const void *p = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, n * 4, GL_MAP_READ_BIT);
                need(p != NULL, "the result cannot be read");
                memcpy(back, p, n * 4);
                glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
                double f = now();
                t[0][r] = b - a, t[1][r] = c - b, t[2][r] = e - d, t[3][r] = f - c;
            }
            for (int k = 0; k < 4; k++)
            {
                qsort(t[k], RUNS, sizeof(double), by_value);
            }
            int same = memcmp(out, back, n * 4) == 0;
            bad |= !same;
            printf("%9u %5u | %9.3f %9.3f %9.3f %9.3f | %s\n", n, works[w], t[0][RUNS / 2], t[1][RUNS / 2],
                   t[2][RUNS / 2], t[3][RUNS / 2], same ? "yes" : "NO");
        }
        glDeleteBuffers(2, buf);
        free(in), free(out), free(back);
    }
    tear_close(one), tear_close(all);
    return bad;
}
