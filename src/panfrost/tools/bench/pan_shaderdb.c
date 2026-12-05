/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

/* Shader statistics and compile time of .shader_test files through the GL
 * driver, in the spirit of shader-db, without needing a window system.
 *
 *    pan-shaderdb [--es MAJOR.MINOR] FILE.shader_test...
 *
 * For each file it compiles and links the program on a surfaceless GLES
 * debug context, then draws one triangle (or dispatches one group) with it
 * so that a driver that compiles on first use has compiled it too. The
 * statistics the driver reports through KHR_debug ("<stage> shader: N
 * instrs, ...") during the link, or during the draw if the link reported
 * none, are printed as one tab-separated line per stage:
 *
 *    file  stage  instrs cycles fma cvt sfu alu v t ls code_size
 *          constant_data threads loops spills fills spill_cost registers
 *          uniforms
 *
 * followed by a line "file TIME link_ns draw_ns". Files that fail print
 * "file SKIP reason" or "file ERROR log". Only GLSL ES programs are run
 * (version up to the context's); separable programs ("SSO ENABLED") are
 * linked one stage at a time.
 *
 * The files are processed in child processes of up to BATCH files: a file
 * that crashes the driver is reported as "file CRASH signal" and the run
 * goes on with the next one. The on-disk shader cache is turned off, since
 * a cached program would not be compiled.
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "pgl_egl.h"

#define BATCH        200
#define MAX_STAGES   6
#define MAX_MSGS     16

static int es_major = 3, es_minor = 1;

struct stage_src {
   GLenum stage;
   char *src;
};

/* Statistics messages of the current phase. */
static char msgs[MAX_MSGS][512];
static unsigned nr_msgs;

static void GL_APIENTRY
debug_cb(GLenum source, GLenum type, GLuint id, GLenum severity,
         GLsizei length, const GLchar *msg, const void *data)
{
   if (!strstr(msg, " shader: ") || !strstr(msg, " instrs"))
      return;
   if (nr_msgs < MAX_MSGS) {
      snprintf(msgs[nr_msgs], sizeof(msgs[0]), "%s", msg);
      nr_msgs++;
   }
}

static uint64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

static char *
read_file(const char *path)
{
   FILE *f = fopen(path, "rb");
   if (!f)
      return NULL;
   fseek(f, 0, SEEK_END);
   long n = ftell(f);
   fseek(f, 0, SEEK_SET);
   char *buf = malloc(n + 1);
   if (fread(buf, 1, n, f) != (size_t)n) {
      fclose(f);
      free(buf);
      return NULL;
   }
   buf[n] = 0;
   fclose(f);
   return buf;
}

/* Prints a statistics message as tab-separated fields: the stage name, then
 * every number of the message in order. */
static void
print_stats(const char *file, const char *msg)
{
   const char *colon = strstr(msg, " shader: ");
   printf("%s\t%.*s", file, (int)(colon - msg), msg);

   for (const char *p = colon + 9; *p;) {
      if (isdigit((unsigned char)*p) ||
          (*p == '-' && isdigit((unsigned char)p[1]))) {
         char *end;
         double v = strtod(p, &end);
         printf("\t%g", v);
         p = end;
         /* "spills:fills" */
         if (*p == ':')
            p++;
      } else {
         p++;
      }
   }
   printf("\n");
}

static const char *
stage_name(GLenum stage)
{
   switch (stage) {
   case GL_VERTEX_SHADER: return "vertex";
   case GL_FRAGMENT_SHADER: return "fragment";
   case GL_COMPUTE_SHADER: return "compute";
   default: return "other";
   }
}

static GLuint draw_fbo;

/* Binds one zeroed buffer to every binding of a buffer target. */
static void
bind_buffer_everywhere(GLenum target, GLenum max_bindings, GLuint buf)
{
   GLint n = 0;
   glGetIntegerv(max_bindings, &n);
   for (GLint i = 0; i < n; i++)
      glBindBufferBase(target, i, buf);
}

/* The render target of the draws, and buffers behind every uniform block,
 * storage block and atomic counter binding: the files do not say what to
 * bind, and a draw or dispatch with nothing bound there is undefined. */
static void
setup_target(void)
{
   static const char zeroes[65536];
   GLuint buf;
   glGenBuffers(1, &buf);
   glBindBuffer(GL_COPY_WRITE_BUFFER, buf);
   glBufferData(GL_COPY_WRITE_BUFFER, sizeof(zeroes), zeroes, GL_STATIC_DRAW);
   bind_buffer_everywhere(GL_UNIFORM_BUFFER, GL_MAX_UNIFORM_BUFFER_BINDINGS,
                          buf);
   if (es_major * 10 + es_minor >= 31) {
      bind_buffer_everywhere(GL_SHADER_STORAGE_BUFFER,
                             GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS, buf);
      bind_buffer_everywhere(GL_ATOMIC_COUNTER_BUFFER,
                             GL_MAX_ATOMIC_COUNTER_BUFFER_BINDINGS, buf);
   }

   GLuint rb;
   glGenRenderbuffers(1, &rb);
   glBindRenderbuffer(GL_RENDERBUFFER, rb);
   glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 64, 64);
   glGenFramebuffers(1, &draw_fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, draw_fbo);
   glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                             GL_RENDERBUFFER, rb);
   glViewport(0, 0, 64, 64);
}

/* Returns 0 on success, prints SKIP/ERROR and returns 1 otherwise. */
static int
run_file(const char *path)
{
   char *text = read_file(path);
   if (!text) {
      printf("%s\tSKIP\tunreadable\n", path);
      return 1;
   }

   struct stage_src stages[MAX_STAGES];
   unsigned nr_stages = 0;
   bool sso = false, es = false, in_require = false;
   int version = 0;

   /* A line starting with '[' starts a section; the previous section's body
    * ends at the newline before it, which is cut in place. */
   for (char *line = text; line && *line;) {
      char *eol = strchr(line, '\n');
      size_t len = eol ? (size_t)(eol - line) : strlen(line);
      char buf[256];
      snprintf(buf, sizeof(buf), "%.*s", (int)(len < 255 ? len : 255), line);

      if (line[0] == '[') {
         if (line > text)
            line[-1] = 0;

         in_require = !strncmp(buf, "[require]", 9);
         if (!strncmp(buf, "[test]", 6))
            break;

         if (!strncmp(buf, "[vertex shader]", 15) ||
             !strncmp(buf, "[fragment shader]", 17) ||
             !strncmp(buf, "[compute shader]", 16)) {
            if (nr_stages == MAX_STAGES)
               break;
            stages[nr_stages].stage =
               buf[1] == 'v' ? GL_VERTEX_SHADER
               : buf[1] == 'f' ? GL_FRAGMENT_SHADER : GL_COMPUTE_SHADER;
            stages[nr_stages].src = eol ? eol + 1 : line + len;
            nr_stages++;
         } else if (strstr(buf, "shader")) {
            printf("%s\tSKIP\tstage %s\n", path, buf);
            free(text);
            return 1;
         }
      } else if (in_require) {
         int maj, min;
         if (sscanf(buf, "GLSL ES >= %d.%d", &maj, &min) == 2) {
            es = true;
            version = maj * 100 + min;
         } else if (!strncmp(buf, "SSO ENABLED", 11)) {
            sso = true;
         }
      }
      line = eol ? eol + 1 : NULL;
   }

   if (!es || nr_stages == 0) {
      printf("%s\tSKIP\t%s\n", path, es ? "no stage" : "not GLSL ES");
      free(text);
      return 1;
   }
   if (version > es_major * 100 + es_minor * 10) {
      printf("%s\tSKIP\tGLSL ES %d\n", path, version);
      free(text);
      return 1;
   }

   nr_msgs = 0;
   uint64_t t0 = now_ns();

   GLuint progs[MAX_STAGES];
   unsigned nr_progs = sso ? nr_stages : 1;
   bool has_compute = false;
   int failed = 0;

   for (unsigned p = 0; p < nr_progs && !failed; p++) {
      progs[p] = glCreateProgram();
      if (sso)
         glProgramParameteri(progs[p], GL_PROGRAM_SEPARABLE, GL_TRUE);

      for (unsigned s = sso ? p : 0; s < (sso ? p + 1 : nr_stages); s++) {
         GLuint sh = glCreateShader(stages[s].stage);
         const char *src = stages[s].src;
         glShaderSource(sh, 1, &src, NULL);
         glCompileShader(sh);
         GLint ok;
         glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
         if (!ok) {
            char log[512];
            glGetShaderInfoLog(sh, sizeof(log), NULL, log);
            for (char *c = log; *c; c++)
               *c = *c == '\n' || *c == '\t' ? ' ' : *c;
            printf("%s\tERROR\t%s compile: %s\n", path,
                   stage_name(stages[s].stage), log);
            failed = 1;
            break;
         }
         if (stages[s].stage == GL_COMPUTE_SHADER)
            has_compute = true;
         glAttachShader(progs[p], sh);
         glDeleteShader(sh);
      }
      if (failed)
         break;

      glLinkProgram(progs[p]);
      GLint ok;
      glGetProgramiv(progs[p], GL_LINK_STATUS, &ok);
      if (!ok) {
         char log[512];
         glGetProgramInfoLog(progs[p], sizeof(log), NULL, log);
         for (char *c = log; *c; c++)
            *c = *c == '\n' || *c == '\t' ? ' ' : *c;
         printf("%s\tERROR\tlink: %s\n", path, log);
         failed = 1;
      }
   }

   uint64_t t1 = now_ns();
   unsigned link_msgs = nr_msgs;

   /* Use the program once, for drivers (or stages) that compile on first
    * use. */
   if (!failed && !sso) {
      glUseProgram(progs[0]);
      if (has_compute) {
         glDispatchCompute(1, 1, 1);
      } else {
         glBindFramebuffer(GL_FRAMEBUFFER, draw_fbo);
         glDrawArrays(GL_TRIANGLES, 0, 3);
      }
      glUseProgram(0);
   }
   glFlush();
   uint64_t t2 = now_ns();

   if (!failed) {
      /* The link's statistics, or the draw's when the link gave none. */
      unsigned last = link_msgs ? link_msgs : nr_msgs;
      for (unsigned i = 0; i < last; i++)
         print_stats(path, msgs[i]);
      printf("%s\tTIME\t%llu\t%llu\n", path,
             (unsigned long long)(t1 - t0), (unsigned long long)(t2 - t1));
   }

   for (unsigned p = 0; p < nr_progs; p++)
      glDeleteProgram(progs[p]);

   free(text);
   fflush(stdout);
   return failed;
}

/* Runs files[first..count) in this process; *done counts the files
 * finished. */
static void
run_batch(char **files, unsigned first, unsigned count, volatile int *done)
{
   struct pgl_egl egl;
   if (!pgl_egl_init(&egl, es_major, es_minor, debug_cb, NULL)) {
      fprintf(stderr, "pan-shaderdb: no GLES %d.%d context\n", es_major,
              es_minor);
      exit(2);
   }
   setup_target();

   for (unsigned i = first; i < count && i < first + BATCH; i++) {
      run_file(files[i]);
      *done = (int)(i + 1);
   }

   pgl_egl_finish(&egl);
}

int
main(int argc, char **argv)
{
   int argi = 1;

   if (argi + 1 < argc && !strcmp(argv[argi], "--es")) {
      if (sscanf(argv[argi + 1], "%d.%d", &es_major, &es_minor) != 2)
         return 2;
      argi += 2;
   }
   if (argi >= argc) {
      fprintf(stderr, "usage: pan-shaderdb [--es MAJOR.MINOR] "
                      "FILE.shader_test...\n");
      return 2;
   }

   /* A program found in the on-disk shader cache is not compiled, so it
    * reports no statistics. */
   setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);

   char **files = &argv[argi];
   unsigned count = (unsigned)(argc - argi);
   volatile int *done = mmap(NULL, sizeof(int), PROT_READ | PROT_WRITE,
                             MAP_SHARED | MAP_ANONYMOUS, -1, 0);
   if (done == MAP_FAILED)
      return 1;

   unsigned next = 0;
   while (next < count) {
      *done = (int)next;
      fflush(stdout);

      pid_t pid = fork();
      if (pid == 0) {
         run_batch(files, next, count, done);
         fflush(stdout);
         _exit(0);
      }

      int st;
      if (pid < 0 || waitpid(pid, &st, 0) < 0)
         return 1;

      if (WIFEXITED(st) && WEXITSTATUS(st) == 2)
         return 1;

      if (!WIFEXITED(st) || WEXITSTATUS(st)) {
         unsigned crashed = (unsigned)*done;
         printf("%s\tCRASH\t%s\n", files[crashed],
                WIFSIGNALED(st) ? strsignal(WTERMSIG(st)) : "exit");
         fflush(stdout);
         next = crashed + 1;
      } else {
         next = (unsigned)*done;
      }
   }

   return 0;
}
