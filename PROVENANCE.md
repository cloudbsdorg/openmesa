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

### The statement about the forbidden paths

No forbidden path was opened, listed, grepped or fetched.  In particular this
work did not open, list, grep or fetch: `$CLEANROOM_ROOT/sass-dirty`,
`$CLEANROOM_ROOT/sass-spec`, any NVIDIA tool, header,
library or disassembly, Mesa's nvdisasm tests, or any other description of
SASS encodings on disk or online.  The only encoding source used is the frozen
specification revision r2 named above, and the encoding in the code is the
word of its vectors (T130) and the field table of SPEC.md 3.2.  The r1 copy
was read as the frozen spec before the manager replaced it with r2; it is not
used now.
