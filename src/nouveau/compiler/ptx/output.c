/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * output.c: nvptx-compile (CloudBSD fork): the JSON description of the
 * kernels and the image libcuda loads.
 */

#include "output.h"
#include "report.h"

#include <stdbool.h>
#include <stdio.h>

void
nvptx_write_json(FILE *f, unsigned sm, const struct nvptx_kernel *k, unsigned nk)
{
   unsigned i, j;

   fprintf(f, "{\"schema_version\":%d,\"sm\":%u,", NVPTX_JSON_SCHEMA_VERSION,
           sm);
   fprintf(f,
           "\"abi\":{\"cbuf_index\":%d,\"nctaid_offset\":%d,\"ntid_offset\":%d,"
           "\"params_offset\":%d,\"max_param_bytes\":%d,"
           "\"const_cbuf_index\":%d,\"max_const_bytes\":%d},\"kernels\":[",
           PTX_CBUF_INDEX, PTX_CBUF_NCTAID, PTX_CBUF_NTID, PTX_CBUF_PARAMS,
           PTX_CBUF_MAX_PARAM_BYTES, PTX_CBUF_CONST_INDEX,
           PTX_CBUF_CONST_MAX_BYTES);
   for (i = 0; i < nk; i++) {
      fprintf(f, "%s{\"name\":", i ? "," : "");
      json_string(f, k[i].name);
      fprintf(f,
              ",\"code_bytes\":%u,\"gprs\":%u,\"shared_bytes\":%u,"
              "\"local_bytes\":%u,\"param_bytes\":%u,\"const_bytes\":%u,"
              "\"dynamic_shared\":{\"used\":%s,\"offset\":%u,\"align\":%u},"
              "\"params\":[",
              k[i].bin->code_size, k[i].gprs, k[i].shared, k[i].local,
              k[i].param_bytes, k[i].const_bytes,
              k[i].dyn.dynamic_shared ? "true" : "false",
              k[i].dyn.dynamic_shared_offset, k[i].dyn.dynamic_shared_align);
      for (j = 0; j < k[i].nparams; j++)
         fprintf(f, "%s{\"offset\":%llu,\"size\":%llu}", j ? "," : "",
                 (unsigned long long)k[i].params[j].offset,
                 (unsigned long long)k[i].params[j].size);
      fprintf(f, "]}");
   }
   fprintf(f, "]}\n");
}

void
nvptx_write_image(FILE *f, const struct nvptx_kernel *k, unsigned nk)
{
   unsigned i;
   bool has_const = false;

   /*
    * Version 2 is an image with constant data: each entry line ends with the
    * bytes of the data, which follow the code (ptx_launch.h).  A reader of
    * version 1 refuses it, so that no launch runs a table that it did not
    * bind.  An image without constant data stays version 1.
    */
   for (i = 0; i < nk; i++)
      has_const = has_const || k[i].const_bytes;

   fprintf(f, "NVPTXIMG %d\n", has_const ? 2 : 1);
   for (i = 0; i < nk; i++) {
      fprintf(f, "entry %s %u %u %u %u", k[i].name, k[i].bin->code_size,
              k[i].gprs, k[i].shared, k[i].local);
      if (has_const)
         fprintf(f, " %u", k[i].const_bytes);
      fputc('\n', f);
      fwrite(k[i].bin->code, 1, k[i].bin->code_size, f);
      fputc('\n', f);
      if (has_const) {
         fwrite(k[i].const_data, 1, k[i].const_bytes, f);
         fputc('\n', f);
      }
   }
   fprintf(f, "end\n");
}
