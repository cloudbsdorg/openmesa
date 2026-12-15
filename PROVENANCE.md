# Provenance of the clean-room work on the PTX front end (Track #2433)

This file records the sources consulted for each step of the clean-room
implementation of SASS encodings in the openmesa fork. The process is the
clean-room-reimplementation skill: the only source of the encodings is the
frozen specification, and no GPL or vendor source is read.

## Step 7, item 1: trap and brkpt

### The frozen specification, revision r2

The only source of the SASS encodings (the r1 copy was the frozen spec before
the manager replaced it with r2; it is not used any more).  `$CLEANROOM_ROOT`
stands for the clean-room store on the build host; the account name and the
host directory layout are not recorded here:

- `$CLEANROOM_ROOT/sass-spec-r2/SPEC.md` (read in full;
  sections 0, 1, 3, 8, 10 and 11 used for this item),
- `$CLEANROOM_ROOT/sass-spec-r2/TESTPLAN.md` (parts 1 to 5;
  T130, R9, S19 to S21, S27 and S28 used for this item),
- `$CLEANROOM_ROOT/sass-spec-r2/vectors.txt` (the 130
  vectors; T130 used),
- `$CLEANROOM_ROOT/sass-spec-r2/ANSWERS.md` (A-014 and
  A-015 answered Q-001),
- `$CLEANROOM_ROOT/sass-spec-r2/abi-names.txt`,
- `$CLEANROOM_ROOT/sass-spec-r2/QUESTIONS.md` (Q-001 is
  marked resolved there, with what was decided).

### Q-001, answered by A-014 and A-015

Q-001 asked whether a conditional trap in code that continues must stay inside
a convergence region.  A-014 and A-015 (r2) resolved it: the plain structured
if for a conditional trap, with no region and no tail when code follows the
trap, is the assembler's own shape, so the implementer's shape is accepted; an
extra branch to itself after a conditional trap that rejoins is allowed (S21
is now a property test); the convergence region is not required for a trap; it
belongs to a conditional brkpt that continues (S27) and to a call.

The decisions for this item:

- A conditional trap: the builder's plain guarded branch, the trap unguarded,
  and the tail kept.  S21's property test accepts the extra branch; the spec
  prefers none, and the plain-if shape is the assembler's.
- An unconditional trap: the BPT.TRAP followed by a branch to itself (S19).
- An unconditional brkpt: the BPT.TRAP followed by the code after it, with no
  tail (S20 and S28).
- A conditional brkpt that continues: refused with a diagnostic, because the
  assembler's convergence region (S27) is not implemented in this item and
  emitting another shape would be a sequence the spec does not give.  This is
  the item's recorded gap; the region is a follow-up.

### The PTX ISA document

Not consulted for this item.  The PTX form and semantics of `trap` and `brkpt`
are given in SPEC.md 3.1 and 3.2, and the builder's parser and the PTX
instruction table are the fork's own sources.

### The fork's sources (MIT), read or changed

- `src/compiler/nir/nir_intrinsics.py`: the new `trap_nv` intrinsic.
- `src/nouveau/compiler/nak/ir.rs`: `OpTrap`, its display, and its
  classification: not a branch (the branch after it is), side effect Barrier,
  never eliminated, no scoreboard, variable latency, not virtual, not fp64.
  The `Op::Trap` arms sit at the ends of the matches whose lists are cloned
  elsewhere in the file, so the pre-existing duplicated blocks keep the text
  the commit gate subtracts.
- `src/nouveau/compiler/nak/sm70_encode.rs`: the encoder of the BPT with the
  TRAP mode.
- `src/nouveau/compiler/nak/sm70.rs`: the trap's issue stall (5, 1 on 90).
- `src/nouveau/compiler/nak/sm120_instr_latencies.rs`,
  `sm75_instr_latencies.rs`, `sm80_instr_latencies.rs`,
  `sm30_instr_latencies.rs`: the trap's latency class.
- `src/nouveau/compiler/nak/opt_instr_sched_common.rs`: the trap's side-effect
  class.
- `src/nouveau/compiler/nak/calc_instr_deps.rs`: the trap is not followed by
  the blob's padding NOP, so the BPT and its branch are adjacent as in the
  spec's sequences (S19, S20, S28).
- `src/nouveau/compiler/nak/from_nir.rs`: the mapping of `trap_nv` to
  `OpTrap`; the three bar-register intrinsics extracted into
  `parse_bar_intrinsic`, which keeps `parse_intrinsic` under the gate's
  complexity band.
- `src/nouveau/compiler/ptx/middle/flow.c`: the lowering of `trap` and
  `brkpt`, the tail, the refusal of a conditional brkpt, and the dispatch.
- `src/nouveau/compiler/ptx/middle/body.c` and `lower.c` (read): how a block
  that ends is followed by an unreachable block, and the passes the builder
  runs.
- `src/nouveau/compiler/ptx/middle/operand.c` and `ptx_nir_private.h` (read):
  the form and modifier checks.
- `src/nouveau/compiler/ptx/tests/features/features_test.h`,
  `ptx_features_test.c`, `fixtures.c` (read): the feature test's helpers.
- `src/nouveau/compiler/ptx/tests/nvptx_compile_test.py` (read and changed):
  the compile test and its image parsing.
- `src/nouveau/compiler/ptx/meson.build`: the feature test's new file.

### The tests

- `src/nouveau/compiler/ptx/tests/features/trap.c` (new): 11 checks of the
  lowering (the trap and its tail, brkpt, brkpt in the middle, the constant
  guard, the run-time guard, a trap in the middle, four refusals of trap and
  brkpt, and the refusal of a conditional brkpt).
- `src/nouveau/compiler/ptx/tests/nvptx_compile_test.py`: the trap section
  (the BPT of T130 on 120 and 90, the guard bits, the tail, brkpt, the guarded
  trap of S21) and the refusal of a conditional brkpt (S27); the trap's
  dry-run line now says the opcode has a NIR lowering.

Red and green:

- Against `53dd317541e` (r1): the compile test's trap section failed (the
  builder refused "the instruction trap is not supported yet") with 166 passed
  and 5 failed, and the feature test did not compile (the intrinsic did not
  exist).  After the trap and the unconditional brkpt: the feature test 412
  passed, 0 failed; the compile test 181 passed, 0 failed.
- Against the staged plain guard (r2): the refusal of a conditional brkpt
  failed, the feature test 412 passed and 1 failed, the compile test 181
  passed and 1 failed (the guarded brkpt compiled).  After the refusal: the
  feature test 413 passed, 0 failed; the compile test 182 passed, 0 failed.

## Step 7, item 2: the asynchronous copy (cp.async)

### The frozen specification, revision r2

The same frozen specification as item 1; the parts used for this item:

- `$CLEANROOM_ROOT/sass-spec-r2/SPEC.md`: section 4 (the LDGSTS's fields, the
  families A, H and B, the size and level combinations, the zero fill, the
  valid-source predicate, the descriptor, the offsets and the read barrier),
  section 5 (the commit), section 6 (the wait), section 7 (the scoreboard 0
  bookkeeping) and section 11 (the implementation policy),
- `$CLEANROOM_ROOT/sass-spec-r2/TESTPLAN.md`: parts 1, 2 and 4 (the encode
  vectors and the refusals R1 to R16) and part 5 (the sequences S1 to S11 and
  S19 to S30),
- `$CLEANROOM_ROOT/sass-spec-r2/vectors.txt`: L001 to L118 (the LDGSTS), D119
  to D128 (the DEPBAR), G129 (the LDGDEPBAR) and T130,
- `$CLEANROOM_ROOT/sass-spec-r2/abi-names.txt`,
- `$CLEANROOM_ROOT/sass-spec-r2/ANSWERS.md` and
  `$CLEANROOM_ROOT/sass-spec-r2/QUESTIONS.md`: no question was open for this
  item.

### The decisions for this item

- The plain copy: cp.async.cg with 16 bytes and cp.async.ca with 4, 8 and 16
  bytes (SPEC.md 4.4); cg with 4 or 8 is refused (R1).  The offsets are
  folded into the address registers (SPEC.md 4.9), so the instruction's own
  offsets are zero.  The descriptor is the family's default pair, loaded by an
  ldc_nv from the constant-bank slot 0x118 (family A), 0x208 (90 to 99) or
  0x358 (100 and later) (SPEC.md 4.7 and 11 item 1); family A's bit 101 is
  clear for it.  The valid-source predicate is the always-true one (index 7,
  no invert).
- The commit: one LDGDEPBAR with the write barrier 0, no read barrier, the
  empty wait mask and the zero control bits, which is the word of SPEC.md 5.
- The wait: DEPBAR.LE on scoreboard 0, the count of wait_group clamped to 63
  (SPEC.md 6), and wait_all as a commit and a wait of 0.
- Scoreboard 0 is reserved in every function that emits a commit or a wait
  (SPEC.md 7); the other instructions take 1 to 5.  A function without one
  keeps the allocator as it was, so the earlier golden images are unchanged.
- The wait's own scoreboard is the DEPBAR's field and its wait mask is empty
  (SPEC.md 6).  The copy takes a read barrier on its address registers when a
  later instruction rewrites them (SPEC.md 4.9).
- Not implemented in this item, recorded as follow-ups: the zero fill (the
  source-size operand, SPEC.md 4.5 and S12 to S16), the ignore-source
  predicate (SPEC.md 4.6 and S13 and S17), the cache policy (SPEC.md 4.7 and
  S24 and S30), the L2 prefetch beyond the modifier's refusal, the padding of
  SPEC.md 4.9 (S23), and a guarded copy, commit or wait as the assembler
  writes it (SPEC.md 5 and 6).

### The PTX ISA document

Not consulted for this item.  The PTX form and semantics of cp.async, its
commit and its wait are given in SPEC.md 4 to 7, and the builder's parser and
instruction table are the fork's own sources.

### The fork's sources (MIT), read or changed

- `src/compiler/nir/nir_intrinsics.py`: the `cp_async_nv`,
  `cp_async_commit_nv` and `cp_async_wait_nv` intrinsics and their indices.
- `src/compiler/rust/nir.rs`: the accessors of those indices.
- `src/nouveau/compiler/nak/ir.rs`: `OpLdgsts`, `OpLdgdEpbar` and `OpDepbar`,
  their enums and display, and their classification: the copy a memory op
  with no destination, the commit a barrier, the wait a barrier with no
  scoreboard.
- `src/nouveau/compiler/nak/sm70_encode.rs`: the three encoders, their
  dispatch, and the predicate encoder's acceptance of the integers 1 and 0 as
  the always-true and never-true predicates (the builder's valid default is
  the integer 1).
- `src/nouveau/compiler/nak/sm70.rs`: the wait's issue stall (4).
- `src/nouveau/compiler/nak/sm120_instr_latencies.rs`,
  `sm75_instr_latencies.rs` and `sm80_instr_latencies.rs`: the three ops'
  latency classes.
- `src/nouveau/compiler/nak/opt_instr_sched_common.rs`: their side-effect
  classes and variable-latency estimates.
- `src/nouveau/compiler/nak/calc_instr_deps.rs`: scoreboard 0 reserved in the
  functions that emit a commit or a wait, the commit's fixed write barrier 0
  and zero delay, and the wait's empty wait mask.
- `src/nouveau/compiler/nak/from_nir.rs`: the mappings of the three
  intrinsics to the three ops.
- `src/nouveau/compiler/ptx/middle/mem.c`: `ptx_nir_lower_cp_async`, the
  plain copy, the commit, the wait and wait_all, and the default descriptor's
  ldc_nv.
- `src/nouveau/compiler/ptx/middle/flow.c` and `ptx_nir_private.h`: the
  dispatch of `cp` and the prototype.
- `src/nouveau/compiler/ptx/middle/operand.c` (read): the address value.
- `src/nouveau/compiler/ptx/tests/features/features_test.h`,
  `ptx_features_test.c` and `fixtures.c` (read): the feature test's helpers.
- `src/nouveau/compiler/ptx/tests/nvptx_compile_test.py` (read and changed):
  the compile test and its image parsing.
- `src/nouveau/compiler/ptx/meson.build`: the feature test's new file.

### The tests

- `src/nouveau/compiler/ptx/tests/features/cp_async.c` (new): 17 checks of the
  lowering (the copy's intrinsic and its indices, the ca level, the commit and
  the wait, wait_all, the clamp, and three refusals).
- `src/nouveau/compiler/ptx/tests/nvptx_compile_test.py`: the asynchronous
  copy section (the LDGSTS on 120, 90 and 80, the ca sizes, the commit's
  word, the wait's fields, the order and five wait_group values) and its
  refusals.

Red and green:

- Against `0dc41838718` (item 1): the compile test's asynchronous copy section
  failed with 182 passed and 15 failed (the builder said "the instruction cp
  is not supported yet"), and the feature test did not compile (the intrinsic
  did not exist).  After this item: the compile test 238 passed, 0 failed;
  the feature test 430 passed, 0 failed.

### The statement about the forbidden paths

No forbidden path was opened, listed, grepped or fetched.  In particular this
work did not open, list, grep or fetch: `$CLEANROOM_ROOT/sass-dirty`,
`$CLEANROOM_ROOT/sass-spec`, any NVIDIA tool, header,
library or disassembly, Mesa's nvdisasm tests, or any other description of
SASS encodings on disk or online.  The only encoding source used is the frozen
specification revision r2 named above, and the encoding in the code is the
word of its vectors (T130 for the trap; L001 to L118, D119 to D128 and G129
for the copy and its group ops) and the field tables of SPEC.md 3.2, 4.2, 4.3,
5 and 6.  The r1 copy was read as the frozen spec before the manager replaced
it with r2; it is not used now.
