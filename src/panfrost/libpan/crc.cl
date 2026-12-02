/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#include "compiler/libcl/libcl.h"
#include "genxml/gen_macros.h"

#if PAN_ARCH == 9
/* Point the fragment job of a render pass at one of its two framebuffer
 * descriptors, depending on the validity word of the CRC buffer of its CRC
 * render target (non-zero: the CRCs match the image):
 *
 *  - read_fbd reads the CRCs, and leaves out the tiles whose CRC didn't
 *    change;
 *  - invalid_fbd reads none: it writes every tile and its CRC when the
 *    render pass covers the whole image, and has no CRC otherwise.
 *
 * When the render pass covers the whole image, the fragment job leaves a CRC
 * that matches the image for every tile, whichever descriptor it gets: the
 * CRCs are valid from then on. Nothing else reads the validity word before
 * the fragment job is done, the job chains of a device run one after the
 * other.
 *
 * The framebuffer pointer is rewritten every time: the batch can be submitted
 * again. */
KERNEL(1)
panlib_jm_crc_select_fbd(global uint32_t *crc_valid, global uint8_t *frag_job,
                         uint64_t read_fbd, uint64_t invalid_fbd,
                         uint32_t covers_image)
{
   global struct mali_fragment_job_payload_packed *payload =
      (global struct mali_fragment_job_payload_packed *)(
         frag_job + pan_section_offset(FRAGMENT_JOB, PAYLOAD));

   pan_unpack(payload, FRAGMENT_JOB_PAYLOAD, unpacked_payload);
   pan_pack(payload, FRAGMENT_JOB_PAYLOAD, cfg) {
      memcpy(&cfg, &unpacked_payload, sizeof(cfg));
      cfg.framebuffer = *crc_valid ? read_fbd : invalid_fbd;
   }

   if (covers_image)
      *crc_valid = 1;
}
#endif
