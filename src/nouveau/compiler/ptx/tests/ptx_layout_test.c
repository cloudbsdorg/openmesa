/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_layout_test: ptx_launch.h and the layout functions of libnvptx
 * (CloudBSD fork, Track #2426).  The header is included alone, after
 * <stdint.h>: whoever fills the constant buffer of a launch needs nothing
 * else.
 */

#include <stdint.h>

#include "ptx_launch.h"

#include "ptx.h"
#include "ptx_test_util.h"

#include "util/ralloc.h"

static struct ptx_decl
decl(enum ptx_type type, unsigned count, unsigned align, bool unsized)
{
   struct ptx_decl d;

   memset(&d, 0, sizeof(d));
   d.type = type;
   d.count = count;
   d.align = align;
   d.unsized = unsized;
   d.name = "p";
   return d;
}

static void
test_geometry(void)
{
   struct ptx_decl ds[1];
   uint64_t size = 0;
   unsigned align = 0;
   const char *why = "";

   /* The ABI of constant buffer 0 as the launch fills it. */
   check(PTX_CBUF_INDEX == 0 && PTX_CBUF_NCTAID == 0x00 &&
            PTX_CBUF_NTID == 0x0c && PTX_CBUF_PARAMS == 0x20 &&
            PTX_CBUF_MAX_PARAM_BYTES == 32764,
         "cb0: nctaid 0x00, ntid 0x0c, params 0x20, 32764 bytes", "");
   check(PTX_CBUF_NCTAID + 12 == PTX_CBUF_NTID &&
            PTX_CBUF_NTID + 12 <= PTX_CBUF_PARAMS && PTX_CBUF_PARAMS % 16 == 0,
         "cb0: the three-word values do not overlap and the parameters are "
         "16-byte aligned", "");

   /* The sizes. */
   ds[0] = decl(PTX_TYPE_U32, 0, 0, false);
   check(ptx_decl_geometry(&ds[0], &size, &align, &why) && size == 4 &&
            align == 4, "a u32 takes 4 bytes at 4", "%llu %u",
         (unsigned long long)size, align);
   ds[0] = decl(PTX_TYPE_B8, 10, 16, false);
   check(ptx_decl_geometry(&ds[0], &size, &align, &why) && size == 10 &&
            align == 16, ".align 16 b8[10] takes 10 bytes at 16", "%llu %u",
         (unsigned long long)size, align);
   ds[0] = decl(PTX_TYPE_B128, 2, 0, false);
   check(ptx_decl_geometry(&ds[0], &size, &align, &why) && size == 32 &&
            align == 16, "a b128[2] takes 32 bytes", "%llu",
         (unsigned long long)size);
   ds[0] = decl(PTX_TYPE_PRED, 0, 0, false);
   check(!ptx_decl_geometry(&ds[0], &size, &align, &why) &&
            strstr(why, "no bytes"), "a pred has no size", "%s", why);
   ds[0] = decl(PTX_TYPE_NONE, 0, 0, false);
   check(!ptx_decl_geometry(&ds[0], &size, &align, NULL),
         "a declaration without a type has no size, and a NULL why is fine", "");
   ds[0] = decl(PTX_TYPE_B8, 0, 16, true);
   check(!ptx_decl_geometry(&ds[0], &size, &align, &why) &&
            strstr(why, "no size of its own"),
         "an array whose size is set at launch has no size here", "%s", why);

}

static void
test_layout(void)
{
   struct ptx_decl ds[8];
   struct ptx_param_slot slots[8];
   uint64_t total;
   char err[128];

   ds[0] = decl(PTX_TYPE_U8, 0, 0, false);
   ds[1] = decl(PTX_TYPE_U64, 0, 0, false);
   ds[2] = decl(PTX_TYPE_U32, 0, 0, false);
   ds[3] = decl(PTX_TYPE_B8, 24, 16, false);
   ds[4] = decl(PTX_TYPE_U16, 0, 0, false);
   check(ptx_param_layout(ds, 5, slots, &total, err, sizeof(err)) &&
            slots[0].offset == 0 && slots[1].offset == 8 &&
            slots[2].offset == 16 && slots[3].offset == 32 &&
            slots[4].offset == 56 && total == 58 && slots[3].size == 24 &&
            slots[3].align == 16,
         "mixed alignments land where the ISA puts them", "total %llu",
         (unsigned long long)total);
   check(ptx_param_layout(ds, 0, slots, &total, err, sizeof(err)) && total == 0,
         "no parameters take no bytes", "");

   ds[2] = decl(PTX_TYPE_PRED, 0, 0, false);
   err[0] = 0;
   check(!ptx_param_layout(ds, 5, slots, &total, err, sizeof(err)) &&
            strstr(err, "the parameter p has no layout: its type has no bytes"),
         "a parameter without bytes is refused with its name", "%s", err);
   ds[2] = decl(PTX_TYPE_U8, 0, 0, true);
   check(!ptx_param_layout(ds, 5, slots, &total, NULL, 0),
         "an unsized parameter is refused without an error buffer", "");
   err[0] = 0;
   check(!ptx_param_layout(ds, 5, slots, &total, err, 1) && err[0] == 0,
         "an error buffer of one byte is only the end", "");

}

int
main(void)
{
   test_geometry();
   test_layout();
   printf("%u checks passed, %u failed\n", ok_count, bad_count);
   return bad_count == 0 ? 0 : 1;
}
