/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

/* GL frame workloads for counting what a frame costs the driver.
 *
 * Each scene renders frames into an offscreen "window" (an RGBA8 + depth
 * renderbuffer at the panel size) and ends each frame with glFlush(), as a
 * buffer swap would. The scenes imitate the GL clients of a tablet desktop:
 * the shell (textured, blended UI quads, glyph runs, a rounded-mask shader), a
 * Qt Quick application (a scrolling list and a layer rendered to a texture), a
 * browser compositor (tile and video plane uploads), glmark2-style scenes
 * (a lit mesh, a mipmapped texture, a 5x5 convolution, a grid updated every
 * frame with glBufferSubData or glMapBufferRange, a blurred desktop) and a
 * frame that reads pixels back.
 *
 * Per scene, it prints one JSON object with, per measured frame on average:
 * the driver's performance messages grouped by text (digits folded to '#'),
 * which give the flush reasons, blits and layout transitions of panfrost
 * (PAN_MESA_DEBUG=perf is not needed: they come through KHR_debug); the DRM
 * ioctls and mmaps of the frame when libpan_ioctl_count.so is preloaded
 * (SUBMIT = job chains, CREATE_BO = BO cache misses, MADVISE = BO cache
 * trips, munmap = mappings dropped on the way to the cache); and the CPU
 * time of the frame.
 *
 *    pgl-frames [--scene NAME[,NAME...]] [--frames N] [--warmup N]
 *               [--size WxH]
 *
 * Every scene runs in its own process, so BO caches and shader caches do not
 * carry over. On the drm-shim nothing executes: the times are CPU only.
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "pan_ioctl_count.h"
#include "pgl_egl.h"

#define MAX_REASONS 64
#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

/* ---------------------------------------------------------------------- */
/* Performance messages                                                    */

struct reason {
   char text[160];
   uint64_t count;
};

static struct reason reasons[MAX_REASONS];
static unsigned nr_reasons;
static uint64_t other_msgs;

static void GL_APIENTRY
debug_cb(GLenum source, GLenum type, GLuint id, GLenum severity,
         GLsizei length, const GLchar *msg, const void *data)
{
   if (type != GL_DEBUG_TYPE_PERFORMANCE_KHR) {
      other_msgs++;
      return;
   }

   char text[sizeof(reasons[0].text)];
   unsigned n = 0;
   for (const char *p = msg; *p && n < sizeof(text) - 1;) {
      if (isdigit((unsigned char)*p)) {
         text[n++] = '#';
         while (isdigit((unsigned char)*p))
            p++;
      } else {
         text[n++] = *p == '"' || *p == '\\' ? '\'' : *p;
         p++;
      }
   }
   text[n] = 0;

   for (unsigned i = 0; i < nr_reasons; i++) {
      if (!strcmp(reasons[i].text, text)) {
         reasons[i].count++;
         return;
      }
   }
   if (nr_reasons < MAX_REASONS) {
      memcpy(reasons[nr_reasons].text, text, n + 1);
      reasons[nr_reasons++].count = 1;
   }
}

/* ---------------------------------------------------------------------- */
/* GL helpers                                                              */

static unsigned W = 2240, H = 1400;
static GLuint window_fbo;
static uint64_t draws;

static uint64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

static GLuint
shader(GLenum stage, const char *src)
{
   GLuint s = glCreateShader(stage);
   glShaderSource(s, 1, &src, NULL);
   glCompileShader(s);
   GLint ok;
   glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
   if (!ok) {
      char log[2048];
      glGetShaderInfoLog(s, sizeof(log), NULL, log);
      fprintf(stderr, "shader compile failed:\n%s\n%s\n", log, src);
      exit(1);
   }
   return s;
}

static GLuint
program(const char *vs, const char *fs)
{
   GLuint p = glCreateProgram();
   GLuint v = shader(GL_VERTEX_SHADER, vs), f = shader(GL_FRAGMENT_SHADER, fs);
   glAttachShader(p, v);
   glAttachShader(p, f);
   glBindAttribLocation(p, 0, "a_pos");
   glBindAttribLocation(p, 1, "a_uv");
   glLinkProgram(p);
   GLint ok;
   glGetProgramiv(p, GL_LINK_STATUS, &ok);
   if (!ok) {
      char log[2048];
      glGetProgramInfoLog(p, sizeof(log), NULL, log);
      fprintf(stderr, "link failed:\n%s\n", log);
      exit(1);
   }
   glDeleteShader(v);
   glDeleteShader(f);
   return p;
}

static GLuint
texture(GLenum ifmt, GLenum fmt, GLenum type, unsigned w, unsigned h,
        bool mipmaps)
{
   unsigned bpp = fmt == GL_RED ? 1 : fmt == GL_RG ? 2 : 4;
   uint8_t *data = malloc((size_t)w * h * bpp);
   for (size_t i = 0; i < (size_t)w * h * bpp; i++)
      data[i] = (uint8_t)(i * 7 + (i >> 8));

   GLuint t;
   glGenTextures(1, &t);
   glBindTexture(GL_TEXTURE_2D, t);
   glTexImage2D(GL_TEXTURE_2D, 0, ifmt, w, h, 0, fmt, type, data);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
   if (mipmaps) {
      glGenerateMipmap(GL_TEXTURE_2D);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                      GL_LINEAR_MIPMAP_LINEAR);
   } else {
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
   }
   free(data);
   return t;
}

/* A texture with an FBO rendering into it. */
static GLuint
render_target(unsigned w, unsigned h, GLuint *tex)
{
   *tex = texture(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, w, h, false);
   GLuint fbo;
   glGenFramebuffers(1, &fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                          *tex, 0);
   if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
      pgl_die("render target");
   return fbo;
}

static void
create_window(void)
{
   GLuint rb[2];
   glGenRenderbuffers(2, rb);
   glBindRenderbuffer(GL_RENDERBUFFER, rb[0]);
   glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, W, H);
   glBindRenderbuffer(GL_RENDERBUFFER, rb[1]);
   glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, W, H);
   glGenFramebuffers(1, &window_fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, window_fbo);
   glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                             GL_RENDERBUFFER, rb[0]);
   glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT,
                             GL_RENDERBUFFER, rb[1]);
   if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
      pgl_die("window framebuffer");
}

static void
bind_window(void)
{
   glBindFramebuffer(GL_FRAMEBUFFER, window_fbo);
   glViewport(0, 0, W, H);
}

/* Column-major 4x4 matrices. */
static void
mat_identity(float m[16])
{
   memset(m, 0, 16 * sizeof(float));
   m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void
mat_mul(float out[16], const float a[16], const float b[16])
{
   float r[16];
   for (unsigned c = 0; c < 4; c++) {
      for (unsigned row = 0; row < 4; row++) {
         float s = 0;
         for (unsigned k = 0; k < 4; k++)
            s += a[k * 4 + row] * b[c * 4 + k];
         r[c * 4 + row] = s;
      }
   }
   memcpy(out, r, sizeof(r));
}

static void
mat_perspective(float m[16], float fovy, float aspect, float n, float f)
{
   float t = 1.0f / tanf(fovy / 2.0f);
   memset(m, 0, 16 * sizeof(float));
   m[0] = t / aspect;
   m[5] = t;
   m[10] = (f + n) / (n - f);
   m[11] = -1.0f;
   m[14] = 2.0f * f * n / (n - f);
}

static void
mat_rotate_xy_translate(float m[16], float ax, float ay, float tz)
{
   float cx = cosf(ax), sx = sinf(ax), cy = cosf(ay), sy = sinf(ay);
   float rx[16], ry[16];
   mat_identity(rx);
   mat_identity(ry);
   rx[5] = cx;
   rx[6] = sx;
   rx[9] = -sx;
   rx[10] = cx;
   ry[0] = cy;
   ry[2] = -sy;
   ry[8] = sy;
   ry[10] = cy;
   mat_mul(m, ry, rx);
   m[14] = tz;
}

/* Maps the unit quad to a pixel rectangle of a w x h target. */
static void
mat_rect(float m[16], float x, float y, float rw, float rh, unsigned w,
         unsigned h)
{
   mat_identity(m);
   m[0] = 2.0f * rw / w;
   m[5] = -2.0f * rh / h;
   m[12] = 2.0f * x / w - 1.0f;
   m[13] = 1.0f - 2.0f * y / h;
}

/* ---------------------------------------------------------------------- */
/* Shaders                                                                 */

#define VS_2D                                                                  \
   "#version 300 es\n"                                                         \
   "layout(location = 0) in vec2 a_pos;\n"                                     \
   "layout(location = 1) in vec2 a_uv;\n"                                      \
   "uniform mat4 u_matrix;\n"                                                  \
   "uniform vec4 u_uvrect;\n"                                                  \
   "out vec2 v_uv;\n"                                                          \
   "out vec2 v_mask;\n"                                                        \
   "void main() {\n"                                                           \
   "   v_uv = u_uvrect.xy + a_uv * u_uvrect.zw;\n"                             \
   "   v_mask = a_uv;\n"                                                       \
   "   gl_Position = u_matrix * vec4(a_pos, 0.0, 1.0);\n"                      \
   "}\n"

#define FS_HEADER                                                              \
   "#version 300 es\n"                                                         \
   "precision mediump float;\n"                                                \
   "in vec2 v_uv;\n"                                                           \
   "in vec2 v_mask;\n"                                                         \
   "uniform float u_opacity;\n"                                                \
   "out vec4 o;\n"

static const char *fs_solid = FS_HEADER
   "uniform vec4 u_color;\n"
   "void main() { o = u_color * u_opacity; }\n";

static const char *fs_tex = FS_HEADER
   "uniform sampler2D u_tex;\n"
   "void main() { o = texture(u_tex, v_uv) * u_opacity; }\n";

/* Rounded icon: texture times a mask. */
static const char *fs_shape = FS_HEADER
   "uniform sampler2D u_tex;\n"
   "uniform sampler2D u_mask;\n"
   "void main() {\n"
   "   o = texture(u_tex, v_uv) * texture(u_mask, v_mask).r * u_opacity;\n"
   "}\n";

/* Glyphs from a distance-field atlas. */
static const char *fs_text = FS_HEADER
   "uniform sampler2D u_tex;\n"
   "uniform vec4 u_color;\n"
   "void main() {\n"
   "   float d = texture(u_tex, v_uv).r;\n"
   "   float w = fwidth(d);\n"
   "   o = u_color * smoothstep(0.5 - w, 0.5 + w, d) * u_opacity;\n"
   "}\n";

/* Glyph runs come with per-vertex positions in pixels. */
static const char *vs_text =
   "#version 300 es\n"
   "layout(location = 0) in vec2 a_pos;\n"
   "layout(location = 1) in vec2 a_uv;\n"
   "uniform mat4 u_matrix;\n"
   "out vec2 v_uv;\n"
   "out vec2 v_mask;\n"
   "void main() {\n"
   "   v_uv = a_uv;\n"
   "   v_mask = a_uv;\n"
   "   gl_Position = u_matrix * vec4(a_pos, 0.0, 1.0);\n"
   "}\n";

/* Drop shadow of a layer: five taps. */
static const char *fs_shadow = FS_HEADER
   "uniform sampler2D u_tex;\n"
   "uniform vec2 u_step;\n"
   "void main() {\n"
   "   float a = 0.0;\n"
   "   for (int i = -2; i <= 2; i++)\n"
   "      a += texture(u_tex, v_uv + float(i) * u_step).a * 0.2;\n"
   "   vec4 c = texture(u_tex, v_uv);\n"
   "   o = (c + vec4(0.0, 0.0, 0.0, a * 0.5) * (1.0 - c.a)) * u_opacity;\n"
   "}\n";

/* Video plane conversion, BT.709 limited range. */
static const char *fs_yuv = FS_HEADER
   "uniform sampler2D u_tex;\n"
   "uniform sampler2D u_mask;\n"
   "void main() {\n"
   "   float y = texture(u_tex, v_uv).r - 0.0625;\n"
   "   vec2 uv = texture(u_mask, v_uv).rg - 0.5;\n"
   "   vec3 rgb = mat3(1.164, 1.164, 1.164, 0.0, -0.213, 2.112,\n"
   "                   1.793, -0.533, 0.0) * vec3(y, uv);\n"
   "   o = vec4(rgb, 1.0) * u_opacity;\n"
   "}\n";

/* Separable 9-tap blur. */
static const char *fs_blur = FS_HEADER
   "uniform sampler2D u_tex;\n"
   "uniform vec2 u_step;\n"
   "void main() {\n"
   "   const float w[5] = float[5](0.227, 0.195, 0.122, 0.054, 0.016);\n"
   "   vec4 c = texture(u_tex, v_uv) * w[0];\n"
   "   for (int i = 1; i < 5; i++) {\n"
   "      c += texture(u_tex, v_uv + float(i) * u_step) * w[i];\n"
   "      c += texture(u_tex, v_uv - float(i) * u_step) * w[i];\n"
   "   }\n"
   "   o = c * u_opacity;\n"
   "}\n";

/* 5x5 convolution. */
static const char *fs_conv = FS_HEADER
   "uniform sampler2D u_tex;\n"
   "uniform vec2 u_step;\n"
   "uniform float u_kernel[25];\n"
   "void main() {\n"
   "   vec4 c = vec4(0.0);\n"
   "   for (int y = 0; y < 5; y++)\n"
   "      for (int x = 0; x < 5; x++)\n"
   "         c += texture(u_tex, v_uv + vec2(x - 2, y - 2) * u_step) *\n"
   "              u_kernel[y * 5 + x];\n"
   "   o = c * u_opacity;\n"
   "}\n";

/* Lit mesh: per-pixel Blinn-Phong. */
static const char *vs_mesh =
   "#version 300 es\n"
   "layout(location = 0) in vec3 a_pos;\n"
   "layout(location = 1) in vec3 a_normal;\n"
   "uniform mat4 u_mvp;\n"
   "uniform mat4 u_mv;\n"
   "out vec3 v_normal;\n"
   "out vec3 v_view;\n"
   "void main() {\n"
   "   v_normal = mat3(u_mv) * a_normal;\n"
   "   v_view = -(u_mv * vec4(a_pos, 1.0)).xyz;\n"
   "   gl_Position = u_mvp * vec4(a_pos, 1.0);\n"
   "}\n";

static const char *fs_mesh =
   "#version 300 es\n"
   "precision mediump float;\n"
   "in vec3 v_normal;\n"
   "in vec3 v_view;\n"
   "uniform vec3 u_light;\n"
   "out vec4 o;\n"
   "void main() {\n"
   "   vec3 n = normalize(v_normal);\n"
   "   vec3 l = normalize(u_light);\n"
   "   vec3 h = normalize(l + normalize(v_view));\n"
   "   float d = max(dot(n, l), 0.0);\n"
   "   float s = pow(max(dot(n, h), 0.0), 32.0);\n"
   "   o = vec4(vec3(0.1, 0.1, 0.2) + d * vec3(0.6, 0.6, 0.8) + s, 1.0);\n"
   "}\n";

/* Textured cube. */
static const char *vs_cube =
   "#version 300 es\n"
   "layout(location = 0) in vec3 a_pos;\n"
   "layout(location = 1) in vec2 a_uv;\n"
   "uniform mat4 u_mvp;\n"
   "out vec2 v_uv;\n"
   "void main() {\n"
   "   v_uv = a_uv;\n"
   "   gl_Position = u_mvp * vec4(a_pos, 1.0);\n"
   "}\n";

static const char *fs_cube =
   "#version 300 es\n"
   "precision mediump float;\n"
   "in vec2 v_uv;\n"
   "uniform sampler2D u_tex;\n"
   "out vec4 o;\n"
   "void main() { o = texture(u_tex, v_uv); }\n";

/* Grid: position only, colour from height. */
static const char *vs_grid =
   "#version 300 es\n"
   "layout(location = 0) in vec3 a_pos;\n"
   "uniform mat4 u_mvp;\n"
   "out float v_h;\n"
   "void main() {\n"
   "   v_h = a_pos.z;\n"
   "   gl_Position = u_mvp * vec4(a_pos, 1.0);\n"
   "}\n";

static const char *fs_grid =
   "#version 300 es\n"
   "precision mediump float;\n"
   "in float v_h;\n"
   "out vec4 o;\n"
   "void main() { o = vec4(0.5 + v_h, 0.4, 0.8 - v_h, 1.0); }\n";

/* ---------------------------------------------------------------------- */
/* 2D drawing                                                              */

struct prog2d {
   GLuint prog;
   GLint matrix, uvrect, opacity, color, tex, mask, step, kernel;
};

static GLuint quad_vao, quad_vbo;
static GLuint text_vao, text_vbo;

#define TEXT_MAX_GLYPHS 1024

static struct prog2d
prog2d(const char *vs, const char *fs)
{
   struct prog2d p;
   p.prog = program(vs, fs);
   p.matrix = glGetUniformLocation(p.prog, "u_matrix");
   p.uvrect = glGetUniformLocation(p.prog, "u_uvrect");
   p.opacity = glGetUniformLocation(p.prog, "u_opacity");
   p.color = glGetUniformLocation(p.prog, "u_color");
   p.tex = glGetUniformLocation(p.prog, "u_tex");
   p.mask = glGetUniformLocation(p.prog, "u_mask");
   p.step = glGetUniformLocation(p.prog, "u_step");
   p.kernel = glGetUniformLocation(p.prog, "u_kernel");
   glUseProgram(p.prog);
   if (p.tex >= 0)
      glUniform1i(p.tex, 0);
   if (p.mask >= 0)
      glUniform1i(p.mask, 1);
   if (p.uvrect >= 0)
      glUniform4f(p.uvrect, 0, 0, 1, 1);
   return p;
}

static void
init_2d(void)
{
   static const float quad[] = {0, 0, 0, 0, 1, 0, 1, 0, 0, 1, 0, 1, 1, 1, 1, 1};

   glGenVertexArrays(1, &quad_vao);
   glBindVertexArray(quad_vao);
   glGenBuffers(1, &quad_vbo);
   glBindBuffer(GL_ARRAY_BUFFER, quad_vbo);
   glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
   glEnableVertexAttribArray(0);
   glEnableVertexAttribArray(1);
   glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
   glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);

   glGenVertexArrays(1, &text_vao);
   glBindVertexArray(text_vao);
   glGenBuffers(1, &text_vbo);
   glBindBuffer(GL_ARRAY_BUFFER, text_vbo);
   glBufferData(GL_ARRAY_BUFFER, TEXT_MAX_GLYPHS * 6 * 16, NULL,
                GL_DYNAMIC_DRAW);
   glEnableVertexAttribArray(0);
   glEnableVertexAttribArray(1);
   glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
   glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);
}

/* Draw a rectangle in pixels of the bound w x h target. */
static void
rect(const struct prog2d *p, float x, float y, float rw, float rh,
     unsigned w, unsigned h, float opacity)
{
   float m[16];
   mat_rect(m, x, y, rw, rh, w, h);
   glUseProgram(p->prog);
   glUniformMatrix4fv(p->matrix, 1, GL_FALSE, m);
   glUniform1f(p->opacity, opacity);
   glBindVertexArray(quad_vao);
   glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
   draws++;
}

/* A run of glyphs: positions written into the shared text VBO with
 * glBufferSubData at a running offset, one draw for the run. */
static unsigned text_offset;

static void
text_run(const struct prog2d *p, float x, float y, unsigned glyphs,
         unsigned seed)
{
   static float v[TEXT_MAX_GLYPHS * 6 * 4];
   if (glyphs > TEXT_MAX_GLYPHS)
      glyphs = TEXT_MAX_GLYPHS;
   if (text_offset + glyphs > TEXT_MAX_GLYPHS)
      text_offset = 0;

   for (unsigned g = 0; g < glyphs; g++) {
      float gx = x + g * 14.0f, gy = y, s = 16.0f;
      unsigned c = (seed + g * 7) % 64;
      float u = (c % 8) / 8.0f, t = (c / 8) / 8.0f, d = 1.0f / 8.0f;
      const float q[6][4] = {
         {gx, gy, u, t},         {gx + s, gy, u + d, t},
         {gx, gy + s, u, t + d}, {gx + s, gy, u + d, t},
         {gx + s, gy + s, u + d, t + d}, {gx, gy + s, u, t + d},
      };
      memcpy(&v[g * 24], q, sizeof(q));
   }

   glBindBuffer(GL_ARRAY_BUFFER, text_vbo);
   glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)text_offset * 6 * 16,
                   (GLsizeiptr)glyphs * 6 * 16, v);

   float m[16];
   mat_rect(m, 0, 0, 1, 1, W, H);
   glUseProgram(p->prog);
   glUniformMatrix4fv(p->matrix, 1, GL_FALSE, m);
   glUniform1f(p->opacity, 1.0f);
   glUniform4f(p->color, 1, 1, 1, 1);
   glBindVertexArray(text_vao);
   glDrawArrays(GL_TRIANGLES, text_offset * 6, glyphs * 6);
   text_offset += glyphs;
   draws++;
}

/* ---------------------------------------------------------------------- */
/* Scenes                                                                  */

static struct prog2d p_solid, p_tex, p_shape, p_text, p_shadow, p_yuv,
   p_blur, p_conv;
static GLuint t_wall, t_icons, t_glyphs, t_mask, t_app;

static void
init_ui(void)
{
   init_2d();
   p_solid = prog2d(VS_2D, fs_solid);
   p_tex = prog2d(VS_2D, fs_tex);
   p_shape = prog2d(VS_2D, fs_shape);
   p_text = prog2d(vs_text, fs_text);
   t_wall = texture(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 1024, 640, false);
   t_icons = texture(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 512, 512, false);
   t_glyphs = texture(GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1024, 1024, false);
   t_mask = texture(GL_R8, GL_RED, GL_UNSIGNED_BYTE, 64, 64, false);
   t_app = texture(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 1600, 1000, false);
}

static void
icon(float x, float y, float size, unsigned i, bool shaped)
{
   const struct prog2d *p = shaped ? &p_shape : &p_tex;
   glUseProgram(p->prog);
   glUniform4f(p->uvrect, (i % 8) / 8.0f, (i / 8 % 8) / 8.0f, 0.125f, 0.125f);
   glActiveTexture(GL_TEXTURE1);
   glBindTexture(GL_TEXTURE_2D, t_mask);
   glActiveTexture(GL_TEXTURE0);
   glBindTexture(GL_TEXTURE_2D, t_icons);
   rect(p, x, y, size, size, W, H, 1.0f);
   glUniform4f(p->uvrect, 0, 0, 1, 1);
}

/* New glyphs: a 32x32 region of the atlas. */
static void
glyph_upload(unsigned f)
{
   static uint8_t g[32 * 32];
   memset(g, (int)(f & 0xff), sizeof(g));
   glBindTexture(GL_TEXTURE_2D, t_glyphs);
   glTexSubImage2D(GL_TEXTURE_2D, 0, (f * 32) % 1024, (f / 32 * 32) % 1024,
                   32, 32, GL_RED, GL_UNSIGNED_BYTE, g);
}

/* The shell: wallpaper, an application window, the panel with indicators
 * and a clock, the launcher with rounded icons. */
static void
shell_init(void)
{
   init_ui();
}

static void
shell_frame(unsigned f)
{
   bind_window();
   glClearColor(0, 0, 0, 1);
   glClear(GL_COLOR_BUFFER_BIT);

   glDisable(GL_BLEND);
   glActiveTexture(GL_TEXTURE0);
   glBindTexture(GL_TEXTURE_2D, t_wall);
   rect(&p_tex, 0, 0, W, H, W, H, 1.0f);

   glEnable(GL_BLEND);
   glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

   /* The focused application's surface. */
   glBindTexture(GL_TEXTURE_2D, t_app);
   rect(&p_tex, 400, 200, 1600, 1000, W, H, 0.9f + 0.1f * sinf(f * 0.1f));

   glUseProgram(p_solid.prog);
   glUniform4f(p_solid.color, 0.1f, 0.1f, 0.1f, 1.0f);
   rect(&p_solid, 0, 0, W, 48, W, H, 0.95f);
   for (unsigned i = 0; i < 12; i++)
      icon(W - 60.0f - i * 52.0f, 8, 32, i, false);

   glActiveTexture(GL_TEXTURE0);
   glBindTexture(GL_TEXTURE_2D, t_glyphs);
   if (f % 30 == 0)
      glyph_upload(f);
   text_offset = 0;
   text_run(&p_text, W / 2 - 40.0f, 16, 5, f / 60);
   text_run(&p_text, 20, 16, 40, 3);

   glUseProgram(p_solid.prog);
   glUniform4f(p_solid.color, 0.05f, 0.05f, 0.05f, 1.0f);
   rect(&p_solid, 0, 48, 96, H - 48, W, H, 0.8f);
   for (unsigned i = 0; i < 10; i++)
      icon(16, 64.0f + i * 80.0f, 64, 20 + i, true);
}

/* A Qt Quick application: a header rendered as a layer with a drop shadow,
 * a list of rows (background, rounded icon, label, divider) scrolling. */
static GLuint layer_fbo, layer_tex;

static void
app_init(void)
{
   init_ui();
   p_shadow = prog2d(VS_2D, fs_shadow);
   layer_fbo = render_target(W, 96, &layer_tex);
}

static void
app_frame(unsigned f)
{
   /* The header layer. */
   glBindFramebuffer(GL_FRAMEBUFFER, layer_fbo);
   glViewport(0, 0, W, 96);
   glClearColor(0, 0, 0, 0);
   glClear(GL_COLOR_BUFFER_BIT);
   glDisable(GL_BLEND);
   glUseProgram(p_solid.prog);
   glUniform4f(p_solid.color, 0.2f, 0.3f, 0.6f, 1.0f);
   rect(&p_solid, 0, 0, W, 96, W, 96, 1.0f);

   bind_window();
   glClearColor(1, 1, 1, 1);
   glClear(GL_COLOR_BUFFER_BIT);
   glEnable(GL_BLEND);
   glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

   float scroll = (float)(f * 4 % 120);
   text_offset = 0;
   for (unsigned r = 0; r < 18; r++) {
      float y = 96.0f + r * 120.0f - scroll;
      glUseProgram(p_solid.prog);
      glUniform4f(p_solid.color, r & 1 ? 0.95f : 1.0f, 0.95f, 0.95f, 1.0f);
      rect(&p_solid, 0, y, W, 120, W, H, 1.0f);
      icon(24, y + 20, 80, r, true);
      glActiveTexture(GL_TEXTURE0);
      glBindTexture(GL_TEXTURE_2D, t_glyphs);
      text_run(&p_text, 130, y + 50, 30, r * 3);
      glUseProgram(p_solid.prog);
      glUniform4f(p_solid.color, 0.8f, 0.8f, 0.8f, 1.0f);
      rect(&p_solid, 130, y + 119, W - 130.0f, 1, W, H, 1.0f);
   }

   glActiveTexture(GL_TEXTURE0);
   glBindTexture(GL_TEXTURE_2D, layer_tex);
   glUseProgram(p_shadow.prog);
   glUniform2f(p_shadow.step, 0, 1.0f / 96);
   rect(&p_shadow, 0, 0, W, 96, W, H, 1.0f);
}

/* A browser compositor: 24 raster tiles of which four are uploaded again
 * each frame, a 720p video frame uploaded as two planes and converted, a
 * scrollbar. */
static GLuint tiles[24], t_y, t_uv;

static void
browser_init(void)
{
   init_ui();
   p_yuv = prog2d(VS_2D, fs_yuv);
   for (unsigned i = 0; i < ARRAY_LEN(tiles); i++)
      tiles[i] = texture(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 256, 256, false);
   t_y = texture(GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1280, 720, false);
   t_uv = texture(GL_RG8, GL_RG, GL_UNSIGNED_BYTE, 640, 360, false);
}

static void
browser_frame(unsigned f)
{
   static uint8_t tile[256 * 256 * 4], y[1280 * 720], uv[640 * 360 * 2];

   memset(tile, (int)(f & 0xff), sizeof(tile));
   for (unsigned i = 0; i < 4; i++) {
      glBindTexture(GL_TEXTURE_2D, tiles[(f * 4 + i) % ARRAY_LEN(tiles)]);
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 256, GL_RGBA,
                      GL_UNSIGNED_BYTE, tile);
   }
   memset(y, (int)(f & 0xff), sizeof(y));
   memset(uv, 0x80, sizeof(uv));
   glBindTexture(GL_TEXTURE_2D, t_y);
   glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1280, 720, GL_RED,
                   GL_UNSIGNED_BYTE, y);
   glBindTexture(GL_TEXTURE_2D, t_uv);
   glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 640, 360, GL_RG, GL_UNSIGNED_BYTE,
                   uv);

   bind_window();
   glClearColor(1, 1, 1, 1);
   glClear(GL_COLOR_BUFFER_BIT);
   glDisable(GL_BLEND);
   glActiveTexture(GL_TEXTURE0);
   for (unsigned i = 0; i < ARRAY_LEN(tiles); i++) {
      glBindTexture(GL_TEXTURE_2D, tiles[i]);
      rect(&p_tex, (i % 6) * 256.0f, 100.0f + (i / 6) * 256.0f, 256, 256, W,
           H, 1.0f);
   }

   glActiveTexture(GL_TEXTURE1);
   glBindTexture(GL_TEXTURE_2D, t_uv);
   glActiveTexture(GL_TEXTURE0);
   glBindTexture(GL_TEXTURE_2D, t_y);
   rect(&p_yuv, 1560, 200, 640, 360, W, H, 1.0f);

   glEnable(GL_BLEND);
   glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
   glUseProgram(p_solid.prog);
   glUniform4f(p_solid.color, 0.3f, 0.3f, 0.3f, 1.0f);
   rect(&p_solid, W - 12.0f, 100 + (f % 100) * 10.0f, 8, 120, W, H, 0.7f);
}

/* glmark2-style lit mesh: a torus of 160x80 vertices. */
static GLuint mesh_prog, mesh_vao;
static GLint mesh_mvp, mesh_mv, mesh_light;
static unsigned mesh_indices;

static void
build_init(void)
{
   const unsigned nu = 160, nv = 80;
   float *v = malloc(nu * nv * 6 * sizeof(float));
   uint16_t *idx = malloc(nu * nv * 6 * sizeof(uint16_t));
   unsigned n = 0;

   for (unsigned i = 0; i < nu; i++) {
      for (unsigned j = 0; j < nv; j++) {
         float u = i * 2.0f * (float)M_PI / nu, w = j * 2.0f * (float)M_PI / nv;
         float *p = &v[(i * nv + j) * 6];
         p[0] = (1.0f + 0.4f * cosf(w)) * cosf(u);
         p[1] = (1.0f + 0.4f * cosf(w)) * sinf(u);
         p[2] = 0.4f * sinf(w);
         p[3] = cosf(w) * cosf(u);
         p[4] = cosf(w) * sinf(u);
         p[5] = sinf(w);

         unsigned i1 = (i + 1) % nu, j1 = (j + 1) % nv;
         idx[n++] = i * nv + j;
         idx[n++] = i1 * nv + j;
         idx[n++] = i * nv + j1;
         idx[n++] = i1 * nv + j;
         idx[n++] = i1 * nv + j1;
         idx[n++] = i * nv + j1;
      }
   }
   mesh_indices = n;

   mesh_prog = program(vs_mesh, fs_mesh);
   mesh_mvp = glGetUniformLocation(mesh_prog, "u_mvp");
   mesh_mv = glGetUniformLocation(mesh_prog, "u_mv");
   mesh_light = glGetUniformLocation(mesh_prog, "u_light");

   GLuint bufs[2];
   glGenVertexArrays(1, &mesh_vao);
   glBindVertexArray(mesh_vao);
   glGenBuffers(2, bufs);
   glBindBuffer(GL_ARRAY_BUFFER, bufs[0]);
   glBufferData(GL_ARRAY_BUFFER, nu * nv * 6 * sizeof(float), v,
                GL_STATIC_DRAW);
   glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, bufs[1]);
   glBufferData(GL_ELEMENT_ARRAY_BUFFER, n * sizeof(uint16_t), idx,
                GL_STATIC_DRAW);
   glEnableVertexAttribArray(0);
   glEnableVertexAttribArray(1);
   glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 24, (void *)0);
   glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 24, (void *)12);
   free(v);
   free(idx);
}

static void
build_frame(unsigned f)
{
   float proj[16], mv[16], mvp[16];
   mat_perspective(proj, 1.0f, (float)W / H, 0.5f, 20.0f);
   mat_rotate_xy_translate(mv, f * 0.02f, f * 0.03f, -4.0f);
   mat_mul(mvp, proj, mv);

   bind_window();
   glEnable(GL_DEPTH_TEST);
   glDisable(GL_BLEND);
   glClearColor(0, 0, 0, 1);
   glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
   glUseProgram(mesh_prog);
   glUniformMatrix4fv(mesh_mvp, 1, GL_FALSE, mvp);
   glUniformMatrix4fv(mesh_mv, 1, GL_FALSE, mv);
   glUniform3f(mesh_light, 1, 1, 1);
   glBindVertexArray(mesh_vao);
   glDrawElements(GL_TRIANGLES, mesh_indices, GL_UNSIGNED_SHORT, 0);
   draws++;
   glDisable(GL_DEPTH_TEST);
}

/* glmark2-style textured cube with a mipmapped texture. */
static GLuint cube_prog, cube_vao, cube_tex;
static GLint cube_mvp;

static void
texture_init(void)
{
   static const float face[6][5] = {
      {-1, -1, 1, 0, 0}, {1, -1, 1, 1, 0}, {1, 1, 1, 1, 1},
      {-1, -1, 1, 0, 0}, {1, 1, 1, 1, 1},  {-1, 1, 1, 0, 1},
   };
   float v[36 * 5];
   for (unsigned fc = 0; fc < 6; fc++) {
      for (unsigned i = 0; i < 6; i++) {
         float x = face[i][0], y = face[i][1], z = face[i][2];
         float p[3];
         switch (fc) {
         case 0: p[0] = x; p[1] = y; p[2] = z; break;
         case 1: p[0] = -x; p[1] = y; p[2] = -z; break;
         case 2: p[0] = z; p[1] = y; p[2] = -x; break;
         case 3: p[0] = -z; p[1] = y; p[2] = x; break;
         case 4: p[0] = x; p[1] = z; p[2] = -y; break;
         default: p[0] = x; p[1] = -z; p[2] = y; break;
         }
         float *o = &v[(fc * 6 + i) * 5];
         o[0] = p[0];
         o[1] = p[1];
         o[2] = p[2];
         o[3] = face[i][3];
         o[4] = face[i][4];
      }
   }

   cube_prog = program(vs_cube, fs_cube);
   cube_mvp = glGetUniformLocation(cube_prog, "u_mvp");
   glUseProgram(cube_prog);
   glUniform1i(glGetUniformLocation(cube_prog, "u_tex"), 0);

   GLuint vbo;
   glGenVertexArrays(1, &cube_vao);
   glBindVertexArray(cube_vao);
   glGenBuffers(1, &vbo);
   glBindBuffer(GL_ARRAY_BUFFER, vbo);
   glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STATIC_DRAW);
   glEnableVertexAttribArray(0);
   glEnableVertexAttribArray(1);
   glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 20, (void *)0);
   glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 20, (void *)12);
   cube_tex = texture(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 512, 512, true);
}

static void
texture_frame(unsigned f)
{
   float proj[16], mv[16], mvp[16];
   mat_perspective(proj, 1.0f, (float)W / H, 0.5f, 20.0f);
   mat_rotate_xy_translate(mv, f * 0.02f, f * 0.03f, -5.0f);
   mat_mul(mvp, proj, mv);

   bind_window();
   glEnable(GL_DEPTH_TEST);
   glDisable(GL_BLEND);
   glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
   glUseProgram(cube_prog);
   glUniformMatrix4fv(cube_mvp, 1, GL_FALSE, mvp);
   glActiveTexture(GL_TEXTURE0);
   glBindTexture(GL_TEXTURE_2D, cube_tex);
   glBindVertexArray(cube_vao);
   glDrawArrays(GL_TRIANGLES, 0, 36);
   draws++;
   glDisable(GL_DEPTH_TEST);
}

/* glmark2-style 2D effect: a 5x5 convolution of an image to the window. */
static void
effect2d_init(void)
{
   init_2d();
   p_conv = prog2d(VS_2D, fs_conv);
   t_wall = texture(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 1024, 640, false);
   float k[25];
   for (unsigned i = 0; i < 25; i++)
      k[i] = 1.0f / 25.0f;
   glUseProgram(p_conv.prog);
   glUniform1fv(p_conv.kernel, 25, k);
   glUniform2f(p_conv.step, 1.0f / 1024, 1.0f / 640);
}

static void
effect2d_frame(unsigned f)
{
   bind_window();
   glDisable(GL_BLEND);
   glClear(GL_COLOR_BUFFER_BIT);
   glActiveTexture(GL_TEXTURE0);
   glBindTexture(GL_TEXTURE_2D, t_wall);
   rect(&p_conv, 0, 0, W, H, W, H, 1.0f);
}

/* glmark2-style buffer update: a 100x100 grid whose heights in half of the
 * buffer change every frame. */
#define GRID 100
static GLuint grid_prog, grid_vao, grid_vbo;
static GLint grid_mvp;
static unsigned grid_indices;
static bool grid_map;

static void
buffer_init_common(void)
{
   float *v = calloc(GRID * GRID * 3, sizeof(float));
   uint16_t *idx = malloc((GRID - 1) * (GRID - 1) * 6 * sizeof(uint16_t));
   unsigned n = 0;
   for (unsigned y = 0; y < GRID; y++) {
      for (unsigned x = 0; x < GRID; x++) {
         v[(y * GRID + x) * 3 + 0] = x * 2.0f / GRID - 1.0f;
         v[(y * GRID + x) * 3 + 1] = y * 2.0f / GRID - 1.0f;
      }
   }
   for (unsigned y = 0; y + 1 < GRID; y++) {
      for (unsigned x = 0; x + 1 < GRID; x++) {
         idx[n++] = y * GRID + x;
         idx[n++] = y * GRID + x + 1;
         idx[n++] = (y + 1) * GRID + x;
         idx[n++] = y * GRID + x + 1;
         idx[n++] = (y + 1) * GRID + x + 1;
         idx[n++] = (y + 1) * GRID + x;
      }
   }
   grid_indices = n;

   grid_prog = program(vs_grid, fs_grid);
   grid_mvp = glGetUniformLocation(grid_prog, "u_mvp");

   GLuint ibo;
   glGenVertexArrays(1, &grid_vao);
   glBindVertexArray(grid_vao);
   glGenBuffers(1, &grid_vbo);
   glBindBuffer(GL_ARRAY_BUFFER, grid_vbo);
   glBufferData(GL_ARRAY_BUFFER, GRID * GRID * 3 * sizeof(float), v,
                GL_STREAM_DRAW);
   glGenBuffers(1, &ibo);
   glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
   glBufferData(GL_ELEMENT_ARRAY_BUFFER, n * sizeof(uint16_t), idx,
                GL_STATIC_DRAW);
   glEnableVertexAttribArray(0);
   glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 12, (void *)0);
   free(v);
   free(idx);
}

static void
buffer_subdata_init(void)
{
   grid_map = false;
   buffer_init_common();
}

static void
buffer_map_init(void)
{
   grid_map = true;
   buffer_init_common();
}

static void
buffer_frame(unsigned f)
{
   /* Rows [first, first + GRID / 2) get new heights. */
   const unsigned rows = GRID / 2, first = (f * 7) % (GRID - rows);
   const GLintptr off = (GLintptr)first * GRID * 3 * sizeof(float);
   const GLsizeiptr size = (GLsizeiptr)rows * GRID * 3 * sizeof(float);
   static float v[GRID * GRID * 3];

   float *dst = v;
   glBindBuffer(GL_ARRAY_BUFFER, grid_vbo);
   if (grid_map) {
      dst = glMapBufferRange(GL_ARRAY_BUFFER, off, size,
                             GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_RANGE_BIT);
      if (!dst)
         pgl_die("glMapBufferRange");
   }
   for (unsigned y = 0; y < rows; y++) {
      for (unsigned x = 0; x < GRID; x++) {
         float *p = &dst[(y * GRID + x) * 3];
         p[0] = x * 2.0f / GRID - 1.0f;
         p[1] = (first + y) * 2.0f / GRID - 1.0f;
         p[2] = 0.1f * sinf(x * 0.2f + f * 0.1f);
      }
   }
   if (grid_map)
      glUnmapBuffer(GL_ARRAY_BUFFER);
   else
      glBufferSubData(GL_ARRAY_BUFFER, off, size, v);

   float proj[16], mv[16], mvp[16];
   mat_perspective(proj, 1.0f, (float)W / H, 0.5f, 20.0f);
   mat_rotate_xy_translate(mv, -0.8f, 0.0f, -2.5f);
   mat_mul(mvp, proj, mv);

   bind_window();
   glEnable(GL_DEPTH_TEST);
   glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
   glUseProgram(grid_prog);
   glUniformMatrix4fv(grid_mvp, 1, GL_FALSE, mvp);
   glBindVertexArray(grid_vao);
   glDrawElements(GL_TRIANGLES, grid_indices, GL_UNSIGNED_SHORT, 0);
   draws++;
   glDisable(GL_DEPTH_TEST);
}

/* glmark2-style desktop: four windows, each blurred through two half-size
 * render targets and composited with its blurred copy as a shadow. */
static GLuint blur_fbo[2], blur_tex[2], win_tex[4];

static void
desktop_init(void)
{
   init_ui();
   p_blur = prog2d(VS_2D, fs_blur);
   for (unsigned i = 0; i < 2; i++)
      blur_fbo[i] = render_target(400, 300, &blur_tex[i]);
   for (unsigned i = 0; i < 4; i++)
      win_tex[i] = texture(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 800, 600,
                           false);
}

static void
desktop_frame(unsigned f)
{
   bind_window();
   glDisable(GL_BLEND);
   glActiveTexture(GL_TEXTURE0);
   glBindTexture(GL_TEXTURE_2D, t_wall);
   rect(&p_tex, 0, 0, W, H, W, H, 1.0f);

   for (unsigned i = 0; i < 4; i++) {
      float x = 100.0f + i * 420.0f + 30.0f * sinf(f * 0.05f + i);
      float y = 150.0f + i * 160.0f;

      glDisable(GL_BLEND);
      glBindFramebuffer(GL_FRAMEBUFFER, blur_fbo[0]);
      glViewport(0, 0, 400, 300);
      glBindTexture(GL_TEXTURE_2D, win_tex[i]);
      glUseProgram(p_blur.prog);
      glUniform2f(p_blur.step, 1.0f / 800, 0);
      rect(&p_blur, 0, 0, 400, 300, 400, 300, 1.0f);

      glBindFramebuffer(GL_FRAMEBUFFER, blur_fbo[1]);
      glBindTexture(GL_TEXTURE_2D, blur_tex[0]);
      glUniform2f(p_blur.step, 0, 1.0f / 300);
      rect(&p_blur, 0, 0, 400, 300, 400, 300, 1.0f);

      bind_window();
      glEnable(GL_BLEND);
      glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
      glBindTexture(GL_TEXTURE_2D, blur_tex[1]);
      rect(&p_tex, x + 10, y + 10, 800, 600, W, H, 0.5f);
      glBindTexture(GL_TEXTURE_2D, win_tex[i]);
      rect(&p_tex, x, y, 800, 600, W, H, 1.0f);
   }
}

/* A frame that ends with a small glReadPixels, as a colour picker or a
 * grab of an item would. */
static void
readback_init(void)
{
   init_ui();
}

static void
readback_frame(unsigned f)
{
   static uint8_t px[64 * 64 * 4];

   shell_frame(f);
   glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, px);
}

struct scene {
   const char *name;
   void (*init)(void);
   void (*frame)(unsigned f);
};

static const struct scene scenes[] = {
   {"shell", shell_init, shell_frame},
   {"qt-app", app_init, app_frame},
   {"browser", browser_init, browser_frame},
   {"glmark-build", build_init, build_frame},
   {"glmark-texture", texture_init, texture_frame},
   {"glmark-effect2d", effect2d_init, effect2d_frame},
   {"glmark-buffer-subdata", buffer_subdata_init, buffer_frame},
   {"glmark-buffer-map", buffer_map_init, buffer_frame},
   {"glmark-desktop", desktop_init, desktop_frame},
   {"readback", readback_init, readback_frame},
};

/* ---------------------------------------------------------------------- */
/* Measurement                                                             */

static int
cmp_u64(const void *a, const void *b)
{
   uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
   return x < y ? -1 : x > y;
}

static void
print_reasons(const char *key, const struct reason *r, unsigned n,
              unsigned frames)
{
   printf(", \"%s\": {", key);
   for (unsigned i = 0; i < n; i++) {
      printf("%s\"%s\": %.2f", i ? ", " : "", r[i].text,
             (double)r[i].count / frames);
   }
   printf("}");
}

static void
run_scene(const struct scene *s, unsigned warmup, unsigned frames)
{
   struct pgl_egl egl;
   if (!pgl_egl_init(&egl, 3, 0, debug_cb, NULL)) {
      fprintf(stderr, "pgl-frames: no GLES 3.0 context\n");
      exit(1);
   }

   pan_ioctl_count_snapshot_fn snapshot =
      (pan_ioctl_count_snapshot_fn)dlsym(RTLD_DEFAULT,
                                         PAN_IOCTL_COUNT_SNAPSHOT);

   create_window();
   s->init();
   glFinish();

   for (unsigned f = 0; f < warmup; f++) {
      s->frame(f);
      glFlush();
   }
   glFinish();

   struct reason warm[MAX_REASONS];
   unsigned nr_warm = nr_reasons;
   memcpy(warm, reasons, sizeof(warm));
   nr_reasons = 0;
   draws = 0;

   struct pan_ioctl_counts c0 = {0}, c1 = {0};
   uint64_t *cpu = calloc(frames, sizeof(uint64_t));
   uint64_t frames_with_create = 0, max_submit = 0, prev_create, prev_submit;

   if (snapshot)
      snapshot(&c0);
   prev_create = c0.calls[PAN_IOCTL_COUNT_DRIVER_BASE + 0x02];
   prev_submit = c0.calls[PAN_IOCTL_COUNT_DRIVER_BASE + 0x00];

   for (unsigned f = 0; f < frames; f++) {
      uint64_t t0 = now_ns();
      s->frame(warmup + f);
      glFlush();
      cpu[f] = now_ns() - t0;

      if (snapshot) {
         struct pan_ioctl_counts c;
         snapshot(&c);
         uint64_t create = c.calls[PAN_IOCTL_COUNT_DRIVER_BASE + 0x02];
         uint64_t submit = c.calls[PAN_IOCTL_COUNT_DRIVER_BASE + 0x00];
         frames_with_create += create != prev_create;
         if (submit - prev_submit > max_submit)
            max_submit = submit - prev_submit;
         prev_create = create;
         prev_submit = submit;
      }
   }
   if (snapshot)
      snapshot(&c1);

   qsort(cpu, frames, sizeof(uint64_t), cmp_u64);

   printf("{\"scene\": \"%s\", \"size\": \"%ux%u\", \"frames\": %u, "
          "\"draws_per_frame\": %.1f, \"cpu_ms_med\": %.3f, "
          "\"cpu_ms_min\": %.3f",
          s->name, W, H, frames, (double)draws / frames,
          cpu[frames / 2] / 1e6, cpu[0] / 1e6);

   if (snapshot) {
      printf(", \"ioctls_per_frame\": {");
      bool first = true;
      for (unsigned i = 0; i < PAN_IOCTL_COUNT_NR; i++) {
         uint64_t n = c1.calls[i] - c0.calls[i];
         if (!n)
            continue;
         const char *name = pan_ioctl_count_name(i);
         char buf[16];
         if (!name) {
            snprintf(buf, sizeof(buf), "nr_%02x", i);
            name = buf;
         }
         printf("%s\"%s\": %.2f", first ? "" : ", ", name,
                (double)n / frames);
         first = false;
      }
      printf("%s\"mmap\": %.2f, \"munmap\": %.2f}", first ? "" : ", ",
             (double)(c1.mmaps - c0.mmaps) / frames,
             (double)(c1.munmaps - c0.munmaps) / frames);
      printf(", \"frames_with_bo_create\": %llu, \"max_submits_in_a_frame\": "
             "%llu",
             (unsigned long long)frames_with_create,
             (unsigned long long)max_submit);
   }

   print_reasons("perf_per_frame", reasons, nr_reasons, frames);
   print_reasons("perf_warmup_total", warm, nr_warm, 1);
   printf("}\n");
   fflush(stdout);

   free(cpu);
   pgl_egl_finish(&egl);
}

static void
usage(void)
{
   fprintf(stderr, "usage: pgl-frames [--scene NAME[,NAME...]] [--frames N] "
                   "[--warmup N] [--size WxH]\nscenes:");
   for (unsigned i = 0; i < ARRAY_LEN(scenes); i++)
      fprintf(stderr, " %s", scenes[i].name);
   fprintf(stderr, "\n");
   exit(2);
}

int
main(int argc, char **argv)
{
   unsigned frames = 120, warmup = 10;
   bool want[ARRAY_LEN(scenes)];

   for (unsigned i = 0; i < ARRAY_LEN(scenes); i++)
      want[i] = true;

   for (int i = 1; i < argc; i++) {
      if (!strcmp(argv[i], "--frames") && i + 1 < argc) {
         frames = (unsigned)strtoul(argv[++i], NULL, 0);
      } else if (!strcmp(argv[i], "--warmup") && i + 1 < argc) {
         warmup = (unsigned)strtoul(argv[++i], NULL, 0);
      } else if (!strcmp(argv[i], "--size") && i + 1 < argc) {
         if (sscanf(argv[++i], "%ux%u", &W, &H) != 2 || !W || !H)
            usage();
      } else if (!strcmp(argv[i], "--scene") && i + 1 < argc) {
         char *list = strdup(argv[++i]);
         for (unsigned s = 0; s < ARRAY_LEN(scenes); s++)
            want[s] = false;
         for (char *tok = strtok(list, ","); tok; tok = strtok(NULL, ",")) {
            bool found = false;
            for (unsigned s = 0; s < ARRAY_LEN(scenes); s++) {
               if (!strcmp(tok, scenes[s].name))
                  want[s] = found = true;
            }
            if (!found)
               usage();
         }
         free(list);
      } else {
         usage();
      }
   }
   if (!frames)
      usage();

   int status = 0;
   for (unsigned s = 0; s < ARRAY_LEN(scenes); s++) {
      if (!want[s])
         continue;

      fflush(stdout);
      pid_t pid = fork();
      if (pid == 0) {
         run_scene(&scenes[s], warmup, frames);
         exit(0);
      }

      int st;
      if (pid < 0 || waitpid(pid, &st, 0) < 0 || !WIFEXITED(st) ||
          WEXITSTATUS(st)) {
         fprintf(stderr, "pgl-frames: scene %s failed\n", scenes[s].name);
         status = 1;
      }
   }
   return status;
}
