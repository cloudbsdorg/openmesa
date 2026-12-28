/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/cpasync.c: the NIR builder of libnvptx (CloudBSD fork): cp.async.
 *
 * PTX ISA (sm_80), cp.async.ca.shared.global [dst], [src], cp-size{, src-size}
 * and the same with .cg and a cp-size of 16: copy cp-size bytes (4, 8 or 16;
 * .cg only 16) from global memory to shared memory, without the thread
 * waiting.  With a src-size less than cp-size only src-size bytes are read
 * and the rest of the destination is zero; with the predicate form
 * (ignore-src) a true predicate reads nothing and writes zeros.  The bytes
 * arrive by cp.async.wait_group or wait_all, after the groups cp.async.
 * commit_group closes.
 *
 * The copy is built finished when the instruction is reached: a thread then
 * sees the bytes at once, which the ISA allows (the wait only says when they
 * are certainly there), and commit_group, wait_group and wait_all build to
 * nothing.  The source is read in words of four bytes, and a word that holds
 * no byte of src-size is not read at all.  The forms of the bulk copy, the
 * mbarrier and the cache hint are refused by name.
 */

#include "ptx_nir_insns.h"

/* The first target of cp.async (the PTX ISA: sm_80). */
#define PTX_NIR_SM_CP_ASYNC 80

/* The copy goes in words of four bytes: the destination of every size is aligned to its size. */
enum { CP_WORD_BYTES = 4, CP_MAX_BYTES = 16, CP_CG_BYTES = 16 };

/*
 * The modifiers cp.async takes.  .ca and .cg say which caches the line goes
 * through (.cg only the L2, with 16 bytes): a hint of the cache that changes
 * no value, so both build the same copy.  The same is said of .L2::64B, .L2::128B
 * and .L2::256B (PTX ISA 9.7.10.28.3.1: "treated as a performance hint only"), which are accepted;
 * the cache policy operand of .L2::cache_hint is not built and is refused by name.
 */
static const char *const copy_mods[] = { "async", "ca", "cg", "shared", "shared::cta", "global",
                                         "L2::64B", "L2::128B", "L2::256B" };

/* The mask of the bytes of a word that src-size covers: 0xff for each. */
nir_def *
ptx_nir_cp_zfill_mask(nir_builder *b, nir_def *src_size, unsigned word)
{
   nir_def *rest = nir_usub_sat(b, src_size, nir_imm_int(b, word * CP_WORD_BYTES));
   nir_def *valid = nir_umin(b, rest, nir_imm_int(b, CP_WORD_BYTES));
   nir_def *low = nir_iadd_imm(b, nir_ishl(b, nir_imm_int(b, 1), nir_ishl_imm(b, valid, 3)), -1);

   return nir_bcsel(b, nir_uge_imm(b, valid, CP_WORD_BYTES), nir_imm_int(b, -1), low);
}

static bool
is_copy_mod(const char *mod)
{
   for (unsigned i = 0; i < ARRAY_SIZE(copy_mods); i++) {
      if (!strcmp(mod, copy_mods[i]))
         return true;
   }
   return false;
}

/* commit_group, wait_group and wait_all: they build to nothing. */
static bool
is_group_op(const struct ptx_insn *insn)
{
   return insn->nmodifiers == 2 &&
          (!strcmp(insn->modifiers[1], "commit_group") || !strcmp(insn->modifiers[1], "wait_group") ||
           !strcmp(insn->modifiers[1], "wait_all"));
}

static bool
group_op_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   unsigned want = !strcmp(insn->modifiers[1], "wait_group") ? 1 : 0;

   if (want && insn->noperands == 1 && insn->operands[0].kind == PTX_OPERAND_IMM_INT &&
       insn->operands[0].imm < 0) {
      ptx_nir_fail(ctx, insn->line, "cp.async.wait_group takes a count that is not negative, not %lld",
                   (long long)insn->operands[0].imm);
      return false;
   }
   if (insn->noperands != want || (want && insn->operands[0].kind != PTX_OPERAND_IMM_INT)) {
      ptx_nir_fail(ctx, insn->line, "cp.async.%s takes %s", insn->modifiers[1],
                   want ? "one number: the groups that may stay in flight" : "no operand");
      return false;
   }
   return true;
}

/* The size of the copy, with the refusal of the forms that are not built. */
static bool
copy_form_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, unsigned *bytes)
{
   bool cg = ptx_nir_has_modifier(insn, "cg");

   for (unsigned i = 0; i < insn->nmodifiers; i++) {
      if (!is_copy_mod(insn->modifiers[i])) {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of cp.async is not supported yet: "
                      "only .ca or .cg, .shared and .global are built", insn->modifiers[i]);
         return false;
      }
   }
   if (cg == ptx_nir_has_modifier(insn, "ca") || !ptx_nir_has_modifier(insn, "global") ||
       !(ptx_nir_has_modifier(insn, "shared") || ptx_nir_has_modifier(insn, "shared::cta"))) {
      ptx_nir_fail(ctx, insn->line, "cp.async is cp.async.ca or .cg, then .shared and .global");
      return false;
   }
   if (insn->noperands < 3 || insn->noperands > 4 || insn->operands[0].kind != PTX_OPERAND_ADDRESS ||
       insn->operands[1].kind != PTX_OPERAND_ADDRESS || insn->operands[2].kind != PTX_OPERAND_IMM_INT) {
      ptx_nir_fail(ctx, insn->line, "cp.async takes [dst], [src], the size of the copy and "
                   "at most one of src-size and ignore-src");
      return false;
   }
   *bytes = (unsigned)insn->operands[2].imm;
   if (insn->operands[2].imm != 4 && insn->operands[2].imm != 8 && insn->operands[2].imm != CP_MAX_BYTES) {
      ptx_nir_fail(ctx, insn->line, "the size of cp.async is 4, 8 or 16 bytes, not %lld",
                   (long long)insn->operands[2].imm);
      return false;
   }
   if (cg && *bytes != CP_CG_BYTES) {
      ptx_nir_fail(ctx, insn->line, "cp.async.cg copies 16 bytes, not %u", *bytes);
      return false;
   }
   return true;
}

/*
 * The space an access reaches, from the kind of its address: false and a
 * refusal when it is another one.  An address made of addresses of different
 * spaces (MIXED) is refused for both sides, and so is a pointer loaded from
 * memory (UNKNOWN) as the source: "the space is unknown" is no permission.  A
 * pointer of no kind (a parameter, a plain register) is the space the
 * instruction names, which is what the instruction states; the source is
 * global memory, so a table, an initialized object and a .const symbol, which
 * are read from the constant buffer, are refused.
 */
static bool
address_space(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, const struct ptx_operand *addr,
              enum ptx_nir_space named, enum ptx_nir_space *space)
{
   struct ptx_nir_kval k = ptx_nir_kv(PTX_KIND_NONE, NULL);
   enum ptx_nir_space own = PTX_NIR_NSPACES;
   bool is_dst = named == PTX_NIR_SHARED;
   const char *name = addr->base && addr->base->name ? addr->base->name : "the address";

   if (addr->base && addr->base->kind == PTX_OPERAND_REG)
      k = ptx_nir_operand_kval(ctx, addr->base);
   if (k.kind == PTX_KIND_MIXED || (k.kind == PTX_KIND_UNKNOWN && !is_dst)) {
      ptx_nir_fail(ctx, insn->line, "cp.async %s %s through %s, an address of more than one space or a "
                   "pointer read from memory: the compiler does not know which memory it reaches",
                   is_dst ? "writes" : "reads", is_dst ? "shared memory" : "global memory", name);
      return false;
   }
   if (addr->base && addr->base->kind == PTX_OPERAND_SYMBOL)
      own = ptx_nir_operand_space(ctx, addr->base);
   else
      ptx_nir_kind_space(ctx, addr->base, &own);
   *space = named;
   if (own == PTX_NIR_NSPACES || own == named)
      return true;
   ptx_nir_fail(ctx, insn->line, "cp.async %s %s, but %s is constant data or points into another space",
                is_dst ? "writes" : "reads", is_dst ? "shared memory" : "global memory", name);
   return false;
}

/* The bytes src-size lets through, or NULL with a refusal: a number, or none when ignore-src is true. */
static nir_def *
source_size(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, unsigned bytes)
{
   struct ptx_nir_ty u32 = { 32, false, false, PTX_TYPE_U32 }, rty;
   nir_builder *b = &ctx->b;
   const struct ptx_operand *op = &insn->operands[3];
   nir_def *v;

   /* a number above the size is refused (equal is a copy of every byte); in a register it is cut to the size */
   if (op->kind == PTX_OPERAND_IMM_INT && (op->imm < 0 || op->imm > bytes)) {
      ptx_nir_fail(ctx, insn->line, op->imm < 0 ? "src-size %lld is negative"
                                                : "src-size %lld is larger than the %u bytes of the copy",
                   (long long)op->imm, bytes);
      return NULL;
   }
   if (op->kind == PTX_OPERAND_REG) {
      if (!ptx_nir_reg_ty(ctx, op->name, &rty, insn->line))
         return NULL;
      if (rty.type == PTX_TYPE_PRED) {
         v = ptx_nir_predicate_value(ctx, op, insn);
         return v ? nir_bcsel(b, v, nir_imm_int(b, 0), nir_imm_int(b, bytes)) : NULL;
      }
   }
   v = ptx_nir_operand_value(ctx, op, &u32, insn);
   return v ? nir_umin(b, v, nir_imm_int(b, bytes)) : NULL;
}

/* The address of an operand: a shared address may sit in a 32-bit register (the ISA), widened without sign. */
static nir_def *
cp_address(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, const struct ptx_operand *addr)
{
   const struct ptx_nir_reg *reg = addr->base && addr->base->kind == PTX_OPERAND_REG
                                      ? ptx_nir_find_reg(ctx, addr->base->name) : NULL;
   nir_def *base;

   if (!reg || reg->ty.bits != 32 || reg->ty.is_float)
      return ptx_nir_address_value(ctx, addr, insn);
   base = nir_u2u64(&ctx->b, nir_load_var(&ctx->b, reg->var));
   return addr->offset ? nir_iadd_imm(&ctx->b, base, addr->offset) : base;
}

/* The two sides of a copy: the addresses of its first word and the spaces they reach. */
struct cp_sides {
   nir_def *src, *dst;
   enum ptx_nir_space src_space, dst_space;
};

/* One word of the copy: read the source only when src-size reaches it, mask it, store it. */
static void
copy_word(struct ptx_nir_ctx *ctx, const struct cp_sides *s, nir_def *size, unsigned word)
{
   struct ptx_nir_ty u32 = { 32, false, false, PTX_TYPE_U32 };
   nir_builder *b = &ctx->b;
   nir_def *at = nir_imm_intN_t(b, word * CP_WORD_BYTES, 64);
   nir_variable *tmp = nir_local_variable_create(ctx->impl, glsl_uint_type(), "cp_word");
   nir_block *load = ptx_nir_new_block(ctx), *cont = ptx_nir_new_block(ctx);
   nir_def *value;

   nir_store_var(b, tmp, nir_imm_int(b, 0), 1);
   nir_goto_if(b, load, nir_ult(b, nir_imm_int(b, word * CP_WORD_BYTES), size), cont);
   ctx->block = load;
   b->cursor = nir_after_block(load);
   value = nir_load_deref(b, ptx_nir_deref_of_address(ctx, s->src_space, nir_iadd(b, s->src, at), &u32));
   nir_store_var(b, tmp, value, 1);
   nir_goto(b, cont);
   ctx->block = cont;
   b->cursor = nir_after_block(cont);
   value = nir_iand(b, nir_load_var(b, tmp), ptx_nir_cp_zfill_mask(b, size, word));
   nir_store_deref(b, ptx_nir_deref_of_address(ctx, s->dst_space, nir_iadd(b, s->dst, at), &u32), value, 1);
}

/* The copy of a form with no src-size: every word is read and stored whole. */
static void
copy_whole(struct ptx_nir_ctx *ctx, const struct cp_sides *s, unsigned words)
{
   struct ptx_nir_ty u32 = { 32, false, false, PTX_TYPE_U32 };
   nir_builder *b = &ctx->b;

   for (unsigned w = 0; w < words; w++) {
      nir_def *at = nir_imm_intN_t(b, w * CP_WORD_BYTES, 64);
      nir_def *value = nir_load_deref(b, ptx_nir_deref_of_address(ctx, s->src_space,
                                                                  nir_iadd(b, s->src, at), &u32));

      nir_store_deref(b, ptx_nir_deref_of_address(ctx, s->dst_space, nir_iadd(b, s->dst, at), &u32), value, 1);
   }
}

bool
ptx_nir_lower_cp(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct cp_sides s;
   nir_def *size = NULL;
   unsigned bytes;

   if (!ptx_nir_require_sm(ctx, insn->line, PTX_NIR_SM_CP_ASYNC, "cp.async"))
      return false;
   if (insn->nmodifiers == 0 || strcmp(insn->modifiers[0], "async")) {
      ptx_nir_fail(ctx, insn->line, "the instruction cp is not supported yet: only cp.async is built");
      return false;
   }
   if (is_group_op(insn))
      return group_op_ok(ctx, insn);
   if (!copy_form_ok(ctx, insn, &bytes) ||
       !address_space(ctx, insn, &insn->operands[0], PTX_NIR_SHARED, &s.dst_space) ||
       !address_space(ctx, insn, &insn->operands[1], PTX_NIR_GLOBAL, &s.src_space))
      return false;
   s.dst = cp_address(ctx, insn, &insn->operands[0]);
   s.src = cp_address(ctx, insn, &insn->operands[1]);
   if (!s.dst || !s.src || (insn->noperands == 4 && !(size = source_size(ctx, insn, bytes))))
      return false;
   for (unsigned w = 0; w < bytes / CP_WORD_BYTES; w++) {
      if (size)
         copy_word(ctx, &s, size, w);
   }
   if (!size)
      copy_whole(ctx, &s, bytes / CP_WORD_BYTES);
   return true;
}
