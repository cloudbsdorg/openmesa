/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include "ptx_nir_insns.h"
#include "util/set.h"

/*
 * CloudBSD fork: an access with no state space through a pointer of no known origin takes the global space (the launch passes global
 * pointers), and the program is told so: the instructions are counted, each once, and the compiler says how many on its standard error
 * (a pointer to shared or local memory that came by a way the builder does not follow would be accessed wrongly, with no other word).
 */
static struct set *assumed_global;

void
ptx_nir_note_assumed_global(const struct ptx_insn *insn)
{
   if (!assumed_global)
      assumed_global = _mesa_pointer_set_create(NULL);
   if (assumed_global)
      _mesa_set_add(assumed_global, insn);
}

unsigned
ptx_nir_assumed_global_count(void)
{
   return assumed_global ? assumed_global->entries : 0;
}

/* Forget the instructions counted: the count belongs to one compile (nvptx-compile compiles one module, then a new one starts at zero). */
void
ptx_nir_assumed_global_reset(void)
{
   if (assumed_global)
      _mesa_set_destroy(assumed_global, NULL);
   assumed_global = NULL;
}
