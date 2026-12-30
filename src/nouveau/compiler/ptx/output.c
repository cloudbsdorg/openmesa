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

static void
write_json_module(FILE *f, const struct module_data *md)
{
   unsigned i;

   fprintf(f, "\"module_data\":{\"bytes\":%llu,\"align\":%u,\"vars\":[",
           (unsigned long long)md->bytes, md->align);
   for (i = 0; i < md->nvars; i++) {
      fprintf(f, "%s{\"name\":", i ? "," : "");
      json_string(f, md->vars[i].name);
      fprintf(f, ",\"offset\":%llu,\"size\":%llu,\"initialized\":%s}",
              (unsigned long long)md->vars[i].offset,
              (unsigned long long)md->vars[i].size,
              md->vars[i].init ? "true" : "false");
   }
   fprintf(f, "],\"relocs\":[");
   for (i = 0; i < md->nrelocs; i++) {
      fprintf(f, "%s{\"var\":", i ? "," : "");
      json_string(f, md->vars[md->relocs[i].var].name);
      fprintf(f, ",\"at\":%llu}", (unsigned long long)md->relocs[i].at);
   }
   fprintf(f, "]},");
}

void
nvptx_write_json(FILE *f, unsigned sm, const struct nvptx_kernel *k, unsigned nk,
                 const struct module_data *md)
{
   unsigned i, j;

   fprintf(f, "{\"schema_version\":%d,\"sm\":%u,", NVPTX_JSON_SCHEMA_VERSION,
           sm);
   fprintf(f,
           "\"abi\":{\"cbuf_index\":%d,\"nctaid_offset\":%d,\"ntid_offset\":%d,"
           "\"params_offset\":%d,\"max_param_bytes\":%d,"
           "\"const_cbuf_index\":%d,\"max_const_bytes\":%d,"
           "\"moddata_offset\":%d,\"moddata_max_bytes\":%u,"
           "\"moddata_max_vars\":%u,\"moddata_max_align\":%u,"
           "\"moddata_max_name\":%u,\"moddata_max_init_bytes\":%u},",
           PTX_CBUF_INDEX, PTX_CBUF_NCTAID, PTX_CBUF_NTID, PTX_CBUF_PARAMS,
           PTX_CBUF_MAX_PARAM_BYTES, PTX_CBUF_CONST_INDEX,
           PTX_CBUF_CONST_MAX_BYTES, PTX_CBUF_MODDATA, PTX_MODDATA_MAX_BYTES,
           PTX_MODDATA_MAX_VARS, PTX_MODDATA_MAX_ALIGN,
           PTX_MODDATA_NAME_MAX, PTX_MODDATA_MAX_INIT_BYTES);
   write_json_module(f, md);
   fprintf(f, "\"kernels\":[");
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
nvptx_write_image(FILE *f, const struct nvptx_kernel *k, unsigned nk,
                  const struct module_data *md)
{
   unsigned i;
   bool v2 = md->nvars != 0;

   /*
    * Version 2 is an image with data: each entry line ends with the bytes of
    * the constant data, which follow the code, and the lines "module" and
    * "var" (before the first entry) describe the module data region
    * (ptx_launch.h; nvptx-compile(1) has the grammar).  A reader of
    * version 1 refuses it, so that no launch runs a table or an object that
    * it did not place.  An image without data stays version 1.
    */
   for (i = 0; i < nk; i++)
      v2 = v2 || k[i].const_bytes;

   fprintf(f, "NVPTXIMG %d\n", v2 ? 2 : 1);
   if (md->nvars) {
      fprintf(f, "module %llu %u %u", (unsigned long long)md->bytes,
              md->align, md->nvars);
      if (md->nrelocs)
         fprintf(f, " %u", md->nrelocs);
      fputc('\n', f);
      for (i = 0; i < md->nvars; i++) {
         const struct ptx_nir_modvar *v = &md->vars[i];

         fprintf(f, "var %s %llu %llu %llu\n", v->name,
                 (unsigned long long)v->offset, (unsigned long long)v->size,
                 (unsigned long long)(v->init ? v->size : 0));
         if (v->init) {
            fwrite(v->init, 1, v->size, f);
            fputc('\n', f);
         }
      }
      for (i = 0; i < md->nrelocs; i++)
         fprintf(f, "reloc %s %llu\n", md->vars[md->relocs[i].var].name,
                 (unsigned long long)md->relocs[i].at);
   }
   for (i = 0; i < nk; i++) {
      fprintf(f, "entry %s %u %u %u %u", k[i].name, k[i].bin->code_size,
              k[i].gprs, k[i].shared, k[i].local);
      if (v2)
         fprintf(f, " %u", k[i].const_bytes);
      fputc('\n', f);
      fwrite(k[i].bin->code, 1, k[i].bin->code_size, f);
      fputc('\n', f);
      if (v2) {
         fwrite(k[i].const_data, 1, k[i].const_bytes, f);
         fputc('\n', f);
      }
   }
   fprintf(f, "end\n");
}
