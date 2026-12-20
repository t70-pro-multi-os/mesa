/* Desktop GL 2.1 compatibility scene for Zink on PanVK: the fixed-function
 * and legacy paths GLES never takes, which Zink turns into Vulkan state,
 * lowered shaders or converted primitives (quads, polygons, line loops,
 * polygon modes, user clip planes, stipples, smooth primitives, two-sided
 * colours, alpha test, logic op, DrawPixels/Bitmap/CopyPixels, texgen, legacy
 * formats and wrap modes, shadow compare, rectangle/1D/3D/cube/array
 * textures, BC1, occlusion query with conditional render, primitive
 * restart, 4x MSAA with alpha to coverage and alpha to one, double and BGRA
 * vertex attributes, instancing).
 *
 * Offscreen (surfaceless EGL, an FBO). Checks that no GL error is raised,
 * that every shader compiles and that the framebuffers are complete; prints
 * "gl21-zink: OK". Nothing is compared: on the drm-shim nothing executes.
 *
 * Build: gcc -o gl21-zink gl21-zink.c -lEGL -lGL */
#define GL_GLEXT_PROTOTYPES
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int errors;

static void
check(const char *what)
{
   GLenum e;
   while ((e = glGetError()) != GL_NO_ERROR) {
      fprintf(stderr, "gl21-zink: GL error 0x%x after %s\n", e, what);
      errors++;
   }
}

static int
has(const char *ext)
{
   const char *all = (const char *)glGetString(GL_EXTENSIONS);
   size_t n = strlen(ext);
   for (const char *p = all; p && (p = strstr(p, ext)); p += n)
      if ((p == all || p[-1] == ' ') && (p[n] == ' ' || !p[n]))
         return 1;
   return 0;
}

static GLuint
program(const char *vs, const char *fs)
{
   GLuint p = glCreateProgram();
   const struct {
      GLenum type;
      const char *src;
   } s[] = {{GL_VERTEX_SHADER, vs}, {GL_FRAGMENT_SHADER, fs}};
   for (int i = 0; i < 2; i++) {
      if (!s[i].src)
         continue;
      GLuint sh = glCreateShader(s[i].type);
      GLint ok;
      glShaderSource(sh, 1, &s[i].src, NULL);
      glCompileShader(sh);
      glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
      if (!ok) {
         char log[1024];
         glGetShaderInfoLog(sh, sizeof(log), NULL, log);
         fprintf(stderr, "gl21-zink: shader: %s\n", log);
         errors++;
      }
      glAttachShader(p, sh);
   }
   GLint ok;
   glLinkProgram(p);
   glGetProgramiv(p, GL_LINK_STATUS, &ok);
   if (!ok) {
      fprintf(stderr, "gl21-zink: link failed\n");
      errors++;
   }
   return p;
}

static void
quad(float x0, float y0, float x1, float y1, float z)
{
   glBegin(GL_QUADS);
   glColor4f(1, 0, 0, 0.5f);
   glTexCoord2f(0, 0);
   glVertex3f(x0, y0, z);
   glColor4f(0, 1, 0, 0.5f);
   glTexCoord2f(1, 0);
   glVertex3f(x1, y0, z);
   glColor4f(0, 0, 1, 0.5f);
   glTexCoord2f(1, 1);
   glVertex3f(x1, y1, z);
   glColor4f(1, 1, 0, 0.5f);
   glTexCoord2f(0, 1);
   glVertex3f(x0, y1, z);
   glEnd();
}

static GLuint
fbo(int w, int h, int samples)
{
   GLuint fb, rb[2];
   glGenFramebuffersEXT(1, &fb);
   glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
   glGenRenderbuffersEXT(2, rb);
   for (int i = 0; i < 2; i++) {
      GLenum fmt = i ? GL_DEPTH24_STENCIL8_EXT : GL_RGBA8;
      glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, rb[i]);
      if (samples)
         glRenderbufferStorageMultisampleEXT(GL_RENDERBUFFER_EXT, samples, fmt, w, h);
      else
         glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, fmt, w, h);
   }
   glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT,
                                GL_RENDERBUFFER_EXT, rb[0]);
   glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT,
                                GL_RENDERBUFFER_EXT, rb[1]);
   glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_STENCIL_ATTACHMENT_EXT,
                                GL_RENDERBUFFER_EXT, rb[1]);
   if (glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) != GL_FRAMEBUFFER_COMPLETE_EXT) {
      fprintf(stderr, "gl21-zink: FBO (%d samples) incomplete\n", samples);
      errors++;
   }
   return fb;
}

int
main(void)
{
   PFNEGLGETPLATFORMDISPLAYEXTPROC get_display =
      (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
   EGLDisplay dpy =
      get_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
   if (!eglInitialize(dpy, NULL, NULL) || !eglBindAPI(EGL_OPENGL_API)) {
      fprintf(stderr, "gl21-zink: no EGL desktop GL\n");
      return 1;
   }
   EGLContext ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT,
                                     (EGLint[]){EGL_NONE});
   if (ctx == EGL_NO_CONTEXT ||
       !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
      fprintf(stderr, "gl21-zink: no compatibility context\n");
      return 1;
   }
   printf("GL_RENDERER: %s\nGL_VERSION: %s\n", glGetString(GL_RENDERER),
          glGetString(GL_VERSION));

   unsigned char px[64 * 64 * 4];
   GLuint fb = fbo(64, 64, 0);
   glViewport(0, 0, 64, 64);
   glClearColor(0, 0, 0, 1);
   glClearDepth(1);
   glClearStencil(0);
   glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
   check("setup");

   /* Primitive types Vulkan lacks. */
   static const GLenum prims[] = {GL_POINTS, GL_LINES, GL_LINE_STRIP,
                                  GL_LINE_LOOP, GL_TRIANGLES, GL_TRIANGLE_STRIP,
                                  GL_TRIANGLE_FAN, GL_QUADS, GL_QUAD_STRIP,
                                  GL_POLYGON};
   for (unsigned i = 0; i < sizeof(prims) / sizeof(prims[0]); i++) {
      glBegin(prims[i]);
      for (int v = 0; v < 8; v++) {
         glColor3f(v & 1, (v >> 1) & 1, (v >> 2) & 1);
         glVertex2f(-0.9f + 0.2f * v, (v & 1) ? 0.5f : -0.5f);
      }
      glEnd();
   }
   check("primitive types");

   /* Polygon modes, front and back different, with offset. */
   static const GLenum modes[] = {GL_LINE, GL_POINT, GL_FILL};
   glEnable(GL_POLYGON_OFFSET_LINE);
   glEnable(GL_POLYGON_OFFSET_POINT);
   glEnable(GL_POLYGON_OFFSET_FILL);
   glPolygonOffset(1, 2);
   for (int f = 0; f < 3; f++) {
      for (int b = 0; b < 3; b++) {
         glPolygonMode(GL_FRONT, modes[f]);
         glPolygonMode(GL_BACK, modes[b]);
         quad(-0.5f, -0.5f, 0.5f, 0.5f, 0);
         quad(0.5f, -0.5f, -0.5f, 0.5f, 0.1f);
         glBegin(GL_TRIANGLE_STRIP);
         for (int v = 0; v < 6; v++)
            glVertex2f(-0.8f + 0.3f * v, (v & 1) ? 0.8f : 0.6f);
         glEnd();
      }
   }
   glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
   glDisable(GL_POLYGON_OFFSET_LINE);
   glDisable(GL_POLYGON_OFFSET_POINT);
   glDisable(GL_POLYGON_OFFSET_FILL);
   check("polygon modes");

   /* User clip planes, fixed function. */
   static const GLdouble plane[2][4] = {{1, 0, 0, 0.25}, {0, -1, 0, 0.5}};
   glClipPlane(GL_CLIP_PLANE0, plane[0]);
   glClipPlane(GL_CLIP_PLANE5, plane[1]);
   glEnable(GL_CLIP_PLANE0);
   glEnable(GL_CLIP_PLANE5);
   quad(-1, -1, 1, 1, 0);
   check("clip planes");

   /* The same with shaders: gl_ClipVertex, two-sided colours, flat. */
   GLuint p_clip = program(
      "#version 120\n"
      "void main() { gl_Position = ftransform(); gl_ClipVertex = gl_ModelViewMatrix * gl_Vertex;\n"
      "  gl_FrontColor = gl_Color; gl_BackColor = vec4(1.0) - gl_Color;\n"
      "  gl_FrontSecondaryColor = gl_Color.bgra; gl_BackSecondaryColor = gl_Color.gbra;\n"
      "  gl_TexCoord[0] = gl_MultiTexCoord0; gl_FogFragCoord = gl_Position.z; gl_PointSize = 4.0; }\n",
      "#version 120\n"
      "void main() { gl_FragColor = gl_Color + gl_SecondaryColor * gl_TexCoord[0].x + vec4(gl_FogFragCoord) +\n"
      "  (gl_FrontFacing ? vec4(0.1) : vec4(0.2)); }\n");
   glUseProgram(p_clip);
   glEnable(GL_VERTEX_PROGRAM_TWO_SIDE);
   glEnable(GL_VERTEX_PROGRAM_POINT_SIZE);
   glShadeModel(GL_FLAT);
   quad(-1, -1, 1, 1, 0);
   quad(1, -1, -1, 1, 0);
   glBegin(GL_POINTS);
   glVertex2f(0, 0);
   glEnd();
   if (has("GL_EXT_provoking_vertex")) {
      glProvokingVertexEXT(GL_FIRST_VERTEX_CONVENTION_EXT);
      quad(-1, -1, 1, 1, 0);
      glProvokingVertexEXT(GL_LAST_VERTEX_CONVENTION_EXT);
   }
   glShadeModel(GL_SMOOTH);
   glDisable(GL_VERTEX_PROGRAM_TWO_SIDE);
   glDisable(GL_VERTEX_PROGRAM_POINT_SIZE);
   glUseProgram(0);
   glDisable(GL_CLIP_PLANE0);
   glDisable(GL_CLIP_PLANE5);
   check("gl_ClipVertex, two-sided, flat");

   /* Lines and points: width, stipple, smooth, sprites. */
   glLineWidth(3);
   glEnable(GL_LINE_STIPPLE);
   glLineStipple(2, 0xf0f0);
   glBegin(GL_LINE_LOOP);
   glVertex2f(-0.7f, -0.7f);
   glVertex2f(0.7f, -0.7f);
   glVertex2f(0, 0.7f);
   glEnd();
   glEnable(GL_LINE_SMOOTH);
   glBegin(GL_LINES);
   glVertex2f(-1, -1);
   glVertex2f(1, 1);
   glEnd();
   glDisable(GL_LINE_STIPPLE);
   glBegin(GL_LINE_STRIP);
   glVertex2f(-1, 1);
   glVertex2f(0, 0.2f);
   glVertex2f(1, -1);
   glEnd();
   glDisable(GL_LINE_SMOOTH);
   glLineWidth(1);
   glPointSize(5);
   glEnable(GL_POINT_SMOOTH);
   glBegin(GL_POINTS);
   glVertex2f(0.3f, 0.3f);
   glEnd();
   glDisable(GL_POINT_SMOOTH);
   glEnable(GL_POINT_SPRITE);
   glTexEnvi(GL_POINT_SPRITE, GL_COORD_REPLACE, GL_TRUE);
   glPointParameteri(GL_POINT_SPRITE_COORD_ORIGIN, GL_LOWER_LEFT);
   static const GLfloat atten[3] = {1, 0.1f, 0};
   glPointParameterfv(GL_POINT_DISTANCE_ATTENUATION, atten);
   glBegin(GL_POINTS);
   glVertex2f(-0.3f, 0.3f);
   glEnd();
   glDisable(GL_POINT_SPRITE);
   glPointSize(1);
   glEnable(GL_POLYGON_SMOOTH);
   quad(-0.2f, -0.2f, 0.2f, 0.2f, 0);
   glDisable(GL_POLYGON_SMOOTH);
   static GLubyte stipple[128];
   memset(stipple, 0xaa, sizeof(stipple));
   glEnable(GL_POLYGON_STIPPLE);
   glPolygonStipple(stipple);
   quad(-0.4f, -0.4f, 0.4f, 0.4f, 0);
   glDisable(GL_POLYGON_STIPPLE);
   check("lines, points, stipples");

   /* Fixed-function lighting, fog, alpha test, logic op, stencil. */
   static const GLfloat lpos[4] = {0, 0, 1, 0};
   glEnable(GL_LIGHTING);
   glEnable(GL_LIGHT0);
   glLightfv(GL_LIGHT0, GL_POSITION, lpos);
   glLightModeli(GL_LIGHT_MODEL_TWO_SIDE, GL_TRUE);
   glLightModeli(GL_LIGHT_MODEL_COLOR_CONTROL, GL_SEPARATE_SPECULAR_COLOR);
   glEnable(GL_COLOR_MATERIAL);
   glEnable(GL_NORMALIZE);
   glEnable(GL_FOG);
   glFogi(GL_FOG_MODE, GL_EXP2);
   glNormal3f(0, 0, 1);
   quad(-1, -1, 1, 1, 0.5f);
   glDisable(GL_FOG);
   glDisable(GL_LIGHTING);
   glEnable(GL_ALPHA_TEST);
   glAlphaFunc(GL_GREATER, 0.25f);
   glEnable(GL_COLOR_LOGIC_OP);
   glLogicOp(GL_XOR);
   glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_TRUE);
   glEnable(GL_STENCIL_TEST);
   glStencilFuncSeparate(GL_FRONT, GL_ALWAYS, 1, 0xff);
   glStencilFuncSeparate(GL_BACK, GL_NOTEQUAL, 1, 0x0f);
   glStencilOpSeparate(GL_FRONT, GL_KEEP, GL_INCR_WRAP, GL_REPLACE);
   glStencilOpSeparate(GL_BACK, GL_ZERO, GL_DECR, GL_INVERT);
   glEnable(GL_DEPTH_TEST);
   glDepthFunc(GL_LEQUAL);
   if (has("GL_ARB_depth_clamp"))
      glEnable(GL_DEPTH_CLAMP);
   quad(-1, -1, 1, 1, 2);
   quad(1, -1, -1, 1, -2);
   if (has("GL_ARB_depth_clamp"))
      glDisable(GL_DEPTH_CLAMP);
   glDisable(GL_STENCIL_TEST);
   glDisable(GL_DEPTH_TEST);
   glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
   glDisable(GL_COLOR_LOGIC_OP);
   glDisable(GL_ALPHA_TEST);
   check("lighting, fog, alpha test, logic op, stencil");

   /* Pixel paths. */
   memset(px, 0x80, sizeof(px));
   glRasterPos2f(-0.5f, -0.5f);
   glPixelZoom(1.5f, -1);
   glDrawPixels(16, 16, GL_RGBA, GL_UNSIGNED_BYTE, px);
   glDrawPixels(16, 16, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, px);
   glPixelZoom(1, 1);
   glDrawPixels(8, 8, GL_DEPTH_COMPONENT, GL_FLOAT, px);
   glDrawPixels(8, 8, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, px);
   glBitmap(16, 16, 0, 0, 16, 0, px);
   glRasterPos2f(0, 0);
   glCopyPixels(0, 0, 16, 16, GL_COLOR);
   glCopyPixels(0, 0, 16, 16, GL_DEPTH);
   glReadPixels(0, 0, 64, 64, GL_BGRA, GL_UNSIGNED_SHORT_4_4_4_4_REV, px);
   glReadPixels(0, 0, 64, 64, GL_DEPTH_COMPONENT, GL_FLOAT, px);
   glReadPixels(0, 0, 16, 16, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, px);
   glReadPixels(0, 0, 16, 16, GL_LUMINANCE, GL_FLOAT, px);
   check("pixel paths");

   /* Textures: legacy formats, targets and wrap modes, texgen, shadow. */
   GLuint tex[12];
   glGenTextures(12, tex);
   memset(px, 0x40, sizeof(px));
   static const GLenum legacy[] = {GL_LUMINANCE8, GL_ALPHA8, GL_INTENSITY8,
                                   GL_LUMINANCE8_ALPHA8, GL_RGB5, GL_RGBA4,
                                   GL_R3_G3_B2, GL_SRGB8_ALPHA8, GL_SLUMINANCE8,
                                   GL_RGB10_A2, GL_RGBA16, GL_LUMINANCE16};
   static const GLfloat border[4] = {0.2f, 0.4f, 0.6f, 0.8f};
   glEnable(GL_TEXTURE_2D);
   for (unsigned i = 0; i < sizeof(legacy) / sizeof(legacy[0]); i++) {
      glBindTexture(GL_TEXTURE_2D, tex[0]);
      glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_TRUE);
      glTexImage2D(GL_TEXTURE_2D, 0, legacy[i], 8, 8, 0, GL_RGBA,
                   GL_UNSIGNED_BYTE, px);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, (i & 1) ? GL_CLAMP : GL_CLAMP_TO_BORDER);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_MIRRORED_REPEAT);
      glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, border);
      glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_LOD_BIAS, 0.5f);
      glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, (i & 1) ? GL_MODULATE : GL_DECAL);
      quad(-1, -1, 1, 1, 0);
   }
   glEnable(GL_TEXTURE_GEN_S);
   glEnable(GL_TEXTURE_GEN_T);
   glTexGeni(GL_S, GL_TEXTURE_GEN_MODE, GL_SPHERE_MAP);
   glTexGeni(GL_T, GL_TEXTURE_GEN_MODE, GL_EYE_LINEAR);
   quad(-1, -1, 1, 1, 0);
   glDisable(GL_TEXTURE_GEN_S);
   glDisable(GL_TEXTURE_GEN_T);
   glDisable(GL_TEXTURE_2D);
   check("legacy 2D textures");

   glBindTexture(GL_TEXTURE_1D, tex[1]);
   glTexImage1D(GL_TEXTURE_1D, 0, GL_RGBA8, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
   glTexParameteri(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
   glEnable(GL_TEXTURE_1D);
   quad(-1, -1, 1, 1, 0);
   glDisable(GL_TEXTURE_1D);
   glBindTexture(GL_TEXTURE_3D, tex[2]);
   glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, 4, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
   glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   glEnable(GL_TEXTURE_3D);
   quad(-1, -1, 1, 1, 0);
   glDisable(GL_TEXTURE_3D);
   glBindTexture(GL_TEXTURE_CUBE_MAP, tex[3]);
   for (int f = 0; f < 6; f++)
      glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, GL_RGB8, 4, 4, 0,
                   GL_RGBA, GL_UNSIGNED_BYTE, px);
   glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
   glEnable(GL_TEXTURE_CUBE_MAP);
   quad(-1, -1, 1, 1, 0);
   glDisable(GL_TEXTURE_CUBE_MAP);
   if (has("GL_ARB_texture_rectangle")) {
      glBindTexture(GL_TEXTURE_RECTANGLE_ARB, tex[4]);
      glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, GL_RGBA8, 7, 5, 0, GL_RGBA,
                   GL_UNSIGNED_BYTE, px);
      glEnable(GL_TEXTURE_RECTANGLE_ARB);
      quad(-1, -1, 1, 1, 0);
      glDisable(GL_TEXTURE_RECTANGLE_ARB);
   }
   glBindTexture(GL_TEXTURE_2D, tex[5]);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 8, 8, 0,
                GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, px);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_GEQUAL);
   glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_TEXTURE_MODE, GL_ALPHA);
   GLuint p_tex = program(NULL,
      "#version 120\n"
      "uniform sampler2DShadow sh; uniform sampler1D t1; uniform sampler3D t3; uniform samplerCube tc;\n"
      "void main() { gl_FragColor = shadow2D(sh, gl_TexCoord[0].xyy) + texture1D(t1, gl_TexCoord[0].x) +\n"
      "  texture3D(t3, gl_TexCoord[0].xyx) + textureCube(tc, gl_TexCoord[0].xyy);\n"
      "  gl_FragDepth = gl_FragCoord.z * 0.5; }\n");
   glUseProgram(p_tex);
   glUniform1i(glGetUniformLocation(p_tex, "sh"), 0);
   glUniform1i(glGetUniformLocation(p_tex, "t1"), 1);
   glUniform1i(glGetUniformLocation(p_tex, "t3"), 2);
   glUniform1i(glGetUniformLocation(p_tex, "tc"), 3);
   glActiveTexture(GL_TEXTURE1);
   glBindTexture(GL_TEXTURE_1D, tex[1]);
   glActiveTexture(GL_TEXTURE2);
   glBindTexture(GL_TEXTURE_3D, tex[2]);
   glActiveTexture(GL_TEXTURE3);
   glBindTexture(GL_TEXTURE_CUBE_MAP, tex[3]);
   glActiveTexture(GL_TEXTURE0);
   quad(-1, -1, 1, 1, 0);
   glUseProgram(0);
   if (has("GL_EXT_texture_compression_s3tc")) {
      static const GLubyte bc1[8] = {0xff, 0xff, 0, 0, 0x55, 0x55, 0x55, 0x55};
      glBindTexture(GL_TEXTURE_2D, tex[6]);
      glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT,
                             4, 4, 0, sizeof(bc1), bc1);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glEnable(GL_TEXTURE_2D);
      quad(-1, -1, 1, 1, 0);
      glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
      glDisable(GL_TEXTURE_2D);
   }
   if (has("GL_EXT_texture_array")) {
      glBindTexture(GL_TEXTURE_2D_ARRAY_EXT, tex[7]);
      glTexImage3D(GL_TEXTURE_2D_ARRAY_EXT, 0, GL_RGBA8, 4, 4, 3, 0, GL_RGBA,
                   GL_UNSIGNED_BYTE, px);
      glTexParameteri(GL_TEXTURE_2D_ARRAY_EXT, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glFramebufferTextureLayerEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT1_EXT,
                                   tex[7], 0, 2);
      glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT1_EXT,
                                GL_TEXTURE_2D, 0, 0);
   }
   glBindTexture(GL_TEXTURE_2D, tex[8]);
   glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 0, 0, 32, 32, 0);
   glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 4, 4, 8, 8, 8, 8);
   glGetTexImage(GL_TEXTURE_2D, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, px);
   check("texture targets");

   /* Occlusion query and conditional render. */
   GLuint q;
   glGenQueries(1, &q);
   glBeginQuery(GL_SAMPLES_PASSED, q);
   quad(-0.1f, -0.1f, 0.1f, 0.1f, 0);
   glEndQuery(GL_SAMPLES_PASSED);
   if (has("GL_NV_conditional_render")) {
      glBeginConditionalRenderNV(q, GL_QUERY_NO_WAIT_NV);
      quad(-1, -1, 1, 1, 0);
      glClear(GL_COLOR_BUFFER_BIT);
      glEndConditionalRenderNV();
   }
   check("occlusion query, conditional render");

   /* Vertex arrays: doubles, BGRA colours, primitive restart, instancing. */
   static const GLdouble dpos[] = {-1, -1, 1, -1, 0, 1, -1, 1, 1, 1, 0, -1};
   static const GLubyte bgra[] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255,
                                  255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255};
   static const GLushort idx[] = {0, 1, 2, 0xffff, 3, 4, 5};
   static const GLubyte idx8[] = {0, 1, 2, 3, 4, 5};
   glEnableClientState(GL_VERTEX_ARRAY);
   glVertexPointer(2, GL_DOUBLE, 0, dpos);
   glEnableClientState(GL_COLOR_ARRAY);
   if (has("GL_EXT_vertex_array_bgra"))
      glColorPointer(GL_BGRA, GL_UNSIGNED_BYTE, 0, bgra);
   else
      glColorPointer(4, GL_UNSIGNED_BYTE, 0, bgra);
   glDrawArrays(GL_TRIANGLES, 0, 6);
   glDrawElements(GL_TRIANGLE_FAN, 6, GL_UNSIGNED_BYTE, idx8);
   glDrawRangeElements(GL_QUADS, 0, 5, 4, GL_UNSIGNED_BYTE, idx8);
   if (has("GL_NV_primitive_restart")) {
      glEnableClientState(GL_PRIMITIVE_RESTART_NV);
      glPrimitiveRestartIndexNV(0xffff);
      glDrawElements(GL_TRIANGLE_STRIP, 7, GL_UNSIGNED_SHORT, idx);
      glDrawElements(GL_LINE_LOOP, 7, GL_UNSIGNED_SHORT, idx);
      glDrawElements(GL_POLYGON, 7, GL_UNSIGNED_SHORT, idx);
      glPrimitiveRestartIndexNV(3);
      glDrawElements(GL_TRIANGLE_STRIP, 6, GL_UNSIGNED_BYTE, idx8);
      glDisableClientState(GL_PRIMITIVE_RESTART_NV);
   }
   if (has("GL_ARB_draw_instanced")) {
      glDrawArraysInstancedARB(GL_QUADS, 0, 4, 3);
      glDrawElementsInstancedARB(GL_LINE_LOOP, 6, GL_UNSIGNED_BYTE, idx8, 2);
   }
   static const GLint first[] = {0, 3};
   static const GLsizei count[] = {3, 3};
   glMultiDrawArrays(GL_TRIANGLES, first, count, 2);
   glDisableClientState(GL_COLOR_ARRAY);
   glDisableClientState(GL_VERTEX_ARRAY);
   GLuint list = glGenLists(1);
   glNewList(list, GL_COMPILE);
   quad(-0.3f, -0.3f, 0.3f, 0.3f, 0);
   glEndList();
   glCallList(list);
   glFinish();
   check("vertex arrays");

   /* 4x MSAA: alpha to coverage, alpha to one, sample coverage, resolve. */
   GLint max_samples = 0;
   glGetIntegerv(GL_MAX_SAMPLES_EXT, &max_samples);
   if (max_samples >= 4) {
      GLuint ms = fbo(64, 64, 4);
      glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
      glEnable(GL_MULTISAMPLE);
      glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
      glEnable(GL_SAMPLE_ALPHA_TO_ONE);
      glEnable(GL_SAMPLE_COVERAGE);
      glSampleCoverage(0.5f, GL_TRUE);
      quad(-1, -1, 1, 1, 0);
      glEnable(GL_LINE_SMOOTH);
      glEnable(GL_LINE_STIPPLE);
      glBegin(GL_LINES);
      glVertex2f(-1, 0);
      glVertex2f(1, 0.3f);
      glEnd();
      glDisable(GL_LINE_STIPPLE);
      glDisable(GL_LINE_SMOOTH);
      glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
      quad(-0.5f, -0.5f, 0.5f, 0.5f, 0);
      glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
      /* Alpha to one with the alpha write masked: the replaced alpha only
       * feeds the RGB factors, no blend shader is needed. */
      glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
      glEnable(GL_BLEND);
      glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
      quad(-0.2f, -0.2f, 0.2f, 0.2f, 0);
      glDisable(GL_BLEND);
      glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
      glDisable(GL_SAMPLE_COVERAGE);
      glDisable(GL_SAMPLE_ALPHA_TO_ONE);
      glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
      glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, ms);
      glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, fb);
      glBlitFramebufferEXT(0, 0, 64, 64, 0, 0, 64, 64,
                           GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT,
                           GL_NEAREST);
      glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
      glBlitFramebufferEXT(0, 0, 32, 32, 64, 64, 32, 32, GL_COLOR_BUFFER_BIT, GL_LINEAR);
      check("multisampling");
   }

   glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, px);
   glFinish();
   check("final readback");
   eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
   eglDestroyContext(dpy, ctx);
   eglTerminate(dpy);
   if (errors) {
      printf("gl21-zink: %d error(s)\n", errors);
      return 1;
   }
   puts("gl21-zink: OK");
   return 0;
}
