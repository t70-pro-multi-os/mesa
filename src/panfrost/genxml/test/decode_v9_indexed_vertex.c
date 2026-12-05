/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

/*
 * Decode a hand-made v9 Indexed vertex job chain with pandecode and check
 * the dump: every section of the job is printed, the pointers it holds are
 * followed, the chain goes on to the next job, and nothing is reported as a
 * decode error. A second chain puts a value in a reserved word and checks
 * that it is reported.
 *
 * Usage: pandecode_v9_indexed_vertex [output directory]
 *
 * With a directory the dumps and the stderr of the decoder are kept there:
 * <dir>/pandecode.dump.* and <dir>/stderr.log for the clean chain,
 * <dir>/reserved/ for the chain with the reserved word set. Without one they
 * go to a temporary directory that is removed at the end.
 */

#include <fcntl.h>
#include <glob.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "genxml/gen_macros.h"
#include "wrap.h"

#define GPU_ID     ((uint64_t)0x9093 << 16)
#define MEM_SIZE   (64 * 1024)
#define MEM_VA     0x10000000ull

/* Offsets of the descriptors in the buffer. */
#define OFF_JOB         0x0000
#define OFF_WRITE_JOB   0x0200
#define OFF_TILER_CTX   0x0400
#define OFF_TILER_HEAP  0x0600
#define OFF_DEPTH       0x0700
#define OFF_SHADER_POS  0x0800
#define OFF_SHADER_VAR  0x0840
#define OFF_SHADER_FRAG 0x0880
#define OFF_BINARY_POS  0x0900
#define OFF_BINARY_VAR  0x0980
#define OFF_BINARY_FRAG 0x0a00
#define OFF_RES_TABLE   0x0b00
#define OFF_RES_DESCS   0x0b40
#define OFF_FAU         0x0c00
#define OFF_INDICES     0x0d00
#define OFF_WRITE_DST   0x0e00
#define OFF_VARYINGS    0x1000
#define OFF_HEAP_MEM    0x4000

#define TEST_VERTEX_COUNT   4u
#define TEST_INSTANCE_COUNT 1u
#define TEST_INDEX_COUNT    6u
#define TEST_VARYING_STRIDE 32u
#define TEST_RESERVED_WORD  20u
#define TEST_RESERVED_VALUE 0x12345678u

static unsigned failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL: " __VA_ARGS__);                                \
         fprintf(stderr, "\n");                                                \
         failures++;                                                           \
      }                                                                        \
   } while (0)

static void
pack_shader(uint8_t *mem, unsigned off, unsigned binary_off,
            enum mali_shader_stage stage)
{
   pan_pack((struct mali_shader_program_packed *)(mem + off), SHADER_PROGRAM,
            cfg) {
      cfg.stage = stage;
      cfg.register_allocation = MALI_SHADER_REGISTER_ALLOCATION_32_PER_THREAD;
      cfg.binary = MEM_VA + binary_off;
   }
}

static void
build_chain(uint8_t *mem)
{
   memset(mem, 0, MEM_SIZE);

   void *job = mem + OFF_JOB;

   pan_section_pack(job, INDEXED_VERTEX_JOB, HEADER, cfg) {
      cfg.type = MALI_JOB_TYPE_INDEXED_VERTEX;
      cfg.index = 1;
      cfg.next = MEM_VA + OFF_WRITE_JOB;
   }

   pan_section_pack(job, INDEXED_VERTEX_JOB, PRIMITIVE, cfg) {
      cfg.draw_mode = MALI_DRAW_MODE_TRIANGLES;
      cfg.index_type = MALI_INDEX_TYPE_UINT16;
      cfg.index_count = TEST_INDEX_COUNT;
   }

   pan_section_pack(job, INDEXED_VERTEX_JOB, INSTANCE_COUNT, cfg)
      cfg.count = TEST_INSTANCE_COUNT;

   pan_section_pack(job, INDEXED_VERTEX_JOB, VERTEX_COUNT, cfg)
      cfg.count = TEST_VERTEX_COUNT;

   pan_section_pack(job, INDEXED_VERTEX_JOB, TILER, cfg)
      cfg.address = MEM_VA + OFF_TILER_CTX;

   pan_section_pack(job, INDEXED_VERTEX_JOB, SCISSOR, cfg) {
      cfg.scissor_maximum_x = 255;
      cfg.scissor_maximum_y = 127;
   }

   pan_section_pack(job, INDEXED_VERTEX_JOB, PRIMITIVE_SIZE, cfg)
      cfg.fixed_sized = 1.0f;

   pan_section_pack(job, INDEXED_VERTEX_JOB, INDICES, cfg)
      cfg.address = MEM_VA + OFF_INDICES;

   pan_section_pack(job, INDEXED_VERTEX_JOB, DRAW, cfg) {
      cfg.flags_1.sample_mask = 0xffff;
      cfg.vertex_array.pointer = MEM_VA + OFF_VARYINGS;
      cfg.vertex_array.vertex_packet_stride = TEST_VARYING_STRIDE;
      cfg.vertex_array.vertex_attribute_stride = TEST_VARYING_STRIDE;
      cfg.minimum_z = 0.0f;
      cfg.maximum_z = 1.0f;
      cfg.depth_stencil = MEM_VA + OFF_DEPTH;
      cfg.shader.shader = MEM_VA + OFF_SHADER_FRAG;
      cfg.shader.fau = MEM_VA + OFF_FAU;
      cfg.shader.fau_count = 2;
   }

   pan_section_pack(job, INDEXED_VERTEX_JOB, POSITION, cfg) {
      cfg.shader = MEM_VA + OFF_SHADER_POS;
      cfg.resources = (MEM_VA + OFF_RES_TABLE) | 1;
   }

   pan_section_pack(job, INDEXED_VERTEX_JOB, VARYING, cfg)
      cfg.shader = MEM_VA + OFF_SHADER_VAR;

   pan_section_pack(mem + OFF_WRITE_JOB, WRITE_VALUE_JOB, HEADER, cfg) {
      cfg.type = MALI_JOB_TYPE_WRITE_VALUE;
      cfg.index = 2;
      cfg.dependency_1 = 1;
   }

   pan_section_pack(mem + OFF_WRITE_JOB, WRITE_VALUE_JOB, PAYLOAD, cfg) {
      cfg.type = MALI_WRITE_VALUE_TYPE_IMMEDIATE_32;
      cfg.address = MEM_VA + OFF_WRITE_DST;
   }

   pan_pack((struct mali_tiler_context_packed *)(mem + OFF_TILER_CTX),
            TILER_CONTEXT, cfg) {
      cfg.hierarchy_mask = 0x28;
      cfg.fb_width = 256;
      cfg.fb_height = 128;
      cfg.heap = MEM_VA + OFF_TILER_HEAP;
   }

   pan_pack((struct mali_tiler_heap_packed *)(mem + OFF_TILER_HEAP),
            TILER_HEAP, cfg) {
      cfg.size = 0x1000;
      cfg.base = MEM_VA + OFF_HEAP_MEM;
      cfg.bottom = MEM_VA + OFF_HEAP_MEM;
      cfg.top = MEM_VA + OFF_HEAP_MEM + 0x1000;
   }

   pan_pack((struct mali_depth_stencil_packed *)(mem + OFF_DEPTH),
            DEPTH_STENCIL, cfg) {
      cfg.depth_function = MALI_FUNC_ALWAYS;
   }

   pack_shader(mem, OFF_SHADER_POS, OFF_BINARY_POS, MALI_SHADER_STAGE_VERTEX);
   pack_shader(mem, OFF_SHADER_VAR, OFF_BINARY_VAR, MALI_SHADER_STAGE_VERTEX);
   pack_shader(mem, OFF_SHADER_FRAG, OFF_BINARY_FRAG,
               MALI_SHADER_STAGE_FRAGMENT);

   /* One resource table entry holding one sampler descriptor. */
   pan_pack((struct mali_resource_packed *)(mem + OFF_RES_TABLE), RESOURCE,
            cfg) {
      cfg.address = MEM_VA + OFF_RES_DESCS;
      cfg.size = pan_size(SAMPLER);
   }

   pan_pack((struct mali_sampler_packed *)(mem + OFF_RES_DESCS), SAMPLER,
            cfg) {
      cfg.magnify_nearest = true;
      cfg.minify_nearest = true;
   }

   uint32_t *fau = (uint32_t *)(mem + OFF_FAU);
   for (unsigned i = 0; i < 4; ++i)
      fau[i] = 0x3f800000;

   uint16_t *indices = (uint16_t *)(mem + OFF_INDICES);
   static const uint16_t quad[TEST_INDEX_COUNT] = {0, 1, 2, 2, 1, 3};
   memcpy(indices, quad, sizeof(quad));
}

static char *
read_all(const char *path)
{
   FILE *f = fopen(path, "r");
   if (!f)
      return NULL;

   fseek(f, 0, SEEK_END);
   long len = ftell(f);
   fseek(f, 0, SEEK_SET);

   char *buf = malloc(len + 1);
   size_t got = fread(buf, 1, len, f);
   buf[got] = '\0';
   fclose(f);
   return buf;
}

static unsigned
count(const char *text, const char *needle)
{
   unsigned n = 0;
   for (const char *p = text; (p = strstr(p, needle)); p += strlen(needle))
      n++;
   return n;
}

static void
clear_outputs(const char *dir, bool remove_dir)
{
   char path[4096];
   glob_t files;

   snprintf(path, sizeof(path), "%s/pandecode.dump.*", dir);
   if (glob(path, 0, NULL, &files) == 0) {
      for (size_t i = 0; i < files.gl_pathc; ++i)
         unlink(files.gl_pathv[i]);
      globfree(&files);
   }

   snprintf(path, sizeof(path), "%s/stderr.log", dir);
   unlink(path);

   if (remove_dir)
      rmdir(dir);
}

/* Decode the chain at MEM_VA into <dir>, stderr into <dir>/stderr.log.
 * Returns the dump text and sets *err to the stderr text. */
static char *
decode(uint8_t *mem, const char *dir, char **err)
{
   char path[4096];

   clear_outputs(dir, false);

   snprintf(path, sizeof(path), "%s/pandecode.dump", dir);
   setenv("PANDECODE_DUMP_FILE", path, 1);

   snprintf(path, sizeof(path), "%s/stderr.log", dir);
   fflush(stderr);
   int saved = dup(STDERR_FILENO);
   int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
   dup2(fd, STDERR_FILENO);
   close(fd);

   struct pandecode_context *ctx = pandecode_create_context(false);
   pandecode_inject_mmap(ctx, MEM_VA, mem, MEM_SIZE, "hand-made job chain");
   pandecode_jc(ctx, MEM_VA + OFF_JOB, GPU_ID);
   pandecode_destroy_context(ctx);

   fflush(stderr);
   dup2(saved, STDERR_FILENO);
   close(saved);

   *err = read_all(path);
   if (!*err)
      *err = strdup("");

   /* One context, one frame: a single dump file. */
   snprintf(path, sizeof(path), "%s/pandecode.dump.*", dir);
   glob_t files;
   char *text = NULL;
   if (glob(path, 0, NULL, &files) == 0) {
      if (files.gl_pathc == 1)
         text = read_all(files.gl_pathv[0]);
      globfree(&files);
   }

   return text ? text : strdup("");
}

static void
check_no_decode_errors(const char *dump, const char *err, const char *what)
{
   /* Messages pandecode prints for decode errors, in the dump or on stderr. */
   CHECK(!strstr(dump, "// XXX:"), "%s: decode error in the dump", what);
   CHECK(!strstr(dump, "invalid FBD tag"), "%s: invalid FBD tag", what);
   CHECK(!strstr(dump, "XXX: INVALID"), "%s: invalid enum value", what);
   CHECK(!strstr(err, "Access to unknown memory"),
         "%s: access to unknown memory", what);
   CHECK(!strstr(err, "Incomplete job"), "%s: incomplete job", what);
}

int
main(int argc, char **argv)
{
   char dir[4096], reserved_dir[4096];
   bool keep = argc > 1;

   if (keep) {
      snprintf(dir, sizeof(dir), "%s", argv[1]);
      mkdir(dir, 0755);
   } else {
      const char *tmp = getenv("TMPDIR");
      snprintf(dir, sizeof(dir), "%s/pandecode-v9-idvs-XXXXXX",
               tmp ? tmp : "/tmp");
      if (!mkdtemp(dir)) {
         perror("mkdtemp");
         return 1;
      }
   }
   snprintf(reserved_dir, sizeof(reserved_dir), "%s/reserved", dir);
   mkdir(reserved_dir, 0755);

   /* pandecode write-protects what it reads, so the chain lives in its own
    * pages. */
   uint8_t *mem = mmap(NULL, MEM_SIZE, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
   if (mem == MAP_FAILED) {
      perror("mmap");
      return 1;
   }

   /* The clean chain. */
   build_chain(mem);
   char *err;
   char *dump = decode(mem, dir, &err);
   CHECK(*dump, "clean chain: no dump written");

   check_no_decode_errors(dump, err, "clean chain");
   CHECK(!strstr(err, "Invalid field"), "clean chain: non-zero unknown bits");
   CHECK(!strstr(dump, "reserved word"), "clean chain: reserved word reported");

   CHECK(count(dump, "Type: Indexed vertex") == 1,
         "the Indexed vertex job header is not decoded once");
   CHECK(strstr(dump, "Type: Write value"),
         "the chain does not go on after the Indexed vertex job");

   static const char *const sections[] = {
      "Primitive:\n", "Instance count:\n", "Vertex count:\n", "Tiler:\n",
      "Scissor:\n", "Primitive Size:\n", "Indices:\n", "Tiler Context @",
      "Tiler Heap:\n", "Depth/stencil", "Draw:\n", "Position:\n",
      "Varying:\n", "Resources resource table @", "Sampler @", "FAU @",
   };
   for (unsigned i = 0; i < ARRAY_SIZE(sections); ++i)
      CHECK(strstr(dump, sections[i]), "section \"%s\" not in the dump",
            sections[i]);

   CHECK(count(dump, "Shader @") == 3,
         "%u shader descriptors decoded instead of 3",
         count(dump, "Shader @"));

   char line[128];
   snprintf(line, sizeof(line), "Vertex count:\n  Count: 0x%x\n",
            TEST_VERTEX_COUNT);
   CHECK(strstr(dump, line), "vertex count %u not in the dump",
         TEST_VERTEX_COUNT);
   snprintf(line, sizeof(line), "Index count: 0x%x\n", TEST_INDEX_COUNT);
   CHECK(strstr(dump, line), "index count not in the dump");
   snprintf(line, sizeof(line), "Pointer: 0x%" PRIx64 "\n",
            (uint64_t)(MEM_VA + OFF_VARYINGS));
   CHECK(strstr(dump, line), "vertex array pointer not in the dump");
   snprintf(line, sizeof(line), "Address: 0x%" PRIx64 "\n",
            (uint64_t)(MEM_VA + OFF_INDICES));
   CHECK(strstr(dump, line), "index buffer address not in the dump");

   free(dump);
   free(err);

   /* The same chain with one reserved word set. */
   build_chain(mem);
   ((uint32_t *)(mem + OFF_JOB))[TEST_RESERVED_WORD] = TEST_RESERVED_VALUE;
   dump = decode(mem, reserved_dir, &err);
   CHECK(*dump, "reserved word chain: no dump written");

   check_no_decode_errors(dump, err, "reserved word chain");
   snprintf(line, sizeof(line), "// warn: reserved word %u is 0x%08x\n",
            TEST_RESERVED_WORD, TEST_RESERVED_VALUE);
   CHECK(strstr(dump, line), "the reserved word is not shown in the dump");
   CHECK(strstr(err, "Invalid field of Indexed Vertex Job Reserved"),
         "the reserved word is not reported on stderr");
   CHECK(strstr(dump, "Type: Write value"),
         "reserved word chain: the chain does not go on");

   free(dump);
   free(err);
   munmap(mem, MEM_SIZE);

   if (!keep) {
      clear_outputs(reserved_dir, true);
      clear_outputs(dir, true);
   } else {
      printf("dumps kept in %s and %s\n", dir, reserved_dir);
   }

   if (failures) {
      fprintf(stderr, "%u check(s) failed\n", failures);
      return 1;
   }

   printf("v9 Indexed vertex job decoded without errors\n");
   return 0;
}
