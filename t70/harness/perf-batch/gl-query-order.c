/*
 * Order of GPU timestamp writes and compute work as panfrost submits them.
 *
 * Run it on the drm-shim with PAN_MESA_DEBUG=trace and PANDECODE_DUMP_FILE=
 * stderr: every submission is decoded at once, and this program prints a
 * "@@ <step>" marker on stderr before each GL call, so the dump shows which
 * call submitted which jobs. check-gl-query-order.sh turns that into one
 * line per scenario ("T C T C T") and compares it with the order the queries
 * need.
 *
 * Scenarios (each ends with glFinish and a "@@ done <name>" marker):
 *   elapsed   BeginQuery(TIME_ELAPSED); Dispatch; EndQuery; Dispatch;
 *             QueryCounter(TIMESTAMP)
 *   before    Dispatch; BeginQuery(TIME_ELAPSED); Dispatch; EndQuery
 *   setup     binds an FBO and draws once, so that the framebuffer state
 *             of the driver is the FBO when the next query begins
 *   draws     BeginQuery; Draw; Dispatch; Draw; EndQuery
 *   copy      BeginQuery; CopyBufferSubData (GPU copy); EndQuery
 *   chain     <n> dispatches without a barrier (default 300), no query
 *   sizes     10 dispatches of 2^18 invocations, 2 indirect dispatches and
 *             2 small dispatches, without a barrier
 *
 * Nothing executes on the shim, so the query results are meaningless there;
 * only the submission order is checked.
 */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl31.h>
#include <GLES2/gl2ext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Workgroups of 64 invocations in a large dispatch: four of them make 2^20
 * invocations. */
#define BIG_GROUPS 4096

static PFNGLGENQUERIESEXTPROC GenQueries;
static PFNGLBEGINQUERYEXTPROC BeginQuery;
static PFNGLENDQUERYEXTPROC EndQuery;
static PFNGLQUERYCOUNTEREXTPROC QueryCounter;
static PFNGLGETQUERYOBJECTUI64VEXTPROC GetQueryObjectui64v;

static void
mark(const char *what)
{
   fprintf(stderr, "@@ %s\n", what);
   fflush(stderr);
}

static GLuint
shader(GLenum type, const char *src)
{
   GLuint s = glCreateShader(type);
   glShaderSource(s, 1, &src, NULL);
   glCompileShader(s);
   GLint ok = 0;
   glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
   if (!ok) {
      char log[1024];
      glGetShaderInfoLog(s, sizeof(log), NULL, log);
      fprintf(stderr, "shader: %s\n", log);
      exit(1);
   }
   return s;
}

static GLuint
program(GLuint a, GLuint b)
{
   GLuint p = glCreateProgram();
   glAttachShader(p, a);
   if (b)
      glAttachShader(p, b);
   glLinkProgram(p);
   GLint ok = 0;
   glGetProgramiv(p, GL_LINK_STATUS, &ok);
   if (!ok) {
      fprintf(stderr, "link failed\n");
      exit(1);
   }
   return p;
}

static void
dispatch(GLuint cs, const char *what)
{
   glUseProgram(cs);
   mark(what);
   glDispatchCompute(4, 1, 1);
}

static void
finish(const char *scenario)
{
   mark("finish");
   glFinish();
   fprintf(stderr, "@@ done %s\n", scenario);
   fflush(stderr);
}

int
main(int argc, char **argv)
{
   int chain = argc > 1 ? atoi(argv[1]) : 300;

   EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
   if (!eglInitialize(dpy, NULL, NULL))
      return 1;
   eglBindAPI(EGL_OPENGL_ES_API);
   static const EGLint cfg_attr[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
                                     EGL_NONE};
   EGLConfig cfg;
   EGLint n = 0;
   if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || n < 1)
      cfg = NULL;
   static const EGLint ctx_attr[] = {EGL_CONTEXT_MAJOR_VERSION, 3,
                                     EGL_CONTEXT_MINOR_VERSION, 1, EGL_NONE};
   EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
   if (ctx == EGL_NO_CONTEXT ||
       !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
      fprintf(stderr, "no GLES 3.1 context\n");
      return 1;
   }

   if (!strstr((const char *)glGetString(GL_EXTENSIONS),
               "GL_EXT_disjoint_timer_query")) {
      fprintf(stderr, "GL_EXT_disjoint_timer_query is not exposed\n");
      return 1;
   }
   GenQueries = (void *)eglGetProcAddress("glGenQueriesEXT");
   BeginQuery = (void *)eglGetProcAddress("glBeginQueryEXT");
   EndQuery = (void *)eglGetProcAddress("glEndQueryEXT");
   QueryCounter = (void *)eglGetProcAddress("glQueryCounterEXT");
   GetQueryObjectui64v = (void *)eglGetProcAddress("glGetQueryObjectui64vEXT");

   GLuint cs = program(
      shader(GL_COMPUTE_SHADER,
             "#version 310 es\n"
             "layout(local_size_x = 64) in;\n"
             "layout(std430, binding = 0) buffer B { uint v[]; };\n"
             "void main() {\n"
             "   uint i = gl_GlobalInvocationID.x;\n"
             "   v[i] = i * 3u + 1u;\n"
             "}\n"),
      0);
   GLuint draw = program(
      shader(GL_VERTEX_SHADER,
             "#version 310 es\n"
             "void main() {\n"
             "   vec2 p = vec2(gl_VertexID & 1, gl_VertexID >> 1);\n"
             "   gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
             "}\n"),
      shader(GL_FRAGMENT_SHADER,
             "#version 310 es\n"
             "precision mediump float;\n"
             "out vec4 c;\n"
             "void main() { c = vec4(0.25, 0.5, 0.75, 1.0); }\n"));

   GLuint bufs[4];
   glGenBuffers(4, bufs);
   glBindBuffer(GL_SHADER_STORAGE_BUFFER, bufs[0]);
   glBufferData(GL_SHADER_STORAGE_BUFFER, BIG_GROUPS * 64 * 4, NULL,
                GL_DYNAMIC_COPY);
   glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, bufs[0]);
   /* Large enough for the GPU buffer copy. */
   const unsigned copy_size = 1 << 20;
   glBindBuffer(GL_COPY_READ_BUFFER, bufs[1]);
   glBufferData(GL_COPY_READ_BUFFER, copy_size, NULL, GL_DYNAMIC_COPY);
   glBindBuffer(GL_COPY_WRITE_BUFFER, bufs[2]);
   glBufferData(GL_COPY_WRITE_BUFFER, copy_size, NULL, GL_DYNAMIC_COPY);

   GLuint q[4];
   GenQueries(4, q);
   GLuint64 r;

   /* elapsed */
   mark("begin elapsed");
   BeginQuery(GL_TIME_ELAPSED_EXT, q[0]);
   dispatch(cs, "dispatch 1");
   mark("end elapsed");
   EndQuery(GL_TIME_ELAPSED_EXT);
   dispatch(cs, "dispatch 2");
   mark("timestamp");
   QueryCounter(q[1], GL_TIMESTAMP_EXT);
   finish("elapsed");
   GetQueryObjectui64v(q[0], GL_QUERY_RESULT_EXT, &r);
   GetQueryObjectui64v(q[1], GL_QUERY_RESULT_EXT, &r);

   /* before */
   dispatch(cs, "dispatch 1");
   mark("begin elapsed");
   BeginQuery(GL_TIME_ELAPSED_EXT, q[0]);
   dispatch(cs, "dispatch 2");
   mark("end elapsed");
   EndQuery(GL_TIME_ELAPSED_EXT);
   finish("before");
   GetQueryObjectui64v(q[0], GL_QUERY_RESULT_EXT, &r);

   /* draws */
   GLuint tex, fbo;
   glGenTextures(1, &tex);
   glBindTexture(GL_TEXTURE_2D, tex);
   glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 64, 64);
   glGenFramebuffers(1, &fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                          tex, 0);
   glViewport(0, 0, 64, 64);
   glUseProgram(draw);
   mark("draw 0");
   glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
   finish("setup");

   mark("begin elapsed");
   BeginQuery(GL_TIME_ELAPSED_EXT, q[0]);
   glUseProgram(draw);
   mark("draw 1");
   glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
   dispatch(cs, "dispatch 1");
   glUseProgram(draw);
   mark("draw 2");
   glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
   mark("end elapsed");
   EndQuery(GL_TIME_ELAPSED_EXT);
   finish("draws");
   GetQueryObjectui64v(q[0], GL_QUERY_RESULT_EXT, &r);
   glBindFramebuffer(GL_FRAMEBUFFER, 0);

   /* copy */
   mark("begin elapsed");
   BeginQuery(GL_TIME_ELAPSED_EXT, q[0]);
   mark("copy");
   glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0,
                       copy_size);
   mark("end elapsed");
   EndQuery(GL_TIME_ELAPSED_EXT);
   finish("copy");
   GetQueryObjectui64v(q[0], GL_QUERY_RESULT_EXT, &r);

   /* chain */
   glUseProgram(cs);
   mark("dispatches");
   for (int i = 0; i < chain; i++)
      glDispatchCompute(4, 1, 1);
   finish("chain");

   /* sizes */
   static const GLuint indirect[3] = {4, 1, 1};
   glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, bufs[3]);
   glBufferData(GL_DISPATCH_INDIRECT_BUFFER, sizeof(indirect), indirect,
                GL_STATIC_DRAW);
   mark("large dispatches");
   for (int i = 0; i < 10; i++)
      glDispatchCompute(BIG_GROUPS, 1, 1);
   mark("indirect dispatches");
   glDispatchComputeIndirect(0);
   glDispatchComputeIndirect(0);
   mark("small dispatches");
   glDispatchCompute(4, 1, 1);
   glDispatchCompute(4, 1, 1);
   finish("sizes");

   GLenum err = glGetError();
   if (err != GL_NO_ERROR) {
      fprintf(stderr, "GL error 0x%x\n", err);
      return 1;
   }

   eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
   eglDestroyContext(dpy, ctx);
   eglTerminate(dpy);
   fprintf(stderr, "gl-query-order: done\n");
   return 0;
}
