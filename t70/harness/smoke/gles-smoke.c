/*
 * gles-smoke: offscreen GLES 3.1 smoke test for the panfrost gallium driver.
 *
 *   gles-smoke [--strict] [--frames N]   run everything below
 *   gles-smoke --info                    print EGL/GL strings, the path of the
 *                                        libgallium that got loaded, a few
 *                                        limits and every GL/EGL extension
 *                                        (one per line, to diff two builds)
 *
 * EGL surfaceless + framebuffer objects only, so it runs on the panfrost
 * drm-shim (smoke-gl.sh) and on the tablet alike. Per frame:
 *   uploads   RGBA8 2D (TexImage, TexSubImage, GenerateMipmap), TexStorage
 *             with every level, RGB8 with UNPACK_ALIGNMENT 1 and odd size,
 *             PBO upload, 2D array, 3D, cube map, RGBA16F, RGB10_A2,
 *             SRGB8_ALPHA8, RGBA8UI, R11F_G11F_B10F, DEPTH_COMPONENT24,
 *             ETC2 RGB8 (+ ASTC 4x4 LDR if exposed)
 *   draws     direct, indexed u8/u16/u32 (each in its own scissor box),
 *             primitive restart strip, instanced (elements 4 instances,
 *             arrays 3 instances, divisor 1, blended), DrawElementsIndirect
 *             (3 instances, base vertex 4), DrawElementsIndirect with count
 *             0, DrawArraysIndirect (2 instances, first 4), an indirect draw
 *             whose command a compute shader writes, points, lines,
 *             blend/depth/stencil/scissor, two render targets, occlusion
 *             query, transform feedback with rasterizer discard;
 *             EXT_multi_draw_indirect if exposed: MultiDrawElementsIndirect
 *             (3 commands, stride 32, a count-0 command in the middle, base
 *             vertex and first index) and MultiDrawArraysIndirect (2
 *             commands, tightly packed)
 *   compute   DispatchCompute (shared memory + barrier, SSBO, image store,
 *             atomic counter), DispatchComputeIndirect, one with 0 groups
 *   MSAA      4x texture + 4x depth renderbuffer, texelFetch of a sample,
 *             BlitFramebuffer resolve; 4x renderbuffer resolve;
 *             EXT_multisampled_render_to_texture if exposed
 *   readback  ReadPixels to memory and into a PBO, CopyTexSubImage2D, scaled
 *             linear blit, the transform feedback buffer, a fence
 *
 * Every tested draw lands on pixels that no later draw touches, so each
 * readback check isolates one draw (layout in frame()). The expected values
 * hold for any conformant implementation: smoke-gl.sh runs the program with
 * --strict on the system's llvmpipe as the reference.
 *
 * Exit status: 0 when nothing raised a GL error and every shader compiled;
 * readback values are compared and counted but only fail the run with
 * --strict (nothing executes on the shim, where they are all wrong).
 */
#define _GNU_SOURCE
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl31.h>
#include <GLES2/gl2ext.h>

#define W 64
#define H 64

static int gl_errors;
static int checks, checks_ok;
static bool verbose_checks = true;

#define CHECK(what) check_gl(what, __LINE__)

static void
check_gl(const char *what, int line)
{
   GLenum e;
   while ((e = glGetError()) != GL_NO_ERROR) {
      fprintf(stderr, "gles-smoke: GL error 0x%x after %s (line %d)\n", e, what, line);
      gl_errors++;
   }
}

static void
die(const char *what)
{
   fprintf(stderr, "gles-smoke: %s failed (EGL 0x%x, GL 0x%x)\n", what, eglGetError(),
           glGetError());
   exit(1);
}

static bool
has_ext(const char *name)
{
   GLint n = 0;
   glGetIntegerv(GL_NUM_EXTENSIONS, &n);
   for (GLint i = 0; i < n; i++) {
      if (!strcmp((const char *)glGetStringi(GL_EXTENSIONS, i), name))
         return true;
   }
   return false;
}

/* Compare a readback with what the hardware should have produced. */
static void
expect_rgba(const char *what, const GLubyte *got, unsigned r, unsigned g, unsigned b, unsigned a)
{
   unsigned want[4] = {r, g, b, a};
   bool ok = true;
   for (int i = 0; i < 4; i++)
      ok &= abs((int)got[i] - (int)want[i]) <= 2;
   checks++;
   checks_ok += ok;
   if (verbose_checks)
      printf("  check %-28s %s  got %02x%02x%02x%02x want %02x%02x%02x%02x\n", what,
             ok ? "match   " : "MISMATCH", got[0], got[1], got[2], got[3], r, g, b, a);
}

/* Pixel (x, y) of a W x H RGBA8 readback. */
static void
expect_px(const char *what, const GLubyte *img, int x, int y, unsigned r, unsigned g, unsigned b,
          unsigned a)
{
   char name[64];
   snprintf(name, sizeof(name), "%s (%d,%d)", what, x, y);
   expect_rgba(name, img + (y * W + x) * 4, r, g, b, a);
}

static void
expect_floats(const char *what, const GLfloat *got, const GLfloat *want, int n)
{
   bool ok = true;
   for (int i = 0; i < n; i++)
      ok &= got[i] > want[i] - 1e-5f && got[i] < want[i] + 1e-5f;
   checks++;
   checks_ok += ok;
   if (verbose_checks) {
      printf("  check %-28s %s  got", what, ok ? "match   " : "MISMATCH");
      for (int i = 0; i < n; i++)
         printf(" %g", got[i]);
      printf("\n");
   }
}

static void
expect_u32(const char *what, uint32_t got, uint32_t want)
{
   checks++;
   checks_ok += got == want;
   if (verbose_checks)
      printf("  check %-28s %s  got %u want %u\n", what, got == want ? "match   " : "MISMATCH",
             got, want);
}

static GLuint
shader(GLenum type, const char *src)
{
   GLuint s = glCreateShader(type);
   GLint ok = 0;
   glShaderSource(s, 1, &src, NULL);
   glCompileShader(s);
   glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
   if (!ok) {
      char log[2048];
      glGetShaderInfoLog(s, sizeof(log), NULL, log);
      fprintf(stderr, "gles-smoke: shader compile failed:\n%s\n%s\n", log, src);
      exit(1);
   }
   return s;
}

static GLuint
link(GLuint p)
{
   GLint ok = 0;
   glLinkProgram(p);
   glGetProgramiv(p, GL_LINK_STATUS, &ok);
   if (!ok) {
      char log[2048];
      glGetProgramInfoLog(p, sizeof(log), NULL, log);
      fprintf(stderr, "gles-smoke: link failed:\n%s\n", log);
      exit(1);
   }
   return p;
}

static GLuint
program(const char *vs, const char *fs)
{
   GLuint p = glCreateProgram();
   glAttachShader(p, shader(GL_VERTEX_SHADER, vs));
   glAttachShader(p, shader(GL_FRAGMENT_SHADER, fs));
   return link(p);
}

static GLuint
compute_program(const char *cs)
{
   GLuint p = glCreateProgram();
   glAttachShader(p, shader(GL_COMPUTE_SHADER, cs));
   return link(p);
}

/* ---- shaders ------------------------------------------------------------ */

/* Vertex: position scaled and moved by uniforms, per-instance offset
 * (divisor 1), point size. */
static const char *vs_color =
   "#version 310 es\n"
   "layout(location = 0) in vec2 pos;\n"
   "layout(location = 1) in vec2 inst_offset;\n"
   "uniform float scale;\n"
   "uniform vec2 at;\n"
   "void main() {\n"
   "   gl_Position = vec4(pos * scale + inst_offset + at, 0.0, 1.0);\n"
   "   gl_PointSize = 4.0;\n"
   "}\n";

/* Two render targets, solid colors from a uniform. */
static const char *fs_color =
   "#version 310 es\n"
   "precision mediump float;\n"
   "uniform vec4 color;\n"
   "layout(location = 0) out vec4 out0;\n"
   "layout(location = 1) out vec4 out1;\n"
   "void main() { out0 = color; out1 = color.bgra; }\n";

/* Full-screen triangle that writes texelFetch() of one texture kind into
 * pixel (0,0) of a 1x1 target. */
static const char *vs_fullscreen =
   "#version 310 es\n"
   "void main() {\n"
   "   vec2 p = vec2(float((gl_VertexID & 1) << 2) - 1.0, float((gl_VertexID & 2) << 1) - 1.0);\n"
   "   gl_Position = vec4(p, 0.0, 1.0);\n"
   "}\n";

static const char *fs_fetch =
   "#version 310 es\n"
   "precision highp float;\n"
   "precision highp int;\n"
   "uniform int kind;\n"
   "uniform highp sampler2D t2d;\n"
   "uniform highp sampler2DArray t2da;\n"
   "uniform highp sampler3D t3d;\n"
   "uniform highp samplerCube tcube;\n"
   "uniform highp usampler2D t2du;\n"
   "uniform highp sampler2DMS tms;\n"
   "out vec4 o;\n"
   "void main() {\n"
   "   if (kind == 0) o = texelFetch(t2d, ivec2(3, 2), 0);\n"
   "   else if (kind == 1) o = texelFetch(t2d, ivec2(1, 1), 2);\n"
   "   else if (kind == 2) o = texelFetch(t2da, ivec3(5, 6, 3), 0);\n"
   "   else if (kind == 3) o = texelFetch(t3d, ivec3(1, 2, 3), 0);\n"
   "   else if (kind == 4) o = textureLod(tcube, vec3(1.0, 0.0, 0.0), 0.0);\n"
   "   else if (kind == 5) o = vec4(texelFetch(t2du, ivec2(2, 1), 0)) / 255.0;\n"
   "   else if (kind == 6) o = texelFetch(tms, ivec2(1, 1), 2);\n"
   "   else if (kind == 8) o = texelFetch(t2d, ivec2(6, 10), 1);\n"
   "   else o = textureLod(t2d, vec2(0.5), 0.0);\n"
   "}\n";

static const char *vs_xfb =
   "#version 310 es\n"
   "layout(location = 0) in vec2 pos;\n"
   "out vec2 moved;\n"
   "void main() { moved = pos * 0.5 + vec2(0.25); gl_Position = vec4(moved, 0.0, 1.0); }\n";

static const char *fs_white =
   "#version 310 es\n"
   "precision mediump float;\n"
   "out vec4 o;\n"
   "void main() { o = vec4(1.0); }\n";

/* 64 invocations: shared-memory reduction, SSBO, image store, atomic counter. */
static const char *cs_main =
   "#version 310 es\n"
   "layout(local_size_x = 64) in;\n"
   "layout(std430, binding = 0) buffer Out { uint v[]; } outb;\n"
   "layout(rgba8, binding = 0) writeonly uniform highp image2D img;\n"
   "layout(binding = 0, offset = 0) uniform atomic_uint counter;\n"
   "shared uint s[64];\n"
   "void main() {\n"
   "   uint i = gl_LocalInvocationIndex;\n"
   "   uint g = gl_WorkGroupID.x;\n"
   "   s[i] = i;\n"
   "   barrier();\n"
   "   uint j = s[63u - i];\n"
   "   outb.v[g * 64u + i] = (63u - j) * 3u + 1u + g * 1000u;\n"
   "   imageStore(img, ivec2(int(i % 8u), int(i / 8u)), vec4(0.25, 0.5, 0.75, 1.0));\n"
   "   atomicCounterIncrement(counter);\n"
   "}\n";

/* Writes a DrawElementsIndirectCommand for the indirect-from-compute draw:
 * 6 indices, 1 instance, first index 0, base vertex 0. */
static const char *cs_indirect =
   "#version 310 es\n"
   "layout(local_size_x = 1) in;\n"
   "layout(std430, binding = 1) buffer Cmd { uint c[5]; } cmd;\n"
   "void main() { cmd.c[0] = 6u; cmd.c[1] = 1u; cmd.c[2] = 0u; cmd.c[3] = 0u; cmd.c[4] = 0u; }\n";

/* ---- texture uploads ----------------------------------------------------- */

struct textures {
   GLuint t2d, tstore, trgb, tpbo, t2da, t3d, tcube, thalf, t1010102, tsrgb, tui, tr11, tdepth,
      tetc2, tastc;
};

static void
fill(GLubyte *p, size_t n, unsigned seed)
{
   for (size_t i = 0; i < n; i++)
      p[i] = (GLubyte)((i * 37 + seed * 11) & 0xff);
}

static GLuint
new_tex(GLenum target)
{
   GLuint t;
   glGenTextures(1, &t);
   glBindTexture(target, t);
   glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   return t;
}

static void
upload_textures(struct textures *t, bool astc)
{
   static GLubyte buf[64 * 64 * 4 * 4];

   /* RGBA8 2D: full image, then a sub-rectangle, then mipmaps. */
   fill(buf, 64 * 64 * 4, 1);
   t->t2d = new_tex(GL_TEXTURE_2D);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
   memset(buf, 0x80, 16 * 16 * 4);
   glTexSubImage2D(GL_TEXTURE_2D, 0, 8, 8, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, buf);
   glGenerateMipmap(GL_TEXTURE_2D);
   CHECK("RGBA8 TexImage/TexSubImage/GenerateMipmap");

   /* Immutable storage, every level uploaded by hand. */
   t->tstore = new_tex(GL_TEXTURE_2D);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
   glTexStorage2D(GL_TEXTURE_2D, 4, GL_RGBA8, 32, 32);
   for (int l = 0; l < 4; l++) {
      int s = 32 >> l;
      fill(buf, s * s * 4, 10 + l);
      glTexSubImage2D(GL_TEXTURE_2D, l, 0, 0, s, s, GL_RGBA, GL_UNSIGNED_BYTE, buf);
   }
   CHECK("TexStorage2D levels");

   /* RGB8, odd size, tightly packed rows. */
   glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
   fill(buf, 33 * 17 * 3, 2);
   t->trgb = new_tex(GL_TEXTURE_2D);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, 33, 17, 0, GL_RGB, GL_UNSIGNED_BYTE, buf);
   glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
   CHECK("RGB8 33x17 align 1");

   /* Upload from a pixel unpack buffer at an offset. */
   GLuint pbo;
   glGenBuffers(1, &pbo);
   glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo);
   fill(buf, 256 + 32 * 32 * 4, 3);
   glBufferData(GL_PIXEL_UNPACK_BUFFER, 256 + 32 * 32 * 4, buf, GL_STREAM_DRAW);
   t->tpbo = new_tex(GL_TEXTURE_2D);
   glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 32, 32);
   glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, (void *)256);
   glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
   glDeleteBuffers(1, &pbo);
   CHECK("PBO upload");

   /* 2D array (4 layers), 3D, cube. */
   fill(buf, 16 * 16 * 4 * 4, 4);
   t->t2da = new_tex(GL_TEXTURE_2D_ARRAY);
   glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 16, 16, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
   fill(buf, 8 * 8 * 8 * 4, 5);
   t->t3d = new_tex(GL_TEXTURE_3D);
   glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, 8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
   t->tcube = new_tex(GL_TEXTURE_CUBE_MAP);
   for (int f = 0; f < 6; f++) {
      memset(buf, 0x20 * (f + 1), 16 * 16 * 4);
      glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, GL_RGBA8, 16, 16, 0, GL_RGBA,
                   GL_UNSIGNED_BYTE, buf);
   }
   CHECK("2D array / 3D / cube uploads");

   /* A spread of formats. */
   static GLushort half[16 * 16 * 4];
   for (int i = 0; i < 16 * 16 * 4; i++)
      half[i] = 0x3800; /* 0.5 */
   t->thalf = new_tex(GL_TEXTURE_2D);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, 16, 16, 0, GL_RGBA, GL_HALF_FLOAT, half);
   fill(buf, 16 * 16 * 4, 6);
   t->t1010102 = new_tex(GL_TEXTURE_2D);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB10_A2, 16, 16, 0, GL_RGBA,
                GL_UNSIGNED_INT_2_10_10_10_REV, buf);
   t->tsrgb = new_tex(GL_TEXTURE_2D);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_SRGB8_ALPHA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
   t->tui = new_tex(GL_TEXTURE_2D);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8UI, 16, 16, 0, GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, buf);
   t->tr11 = new_tex(GL_TEXTURE_2D);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_R11F_G11F_B10F, 16, 16, 0, GL_RGB,
                GL_UNSIGNED_INT_10F_11F_11F_REV, buf);
   t->tdepth = new_tex(GL_TEXTURE_2D);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 16, 16, 0, GL_DEPTH_COMPONENT,
                GL_UNSIGNED_INT, buf);
   CHECK("RGBA16F / RGB10_A2 / SRGB8_A8 / RGBA8UI / R11G11B10F / DEPTH24 uploads");

   /* ETC2 RGB8, 16x16 = 16 blocks of the same "individual mode" block:
    * base color (8,4,2) -> 0x88,0x44,0x22, table 0, index 0 -> +2. */
   static const GLubyte etc2_block[8] = {0x88, 0x44, 0x22, 0x00, 0, 0, 0, 0};
   for (int i = 0; i < 16; i++)
      memcpy(buf + i * 8, etc2_block, 8);
   t->tetc2 = new_tex(GL_TEXTURE_2D);
   glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB8_ETC2, 16, 16, 0, 16 * 8, buf);
   CHECK("ETC2 RGB8 upload");

   /* ASTC 4x4 LDR void-extent blocks: constant RGBA (0x4000, 0x8000,
    * 0xc000, 0xffff) as UNORM16. */
   t->tastc = 0;
   if (astc) {
      static const GLubyte astc_block[16] = {0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                             0x00, 0x40, 0x00, 0x80, 0x00, 0xc0, 0xff, 0xff};
      for (int i = 0; i < 16; i++)
         memcpy(buf + i * 16, astc_block, 16);
      t->tastc = new_tex(GL_TEXTURE_2D);
      glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGBA_ASTC_4x4_KHR, 16, 16, 0,
                             16 * 16, buf);
      CHECK("ASTC 4x4 upload");
   }
}

/* ---- the frame ----------------------------------------------------------- */

struct gl {
   GLuint fbo, color0, color1, ds;
   GLuint fetch_fbo, fetch_tex;
   GLuint p_color, p_fetch, p_xfb, p_cs, p_cs_ind;
   GLuint vao, vao_xfb, vao_strip, vbo, strip_vbo, inst_vbo, ibo8, ibo16, ibo32, strip_ibo,
      indirect, gen_indirect, mdi, dispatch_ind, ssbo, counter, xfb_buf, img;
   GLuint ms_fbo, ms_tex, ms_ds, ms_rb_fbo, ms_rb, resolve_fbo, resolve_tex, msrtt_fbo, msrtt_tex;
   bool msrtt;
   PFNGLMULTIDRAWARRAYSINDIRECTEXTPROC multi_arrays;
   PFNGLMULTIDRAWELEMENTSINDIRECTEXTPROC multi_elements;
   struct textures tex;
};

/* Texture units of the samplers of fs_fetch (one per sampler type: two
 * sampler types on one unit is an error at draw time). */
static const char *fetch_samplers[] = {"t2d", "t2da", "t3d", "tcube", "t2du", "tms"};

static void
fetch_check(struct gl *g, const char *what, int kind, GLenum target, GLuint tex, int unit,
            unsigned r, unsigned gg, unsigned b, unsigned a)
{
   GLubyte px[4] = {0};
   glBindFramebuffer(GL_FRAMEBUFFER, g->fetch_fbo);
   glViewport(0, 0, 1, 1);
   glUseProgram(g->p_fetch);
   glUniform1i(glGetUniformLocation(g->p_fetch, "kind"), kind);
   glActiveTexture(GL_TEXTURE1 + unit);
   glBindTexture(target, tex);
   glDrawArrays(GL_TRIANGLES, 0, 3);
   glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
   CHECK(what);
   expect_rgba(what, px, r, gg, b, a);
   glActiveTexture(GL_TEXTURE0);
}

/* p_color with the quad scaled by "scale" and moved by (ax, ay) in NDC. */
static void
draw_color_at(struct gl *g, float scale, float ax, float ay, float r, float gg, float b, float a)
{
   glUseProgram(g->p_color);
   glUniform1f(glGetUniformLocation(g->p_color, "scale"), scale);
   glUniform2f(glGetUniformLocation(g->p_color, "at"), ax, ay);
   glUniform4f(glGetUniformLocation(g->p_color, "color"), r, gg, b, a);
}

static void
draw_color(struct gl *g, float scale, float r, float gg, float b, float a)
{
   draw_color_at(g, scale, 0.0f, 0.0f, r, gg, b, a);
}

/* Whole W x H color attachment of the bound read framebuffer. */
static void
read_rt(GLenum attachment, GLubyte *img)
{
   glReadBuffer(attachment);
   glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, img);
}

/* Small quads of the vertex buffer (half size 3 pixels), one per place the
 * multi-draw commands select by base vertex or first vertex: NDC centres of
 * pixels A (16,16), B (48,16), C (16,48), D (48,48), E (32,32). */
#define SMALL 0.09375f
static const GLfloat small_at[5][2] = {
   {-0.5f, -0.5f}, {0.5f, -0.5f}, {-0.5f, 0.5f}, {0.5f, 0.5f}, {0.0f, 0.0f},
};

static void
setup(struct gl *g, bool astc)
{
   /* Vertex buffer: quad 0 = the full [-1,1] square (vertices 0-3); quad 1
    * = the same square moved by (4,0) (vertices 4-7), drawn with
    * "at" = (-0.5,0) and scale 0.125 it lands where quad 0 lands with
    * "at" = 0, so a draw that ignores its base vertex or first vertex ends
    * up 16 pixels to the left of the place that is checked; quads 2-6 =
    * the small quads at A..E (vertices 8-27). */
   GLfloat quad[28 * 2];
   static const GLfloat corner[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
   for (int v = 0; v < 4; v++) {
      quad[v * 2] = corner[v][0];
      quad[v * 2 + 1] = corner[v][1];
      quad[8 + v * 2] = corner[v][0] + 4.0f;
      quad[8 + v * 2 + 1] = corner[v][1];
      for (int q = 0; q < 5; q++) {
         quad[16 + q * 8 + v * 2] = corner[v][0] * SMALL + small_at[q][0];
         quad[16 + q * 8 + v * 2 + 1] = corner[v][1] * SMALL + small_at[q][1];
      }
   }
   /* per-instance offsets; instance 0 (and every non-instanced draw) at the origin */
   static const GLfloat offsets[] = {0.0f, 0.0f, 0.5f, -0.5f, -0.5f, 0.5f, 0.5f, 0.5f};
   static const GLubyte idx8[] = {0, 1, 2, 0, 2, 3};
   /* the second half (indices 6-11) is quad 1 of a base vertex */
   static const GLushort idx16[] = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};
   static const GLuint idx32[] = {0, 1, 2, 0, 2, 3};
   /* lower-left triangle, restart, upper-right triangle */
   static const GLushort strip[] = {0, 1, 3, 0xffff, 1, 2, 3};
   /* DrawElementsIndirectCommand {count, instanceCount, firstIndex,
    * baseVertex, reserved}: 3 instances of quad 1; the same with count 0
    * and 4 instances; then DrawArraysIndirectCommand {count, instanceCount,
    * first, reserved}: 2 instances of quad 1. */
   static const GLuint indirect[] = {6, 3, 0, 4, 0, 0, 4, 0, 4, 0, 4, 2, 4, 0};
   /* Multi-draw: 3 DrawElementsIndirectCommands with a stride of 32 bytes
    * (the 3 words of padding would draw quad 0 over the whole target if
    * they were read as a command): quad 2 (A) by base vertex, a count-0
    * command on quad 3 (B), quad 4 (C) by first index 6 + base vertex 12,
    * whose indices without the first index select quad 3 (B); then 2
    * tightly packed DrawArraysIndirectCommands: quad 5 (D), quad 6 (E). */
   static const GLuint mdi[] = {
      6, 1, 0, 8,  0, 6, 1, 0,
      0, 1, 0, 12, 0, 6, 1, 0,
      6, 1, 6, 12, 0, 6, 1, 0,
      4, 1, 20, 0,
      4, 1, 24, 0,
   };
   static const GLuint dispatch[] = {2, 1, 1, 0, 1, 1};

   upload_textures(&g->tex, astc);

   /* Main target: two RGBA8 color textures + D24S8. */
   glGenFramebuffers(1, &g->fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, g->fbo);
   g->color0 = new_tex(GL_TEXTURE_2D);
   glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, W, H);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g->color0, 0);
   g->color1 = new_tex(GL_TEXTURE_2D);
   glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, W, H);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, g->color1, 0);
   glGenRenderbuffers(1, &g->ds);
   glBindRenderbuffer(GL_RENDERBUFFER, g->ds);
   glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, W, H);
   glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, g->ds);
   static const GLenum bufs[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
   glDrawBuffers(2, bufs);
   if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
      die("main framebuffer");

   /* 1x1 target for texelFetch checks. */
   glGenFramebuffers(1, &g->fetch_fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, g->fetch_fbo);
   g->fetch_tex = new_tex(GL_TEXTURE_2D);
   glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g->fetch_tex, 0);
   if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
      die("fetch framebuffer");

   /* MSAA: 4x texture + 4x depth renderbuffer, a 4x color renderbuffer,
    * and a single-sample resolve target. */
   glGenFramebuffers(1, &g->ms_fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, g->ms_fbo);
   glGenTextures(1, &g->ms_tex);
   glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, g->ms_tex);
   glTexStorage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_RGBA8, W, H, GL_TRUE);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE,
                          g->ms_tex, 0);
   glGenRenderbuffers(1, &g->ms_ds);
   glBindRenderbuffer(GL_RENDERBUFFER, g->ms_ds);
   glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_DEPTH24_STENCIL8, W, H);
   glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER,
                             g->ms_ds);
   if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
      die("MSAA texture framebuffer");
   glGenFramebuffers(1, &g->ms_rb_fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, g->ms_rb_fbo);
   glGenRenderbuffers(1, &g->ms_rb);
   glBindRenderbuffer(GL_RENDERBUFFER, g->ms_rb);
   glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA8, W, H);
   glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, g->ms_rb);
   if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
      die("MSAA renderbuffer framebuffer");
   glGenFramebuffers(1, &g->resolve_fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, g->resolve_fbo);
   g->resolve_tex = new_tex(GL_TEXTURE_2D);
   glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, W, H);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g->resolve_tex,
                          0);
   if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
      die("resolve framebuffer");

   if (has_ext("GL_EXT_multi_draw_indirect")) {
      g->multi_arrays = (void *)eglGetProcAddress("glMultiDrawArraysIndirectEXT");
      g->multi_elements = (void *)eglGetProcAddress("glMultiDrawElementsIndirectEXT");
   }

   g->msrtt = has_ext("GL_EXT_multisampled_render_to_texture");
   if (g->msrtt) {
      PFNGLFRAMEBUFFERTEXTURE2DMULTISAMPLEEXTPROC fbt2dms =
         (void *)eglGetProcAddress("glFramebufferTexture2DMultisampleEXT");
      glGenFramebuffers(1, &g->msrtt_fbo);
      glBindFramebuffer(GL_FRAMEBUFFER, g->msrtt_fbo);
      g->msrtt_tex = new_tex(GL_TEXTURE_2D);
      glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, W, H);
      fbt2dms(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g->msrtt_tex, 0, 4);
      if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
         die("EXT_multisampled_render_to_texture framebuffer");
   }
   CHECK("framebuffers");

   g->p_color = program(vs_color, fs_color);
   g->p_fetch = program(vs_fullscreen, fs_fetch);
   glUseProgram(g->p_fetch);
   for (int i = 0; i < 6; i++)
      glUniform1i(glGetUniformLocation(g->p_fetch, fetch_samplers[i]), 1 + i);
   {
      GLuint p = glCreateProgram();
      static const char *varying = "moved";
      glAttachShader(p, shader(GL_VERTEX_SHADER, vs_xfb));
      glAttachShader(p, shader(GL_FRAGMENT_SHADER, fs_white));
      glTransformFeedbackVaryings(p, 1, &varying, GL_INTERLEAVED_ATTRIBS);
      g->p_xfb = link(p);
   }
   g->p_cs = compute_program(cs_main);
   g->p_cs_ind = compute_program(cs_indirect);
   CHECK("programs");

   /* Geometry. */
   glGenVertexArrays(1, &g->vao);
   glBindVertexArray(g->vao);
   glGenBuffers(1, &g->vbo);
   glBindBuffer(GL_ARRAY_BUFFER, g->vbo);
   glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
   glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (void *)0);
   glEnableVertexAttribArray(0);
   glGenBuffers(1, &g->inst_vbo);
   glBindBuffer(GL_ARRAY_BUFFER, g->inst_vbo);
   glBufferData(GL_ARRAY_BUFFER, sizeof(offsets), offsets, GL_STATIC_DRAW);
   glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, (void *)0);
   glEnableVertexAttribArray(1);
   glVertexAttribDivisor(1, 1);

   GLuint *ibos[] = {&g->ibo8, &g->ibo16, &g->ibo32, &g->strip_ibo};
   const void *idata[] = {idx8, idx16, idx32, strip};
   size_t isize[] = {sizeof(idx8), sizeof(idx16), sizeof(idx32), sizeof(strip)};
   for (int i = 0; i < 4; i++) {
      glGenBuffers(1, ibos[i]);
      glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, *ibos[i]);
      glBufferData(GL_ELEMENT_ARRAY_BUFFER, isize[i], idata[i], GL_STATIC_DRAW);
   }

   glGenBuffers(1, &g->indirect);
   glBindBuffer(GL_DRAW_INDIRECT_BUFFER, g->indirect);
   glBufferData(GL_DRAW_INDIRECT_BUFFER, sizeof(indirect), indirect, GL_STATIC_DRAW);
   glGenBuffers(1, &g->mdi);
   glBindBuffer(GL_DRAW_INDIRECT_BUFFER, g->mdi);
   glBufferData(GL_DRAW_INDIRECT_BUFFER, sizeof(mdi), mdi, GL_STATIC_DRAW);
   glGenBuffers(1, &g->gen_indirect);
   glBindBuffer(GL_DRAW_INDIRECT_BUFFER, g->gen_indirect);
   glBufferData(GL_DRAW_INDIRECT_BUFFER, 5 * sizeof(GLuint), NULL, GL_DYNAMIC_DRAW);
   glGenBuffers(1, &g->dispatch_ind);
   glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, g->dispatch_ind);
   glBufferData(GL_DISPATCH_INDIRECT_BUFFER, sizeof(dispatch), dispatch, GL_STATIC_DRAW);

   /* Primitive restart: 65536 vertices, quad 0 in 0-3 and vertex 0xffff
    * at (5,5), so that a strip that does not restart draws triangles
    * through (5,5) (outside the +-1 box the strip fills) instead of
    * reading past the end of the buffer. */
   {
      static GLfloat big[65536 * 2];
      memcpy(big, quad, 8 * sizeof(GLfloat));
      big[0xffff * 2] = 5.0f;
      big[0xffff * 2 + 1] = 5.0f;
      glGenVertexArrays(1, &g->vao_strip);
      glBindVertexArray(g->vao_strip);
      glGenBuffers(1, &g->strip_vbo);
      glBindBuffer(GL_ARRAY_BUFFER, g->strip_vbo);
      glBufferData(GL_ARRAY_BUFFER, sizeof(big), big, GL_STATIC_DRAW);
      glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (void *)0);
      glEnableVertexAttribArray(0);
      glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g->strip_ibo);
   }

   glGenVertexArrays(1, &g->vao_xfb);
   glBindVertexArray(g->vao_xfb);
   glBindBuffer(GL_ARRAY_BUFFER, g->vbo);
   glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (void *)0);
   glEnableVertexAttribArray(0);
   glGenBuffers(1, &g->xfb_buf);
   glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, g->xfb_buf);
   glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, 4 * 2 * sizeof(GLfloat), NULL, GL_DYNAMIC_COPY);
   glBindVertexArray(0);

   /* Compute resources. */
   glGenBuffers(1, &g->ssbo);
   glBindBuffer(GL_SHADER_STORAGE_BUFFER, g->ssbo);
   glBufferData(GL_SHADER_STORAGE_BUFFER, 2 * 64 * sizeof(GLuint), NULL, GL_DYNAMIC_COPY);
   glGenBuffers(1, &g->counter);
   glBindBuffer(GL_ATOMIC_COUNTER_BUFFER, g->counter);
   glBufferData(GL_ATOMIC_COUNTER_BUFFER, sizeof(GLuint), NULL, GL_DYNAMIC_COPY);
   g->img = new_tex(GL_TEXTURE_2D);
   glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 8, 8);
   CHECK("buffers");
}

static void
frame(struct gl *g, int f)
{
   GLubyte px[4] = {0};
   checks = checks_ok = 0;

   /* ---- compute ---- */
   static const GLuint zero = 0;
   glBindBuffer(GL_ATOMIC_COUNTER_BUFFER, g->counter);
   glBufferSubData(GL_ATOMIC_COUNTER_BUFFER, 0, sizeof(zero), &zero);
   glUseProgram(g->p_cs);
   glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, g->ssbo);
   glBindBufferBase(GL_ATOMIC_COUNTER_BUFFER, 0, g->counter);
   glBindImageTexture(0, g->img, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
   glDispatchCompute(1, 1, 1);
   glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, g->dispatch_ind);
   glDispatchComputeIndirect(0);                  /* 2x1x1 groups */
   glDispatchComputeIndirect(3 * sizeof(GLuint)); /* 0 groups */
   glDispatchCompute(0, 1, 1);
   CHECK("DispatchCompute / DispatchComputeIndirect");
   glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT | GL_ATOMIC_COUNTER_BARRIER_BIT |
                   GL_TEXTURE_FETCH_BARRIER_BIT | GL_FRAMEBUFFER_BARRIER_BIT);
   glBindBuffer(GL_SHADER_STORAGE_BUFFER, g->ssbo);
   const GLuint *v = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, 2 * 64 * sizeof(GLuint),
                                      GL_MAP_READ_BIT);
   if (v) {
      expect_u32("compute ssbo[5]", v[5], 5 * 3 + 1);
      expect_u32("compute ssbo[64+7] (indirect)", v[64 + 7], 7 * 3 + 1 + 1000);
      glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
   } else {
      fprintf(stderr, "gles-smoke: MapBufferRange of the SSBO failed\n");
      gl_errors++;
   }
   glBindBuffer(GL_ATOMIC_COUNTER_BUFFER, g->counter);
   const GLuint *cnt =
      glMapBufferRange(GL_ATOMIC_COUNTER_BUFFER, 0, sizeof(GLuint), GL_MAP_READ_BIT);
   if (cnt) {
      expect_u32("atomic counter", *cnt, 3 * 64);
      glUnmapBuffer(GL_ATOMIC_COUNTER_BUFFER);
   }
   CHECK("compute readback");

   /* The command of an indirect draw, written by a compute shader. */
   glUseProgram(g->p_cs_ind);
   glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, g->gen_indirect);
   glDispatchCompute(1, 1, 1);
   glMemoryBarrier(GL_COMMAND_BARRIER_BIT);
   CHECK("compute-written indirect command");

   /* ---- transform feedback, nothing rasterized ---- */
   glBindFramebuffer(GL_FRAMEBUFFER, g->fbo);
   glViewport(0, 0, W, H);
   glUseProgram(g->p_xfb);
   glBindVertexArray(g->vao_xfb);
   glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, g->xfb_buf);
   glEnable(GL_RASTERIZER_DISCARD);
   glBeginTransformFeedback(GL_POINTS);
   glDrawArrays(GL_POINTS, 0, 4);
   glEndTransformFeedback();
   glDisable(GL_RASTERIZER_DISCARD);
   CHECK("transform feedback");
   {
      /* vs_xfb: pos * 0.5 + 0.25 of the four corners of quad 0 */
      static const GLfloat want[8] = {-0.25f, -0.25f, 0.75f, -0.25f, 0.75f, 0.75f, -0.25f, 0.75f};
      glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, g->xfb_buf);
      const GLfloat *xf =
         glMapBufferRange(GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof(want), GL_MAP_READ_BIT);
      if (xf) {
         expect_floats("transform feedback buffer", xf, want, 8);
         glUnmapBuffer(GL_TRANSFORM_FEEDBACK_BUFFER);
      } else {
         fprintf(stderr, "gles-smoke: MapBufferRange of the transform feedback buffer failed\n");
         gl_errors++;
      }
      CHECK("transform feedback readback");
   }

   /* ---- draws into the main target ----
    *
    * 64x64, pixel (x,y) from the bottom left. Instance offsets put instance
    * 0 at (32,32), 1 at (48,16), 2 at (16,48), 3 at (48,48). Every check
    * below reads a pixel that only the draw it names writes last:
    *   (52,57)  direct draw, red (rt1: blue, the bgra swizzle)
    *   (4,57) (12,57) (20,57)  DrawElements u8 / u16 / u32, green, each
    *            in its own 8x8 scissor box at the top left
    *   (6,10) (10,14)  the two triangles of the primitive-restart strip,
    *            blue, in a box of +-4 pixels at (8,12); (16,20) stays red
    *            unless the strip does not restart
    *   (48,48)  DrawElementsInstanced instance 3 (+-8 pixels, yellow at
    *            alpha 0.5 over red); the count-0 indirect command would
    *            draw its 4th instance here in green
    *   (22,48)  DrawElementsInstanced + DrawArraysInstanced instance 2,
    *            both blended: the ring that the +-4 pixel indirect quad at
    *            (16,48) leaves of the +-8 pixel instanced quads
    *   (16,48)  DrawElementsIndirect instance 2, magenta
    *   (48,16)  DrawArraysIndirect instance 1, cyan
    *   (32,32)  the compute-written DrawElementsIndirect, yellow
    * The points and lines run along the border (rows 3 and 60, column 60,
    * the corners). A draw that ignores its base vertex or first vertex
    * lands 16 pixels to the left of its check. */
   glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
   glClearStencil(0);
   glClearDepthf(1.0f);
   glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
   glBindVertexArray(g->vao);

   /* direct, full screen, red, depth test + stencil write */
   glEnable(GL_DEPTH_TEST);
   glEnable(GL_STENCIL_TEST);
   glStencilFunc(GL_ALWAYS, 1, 0xff);
   glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
   draw_color(g, 1.0f, 1, 0, 0, 1);
   glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
   glDisable(GL_STENCIL_TEST);
   glDisable(GL_DEPTH_TEST);
   CHECK("DrawArrays");

   /* indexed u8/u16/u32, green, one scissor box each */
   glEnable(GL_SCISSOR_TEST);
   draw_color(g, 1.0f, 0, 1, 0, 1);
   glScissor(0, 56, 8, 8);
   glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g->ibo8);
   glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_BYTE, 0);
   glScissor(8, 56, 8, 8);
   glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g->ibo16);
   glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, 0);
   glScissor(16, 56, 8, 8);
   glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g->ibo32);
   glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_INT, 0);
   glDisable(GL_SCISSOR_TEST);
   CHECK("DrawElements u8/u16/u32");

   /* primitive restart strip: two separate triangles (the instance offset
    * of vao_strip is the default attribute value, 0) */
   glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
   glBindVertexArray(g->vao_strip);
   draw_color_at(g, 0.125f, -0.75f, -0.625f, 0, 0, 1, 1);
   glDrawElements(GL_TRIANGLE_STRIP, 7, GL_UNSIGNED_SHORT, 0);
   glBindVertexArray(g->vao);
   glDisable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
   CHECK("primitive restart");

   /* instanced, blended */
   glEnable(GL_BLEND);
   glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
   draw_color(g, 0.25f, 1, 1, 0, 0.5f);
   glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g->ibo16);
   glDrawElementsInstanced(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, 0, 4);
   glDrawArraysInstanced(GL_TRIANGLE_FAN, 0, 4, 3);
   glDisable(GL_BLEND);
   CHECK("instanced draws");

   /* indirect, quad 1 moved back by "at": elements (3 instances, base
    * vertex 4), elements with count 0 (4 instances), arrays (2 instances,
    * first 4) */
   glBindBuffer(GL_DRAW_INDIRECT_BUFFER, g->indirect);
   draw_color_at(g, 0.125f, -0.5f, 0.0f, 1, 0, 1, 1);
   glDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_SHORT, (void *)0);
   draw_color_at(g, 0.125f, -0.5f, 0.0f, 0, 1, 0, 1);
   glDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_SHORT, (void *)(5 * sizeof(GLuint)));
   draw_color_at(g, 0.125f, -0.5f, 0.0f, 0, 1, 1, 1);
   glDrawArraysIndirect(GL_TRIANGLE_FAN, (void *)(10 * sizeof(GLuint)));
   /* indirect, command from the compute shader above (quad 0, 1 instance) */
   draw_color(g, 0.125f, 1, 1, 0, 1);
   glBindBuffer(GL_DRAW_INDIRECT_BUFFER, g->gen_indirect);
   glDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_SHORT, (void *)0);
   CHECK("indirect draws");

   /* points and lines along the border, occlusion query around them */
   GLuint q;
   glGenQueries(1, &q);
   glBeginQuery(GL_ANY_SAMPLES_PASSED, q);
   draw_color(g, 0.9f, 1, 1, 1, 1);
   glDrawArrays(GL_POINTS, 0, 4);
   glLineWidth(1.0f);
   glDrawArrays(GL_LINES, 0, 4);
   glDrawArrays(GL_LINE_STRIP, 0, 4);
   glEndQuery(GL_ANY_SAMPLES_PASSED);
   GLuint any = 0;
   glGetQueryObjectuiv(q, GL_QUERY_RESULT, &any);
   glDeleteQueries(1, &q);
   expect_u32("occlusion query", any, 1);
   CHECK("points/lines/occlusion query");

   static GLubyte img[W * H * 4];
   glBindFramebuffer(GL_READ_FRAMEBUFFER, g->fbo);
   read_rt(GL_COLOR_ATTACHMENT1, img);
   expect_px("direct draw, rt1", img, 52, 57, 0, 0, 255, 255);
   read_rt(GL_COLOR_ATTACHMENT0, img);
   CHECK("ReadPixels");
   expect_px("direct draw", img, 52, 57, 255, 0, 0, 255);
   expect_px("DrawElements u8", img, 4, 57, 0, 255, 0, 255);
   expect_px("DrawElements u16", img, 12, 57, 0, 255, 0, 255);
   expect_px("DrawElements u32", img, 20, 57, 0, 255, 0, 255);
   expect_px("restart strip, 1st", img, 6, 10, 0, 0, 255, 255);
   expect_px("restart strip, 2nd", img, 10, 14, 0, 0, 255, 255);
   expect_px("restart strip, restart", img, 16, 20, 255, 0, 0, 255);
   /* red, then yellow at alpha 0.5 once (1, .5, 0, .75) or twice
    * (1, .75, 0, .625) */
   expect_px("instanced elements", img, 48, 48, 255, 128, 0, 191);
   expect_px("instanced arrays", img, 22, 48, 255, 191, 0, 159);
   expect_px("elements indirect", img, 16, 48, 255, 0, 255, 255);
   expect_px("arrays indirect", img, 48, 16, 0, 255, 255, 255);
   expect_px("compute-written ind.", img, 32, 32, 255, 255, 0, 255);

   /* ReadPixels into a PBO, CopyTexSubImage2D, scaled linear blit */
   GLuint pbo;
   glGenBuffers(1, &pbo);
   glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo);
   glBufferData(GL_PIXEL_PACK_BUFFER, W * H * 4, NULL, GL_STREAM_READ);
   glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, 0);
   const GLubyte *pp = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, W * H * 4, GL_MAP_READ_BIT);
   if (pp) {
      expect_px("ReadPixels into PBO", pp, 4, 57, 0, 255, 0, 255);
      expect_px("ReadPixels into PBO", pp, 52, 57, 255, 0, 0, 255);
      glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
   } else {
      fprintf(stderr, "gles-smoke: MapBufferRange of the pixel pack buffer failed\n");
      gl_errors++;
   }
   glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
   glDeleteBuffers(1, &pbo);
   /* the bottom-left 16x16 (the restart strip) into level 1 of tstore,
    * checked by texelFetch below */
   glBindTexture(GL_TEXTURE_2D, g->tex.tstore);
   glCopyTexSubImage2D(GL_TEXTURE_2D, 1, 0, 0, 0, 0, 16, 16);
   /* halving linear blit: resolve pixel (26,28) comes from the red
    * (52..53, 56..57) */
   glBindFramebuffer(GL_READ_FRAMEBUFFER, g->fbo);
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g->resolve_fbo);
   glBlitFramebuffer(0, 0, W, H, 0, 0, W / 2, H / 2, GL_COLOR_BUFFER_BIT, GL_LINEAR);
   glBindFramebuffer(GL_READ_FRAMEBUFFER, g->resolve_fbo);
   read_rt(GL_COLOR_ATTACHMENT0, img);
   expect_px("scaled linear blit", img, 26, 28, 255, 0, 0, 255);
   CHECK("PBO readback / CopyTexSubImage2D / blit");

   /* ---- multi-draw indirect, on a cleared target ----
    * MultiDrawElementsIndirect: A (16,16) by base vertex, nothing at B
    * (48,16) (count 0; also where the third command lands if its first
    * index is ignored), C (16,48) by first index; MultiDrawArraysIndirect:
    * D (48,48), E (32,32). */
   if (g->multi_elements && g->multi_arrays) {
      glBindFramebuffer(GL_FRAMEBUFFER, g->fbo);
      glClear(GL_COLOR_BUFFER_BIT);
      glBindVertexArray(g->vao);
      glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g->ibo16);
      glBindBuffer(GL_DRAW_INDIRECT_BUFFER, g->mdi);
      draw_color(g, 1.0f, 0, 1, 0, 1);
      g->multi_elements(GL_TRIANGLES, GL_UNSIGNED_SHORT, (void *)0, 3, 32);
      draw_color(g, 1.0f, 1, 0, 1, 1);
      g->multi_arrays(GL_TRIANGLE_FAN, (void *)(24 * sizeof(GLuint)), 2, 0);
      CHECK("MultiDrawElementsIndirectEXT / MultiDrawArraysIndirectEXT");
      glBindFramebuffer(GL_READ_FRAMEBUFFER, g->fbo);
      read_rt(GL_COLOR_ATTACHMENT0, img);
      expect_px("multi-draw elements 1st", img, 16, 16, 0, 255, 0, 255);
      expect_px("multi-draw count 0", img, 48, 16, 64, 128, 191, 255);
      expect_px("multi-draw elements 3rd", img, 16, 48, 0, 255, 0, 255);
      expect_px("multi-draw arrays 1st", img, 48, 48, 255, 0, 255, 255);
      expect_px("multi-draw arrays 2nd", img, 32, 32, 255, 0, 255, 255);
      CHECK("multi-draw readback");
   }

   /* ---- MSAA ---- */
   glBindFramebuffer(GL_FRAMEBUFFER, g->ms_fbo);
   glViewport(0, 0, W, H);
   glClearColor(0, 0, 0, 1);
   glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
   glEnable(GL_DEPTH_TEST);
   glBindVertexArray(g->vao);
   draw_color(g, 1.0f, 0, 1, 1, 1);
   glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
   glDisable(GL_DEPTH_TEST);
   glBindFramebuffer(GL_READ_FRAMEBUFFER, g->ms_fbo);
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g->resolve_fbo);
   glBlitFramebuffer(0, 0, W, H, 0, 0, W, H, GL_COLOR_BUFFER_BIT, GL_NEAREST);
   glBindFramebuffer(GL_READ_FRAMEBUFFER, g->resolve_fbo);
   glReadPixels(W / 2, H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
   expect_rgba("4x texture resolve", px, 0, 255, 255, 255);
   CHECK("MSAA texture + resolve");

   glBindFramebuffer(GL_FRAMEBUFFER, g->ms_rb_fbo);
   glClearColor(1, 1, 0, 1);
   glClear(GL_COLOR_BUFFER_BIT);
   glBindFramebuffer(GL_READ_FRAMEBUFFER, g->ms_rb_fbo);
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g->resolve_fbo);
   glBlitFramebuffer(0, 0, W, H, 0, 0, W, H, GL_COLOR_BUFFER_BIT, GL_NEAREST);
   glBindFramebuffer(GL_READ_FRAMEBUFFER, g->resolve_fbo);
   glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
   expect_rgba("4x renderbuffer resolve", px, 255, 255, 0, 255);
   CHECK("MSAA renderbuffer + resolve");

   if (g->msrtt) {
      glBindFramebuffer(GL_FRAMEBUFFER, g->msrtt_fbo);
      glClearColor(0, 0, 0, 1);
      glClear(GL_COLOR_BUFFER_BIT);
      draw_color(g, 1.0f, 1, 0, 1, 1);
      glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
      glReadPixels(W / 2, H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
      expect_rgba("multisampled_render_to_texture", px, 255, 0, 255, 255);
      CHECK("EXT_multisampled_render_to_texture");
   }

   /* ---- sampling: texelFetch of uploaded data ---- */
   glBindVertexArray(g->vao);
   /* RGBA8 2D level 0 texel (3,2): fill() pattern, seed 1 */
   {
      unsigned o = (2 * 64 + 3) * 4;
      fetch_check(g, "RGBA8 2D upload", 0, GL_TEXTURE_2D, g->tex.t2d, 0,
                  (o * 37 + 11) & 0xff, ((o + 1) * 37 + 11) & 0xff, ((o + 2) * 37 + 11) & 0xff,
                  ((o + 3) * 37 + 11) & 0xff);
   }
   {
      unsigned o = (1 * 8 + 1) * 4; /* level 2 of TexStorage is 8x8, seed 12 */
      fetch_check(g, "TexStorage level 2", 1, GL_TEXTURE_2D, g->tex.tstore, 0,
                  (o * 37 + 132) & 0xff, ((o + 1) * 37 + 132) & 0xff,
                  ((o + 2) * 37 + 132) & 0xff, ((o + 3) * 37 + 132) & 0xff);
   }
   {
      unsigned o = ((3 * 16 + 6) * 16 + 5) * 4; /* seed 4 */
      fetch_check(g, "2D array layer 3", 2, GL_TEXTURE_2D_ARRAY, g->tex.t2da, 1,
                  (o * 37 + 44) & 0xff, ((o + 1) * 37 + 44) & 0xff, ((o + 2) * 37 + 44) & 0xff,
                  ((o + 3) * 37 + 44) & 0xff);
   }
   {
      unsigned o = ((3 * 8 + 2) * 8 + 1) * 4; /* seed 5 */
      fetch_check(g, "3D texel (1,2,3)", 3, GL_TEXTURE_3D, g->tex.t3d, 2,
                  (o * 37 + 55) & 0xff, ((o + 1) * 37 + 55) & 0xff, ((o + 2) * 37 + 55) & 0xff,
                  ((o + 3) * 37 + 55) & 0xff);
   }
   fetch_check(g, "cube +X", 4, GL_TEXTURE_CUBE_MAP, g->tex.tcube, 3, 0x20, 0x20, 0x20,
               0x20);
   {
      unsigned o = (1 * 16 + 2) * 4; /* seed 6 */
      fetch_check(g, "RGBA8UI", 5, GL_TEXTURE_2D, g->tex.tui, 4, (o * 37 + 66) & 0xff,
                  ((o + 1) * 37 + 66) & 0xff, ((o + 2) * 37 + 66) & 0xff,
                  ((o + 3) * 37 + 66) & 0xff);
   }
   fetch_check(g, "RGBA16F", 7, GL_TEXTURE_2D, g->tex.thalf, 0, 128, 128, 128, 128);
   fetch_check(g, "ETC2 RGB8", 7, GL_TEXTURE_2D, g->tex.tetc2, 0, 0x8a, 0x46, 0x24, 0xff);
   if (g->tex.tastc)
      fetch_check(g, "ASTC 4x4 void extent", 7, GL_TEXTURE_2D, g->tex.tastc, 0, 0x40, 0x80,
                  0xc0, 0xff);
   fetch_check(g, "MSAA sample 2", 6, GL_TEXTURE_2D_MULTISAMPLE, g->ms_tex, 5, 0, 255, 255,
               255);
   /* level 1 texel (6,10) = main target pixel (6,10): the restart strip */
   fetch_check(g, "CopyTexSubImage2D", 8, GL_TEXTURE_2D, g->tex.tstore, 0, 0, 0, 255, 255);
   /* every texel of the image was stored by cs_main */
   fetch_check(g, "compute image store", 7, GL_TEXTURE_2D, g->img, 0, 64, 128, 191, 255);
   /* formats that are only sampled, not checked */
   GLuint others[] = {g->tex.t1010102, g->tex.tsrgb, g->tex.tr11, g->tex.tdepth, g->tex.trgb,
                      g->tex.tpbo};
   bool was_verbose = verbose_checks;
   verbose_checks = false;
   for (unsigned i = 0; i < sizeof(others) / sizeof(others[0]); i++) {
      int c = checks, ok = checks_ok;
      fetch_check(g, "sampled format", 7, GL_TEXTURE_2D, others[i], 0, 0, 0, 0, 0);
      checks = c;
      checks_ok = ok;
   }
   verbose_checks = was_verbose;
   CHECK("texelFetch draws");

   /* a fence, as a compositor would use one */
   GLsync s = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
   GLenum w = glClientWaitSync(s, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
   glDeleteSync(s);
   if (w != GL_ALREADY_SIGNALED && w != GL_CONDITION_SATISFIED) {
      fprintf(stderr, "gles-smoke: ClientWaitSync returned 0x%x\n", w);
      gl_errors++;
   }
   CHECK("fence");
}

static void
print_info(void)
{
   printf("GL_VENDOR: %s\nGL_RENDERER: %s\nGL_VERSION: %s\nGL_SHADING_LANGUAGE_VERSION: %s\n",
          glGetString(GL_VENDOR), glGetString(GL_RENDERER), glGetString(GL_VERSION),
          glGetString(GL_SHADING_LANGUAGE_VERSION));
   FILE *m = fopen("/proc/self/maps", "r");
   char line[1024];
   while (m && fgets(line, sizeof(line), m)) {
      char *p = strchr(line, '/');
      if (p && strstr(p, "libgallium") && strstr(line, "r-xp")) {
         printf("driver: %s", p);
         break;
      }
   }
   if (m)
      fclose(m);

   /* Limits the parity work looks at, then every extension, one per line
    * (run-shim-gl.sh diffs them against the baseline). A limit of an
    * extension that is not exposed prints -1. */
   static const struct {
      GLenum e;
      const char *name;
   } lim[] = {
      {GL_MAJOR_VERSION, "MAJOR_VERSION"},
      {GL_MINOR_VERSION, "MINOR_VERSION"},
      {GL_MAX_TEXTURE_SIZE, "MAX_TEXTURE_SIZE"},
      {GL_MAX_3D_TEXTURE_SIZE, "MAX_3D_TEXTURE_SIZE"},
      {GL_MAX_ARRAY_TEXTURE_LAYERS, "MAX_ARRAY_TEXTURE_LAYERS"},
      {GL_MAX_SAMPLES, "MAX_SAMPLES"},
      {GL_MAX_COLOR_ATTACHMENTS, "MAX_COLOR_ATTACHMENTS"},
      {GL_MAX_COMPUTE_SHARED_MEMORY_SIZE, "MAX_COMPUTE_SHARED_MEMORY_SIZE"},
      {GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS, "MAX_COMPUTE_WORK_GROUP_INVOCATIONS"},
      {GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS, "MAX_SHADER_STORAGE_BUFFER_BINDINGS"},
      {GL_MAX_SHADER_STORAGE_BLOCK_SIZE, "MAX_SHADER_STORAGE_BLOCK_SIZE"},
      {GL_MAX_UNIFORM_BLOCK_SIZE, "MAX_UNIFORM_BLOCK_SIZE"},
      {GL_MAX_IMAGE_UNITS, "MAX_IMAGE_UNITS"},
      {GL_NUM_COMPRESSED_TEXTURE_FORMATS, "NUM_COMPRESSED_TEXTURE_FORMATS"},
      {GL_NUM_PROGRAM_BINARY_FORMATS, "NUM_PROGRAM_BINARY_FORMATS"},
      {GL_MAX_VERTEX_ATTRIBS, "MAX_VERTEX_ATTRIBS"},
      {GL_MAX_VERTEX_ATTRIB_BINDINGS, "MAX_VERTEX_ATTRIB_BINDINGS"},
      {GL_MAX_TEXTURE_IMAGE_UNITS, "MAX_TEXTURE_IMAGE_UNITS"},
      {GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, "MAX_COMBINED_TEXTURE_IMAGE_UNITS"},
      {GL_MAX_UNIFORM_BUFFER_BINDINGS, "MAX_UNIFORM_BUFFER_BINDINGS"},
      {GL_MAX_VERTEX_UNIFORM_VECTORS, "MAX_VERTEX_UNIFORM_VECTORS"},
      {GL_MAX_FRAGMENT_UNIFORM_VECTORS, "MAX_FRAGMENT_UNIFORM_VECTORS"},
      {GL_MAX_DRAW_BUFFERS, "MAX_DRAW_BUFFERS"},
      {GL_MAX_COLOR_TEXTURE_SAMPLES, "MAX_COLOR_TEXTURE_SAMPLES"},
      {GL_MAX_DEPTH_TEXTURE_SAMPLES, "MAX_DEPTH_TEXTURE_SAMPLES"},
      {GL_MAX_INTEGER_SAMPLES, "MAX_INTEGER_SAMPLES"},
      {GL_MAX_FRAMEBUFFER_WIDTH, "MAX_FRAMEBUFFER_WIDTH"},
      {GL_MAX_FRAMEBUFFER_SAMPLES, "MAX_FRAMEBUFFER_SAMPLES"},
      {GL_MAX_ATOMIC_COUNTER_BUFFER_BINDINGS, "MAX_ATOMIC_COUNTER_BUFFER_BINDINGS"},
      {GL_MAX_VERTEX_SHADER_STORAGE_BLOCKS, "MAX_VERTEX_SHADER_STORAGE_BLOCKS"},
      {GL_MAX_VERTEX_IMAGE_UNIFORMS, "MAX_VERTEX_IMAGE_UNIFORMS"},
      {GL_MAX_VERTEX_ATOMIC_COUNTERS, "MAX_VERTEX_ATOMIC_COUNTERS"},
      {GL_MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS,
       "MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS"},
      {GL_MAX_TEXTURE_BUFFER_SIZE_EXT, "MAX_TEXTURE_BUFFER_SIZE"},
      {GL_MAX_GEOMETRY_OUTPUT_VERTICES_EXT, "MAX_GEOMETRY_OUTPUT_VERTICES"},
      {GL_MAX_FRAMEBUFFER_LAYERS_EXT, "MAX_FRAMEBUFFER_LAYERS"},
      {GL_MAX_TESS_GEN_LEVEL_EXT, "MAX_TESS_GEN_LEVEL"},
      {GL_MAX_VIEWPORTS_OES, "MAX_VIEWPORTS"},
   };
   for (unsigned i = 0; i < sizeof(lim) / sizeof(lim[0]); i++) {
      GLint v = -1;
      glGetIntegerv(lim[i].e, &v);
      printf("limit %s: %d\n", lim[i].name, v);
   }
   for (int i = 0; i < 3; i++) {
      GLint c = -1, sz = -1;
      glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, i, &c);
      glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_SIZE, i, &sz);
      printf("limit MAX_COMPUTE_WORK_GROUP_COUNT[%d]: %d\n", i, c);
      printf("limit MAX_COMPUTE_WORK_GROUP_SIZE[%d]: %d\n", i, sz);
   }
   GLfloat aniso = -1.0f;
   glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &aniso);
   printf("limit MAX_TEXTURE_MAX_ANISOTROPY: %g\n", aniso);
   GLint64 max_index = -1;
   glGetInteger64v(GL_MAX_ELEMENT_INDEX, &max_index);
   printf("limit MAX_ELEMENT_INDEX: %lld\n", (long long)max_index);
   while (glGetError() != GL_NO_ERROR)
      ;

   GLint n = 0;
   glGetIntegerv(GL_NUM_EXTENSIONS, &n);
   printf("GL_EXTENSIONS: %d\n", n);
   for (GLint i = 0; i < n; i++)
      printf("gl-ext %s\n", glGetStringi(GL_EXTENSIONS, i));
}

static void
print_egl_exts(EGLDisplay dpy)
{
   const char *lists[2] = {eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS),
                           eglQueryString(dpy, EGL_EXTENSIONS)};
   const char *kind[2] = {"egl-client-ext", "egl-ext"};
   for (int l = 0; l < 2; l++) {
      const char *s = lists[l];
      while (s && *s) {
         while (*s == ' ')
            s++;
         const char *e = strchr(s, ' ');
         int len = e ? (int)(e - s) : (int)strlen(s);
         if (len)
            printf("%s %.*s\n", kind[l], len, s);
         s += len;
      }
   }
}

int
main(int argc, char **argv)
{
   bool info = false, strict = false;
   int frames = 2;
   for (int i = 1; i < argc; i++) {
      if (!strcmp(argv[i], "--info"))
         info = true;
      else if (!strcmp(argv[i], "--strict"))
         strict = true;
      else if (!strcmp(argv[i], "--frames") && i + 1 < argc)
         frames = atoi(argv[++i]);
      else {
         fprintf(stderr, "usage: gles-smoke [--info] [--strict] [--frames N]\n");
         return 2;
      }
   }

   EGLDisplay dpy = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY,
                                          NULL);
   EGLint major, minor;
   if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &major, &minor))
      die("eglInitialize");
   if (!eglBindAPI(EGL_OPENGL_ES_API))
      die("eglBindAPI");
   static const EGLint ctx_attr[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 1,
                                     EGL_NONE};
   EGLContext ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ctx_attr);
   if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx))
      die("GLES 3.1 context");

   if (info) {
      printf("EGL %d.%d (%s)\n", major, minor, eglQueryString(dpy, EGL_VENDOR));
      print_info();
      print_egl_exts(dpy);
      eglTerminate(dpy);
      return 0;
   }
   printf("gles-smoke: %s, %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));

   struct gl g = {0};
   bool astc = has_ext("GL_KHR_texture_compression_astc_ldr");
   setup(&g, astc);
   for (int f = 0; f < frames; f++) {
      verbose_checks = f == frames - 1;
      if (verbose_checks)
         printf("frame %d readback checks:\n", f);
      frame(&g, f);
   }
   glFinish();
   CHECK("glFinish");

   eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
   eglDestroyContext(dpy, ctx);
   eglTerminate(dpy);

   printf("gles-smoke: %d GL error(s), readback checks of the last frame %d/%d match%s, ASTC %s, "
          "EXT_multisampled_render_to_texture %s, EXT_multi_draw_indirect %s\n",
          gl_errors, checks_ok, checks, strict ? "" : " (not counted without --strict)",
          astc ? "yes" : "no", g.msrtt ? "yes" : "no", g.multi_elements ? "yes" : "no");
   bool ok = gl_errors == 0 && (!strict || checks_ok == checks);
   printf("gles-smoke: %s\n", ok ? "OK" : "FAILED");
   return ok ? 0 : 1;
}
