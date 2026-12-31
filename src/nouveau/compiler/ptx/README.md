# libnvptx: the PTX front end of native CUDA

CloudBSD fork of Mesa.  This directory is ours; nothing here
comes from upstream Mesa.

## What it is

`libnvptx` reads a PTX module into a syntax tree.  It is the first part of
our native CUDA pipeline.

The work comes in slices.  Slice 1 is the parser: it reads a module, reports
the first error with its line and column, and prints the tree back as
canonical PTX text.  Slice 2, this one, is the NIR builder: it turns the tree
into NIR.  Slice 3 is NAK and the tool nvptx-compile (see "Slice 3" below).

```
CUDA C --clang 23--> PTX text --libnvptx--> syntax tree --> NIR --> NAK
                                    slice 1        slice 2
```

## Files

| Path | What it is |
|---|---|
| `ptx.h` | the syntax tree, the parser, the printer and the layout functions (the API of slice 1) |
| `ptx_ops.h` | the instruction forms a module uses (included by `ptx.h`) |
| `ptx_nir.h` | the NIR builder: ptx_to_nir, ptx_to_nir_ex, ptx_nir_lower, ptx_to_nak_nir |
| `ptx_launch.h` | the ABI of the constant buffer of a launch (installed for libcuda) |
| `nvptx_compile.c` | the tool nvptx-compile: PTX in, NAK code or JSON out |
| `output.c`, `output.h` | the kernels the tool compiled and how it writes them: the NVPTXIMG image and the JSON |
| `targets.c`, `targets.h` | what the device must have for a module: the PTX target, and an encoding for each instruction |
| `report.c`, `report.h` | the reports of the tool: the JSON string and the dry run |
| `nvptx-compile.1` | the man page of the tool |
| `nvptx-compile.schema.json` | the JSON Schema of `nvptx-compile --json` |
| `nvptx-compile.dry.schema.json` | the JSON Schema of `nvptx-compile --dry --json` |
| `nvptx-compile.version.schema.json` | the JSON Schema of `nvptx-compile --version --json` |
| `build_info.py` | the commit and the changes of the tree that `nvptx-compile --version` reports, made at every build (the header `ptx_build_info.h`) |
| `meson.build` | the libraries libnvptx and libnvptx_nir, the tool and the tests |
| `frontend/ptx_lex.c` | the lexer: ptx_lex_init and ptx_lex_next |
| `frontend/lex_chars.c` | the lexer: errors, character classes, comments and white space |
| `frontend/lex_words.c` | the lexer: identifiers, dotted words and strings |
| `frontend/lex_number.c` | the lexer: integer and float literals |
| `frontend/ptx_lex_private.h` | what the files of the lexer share |
| `frontend/ptx_private.h` | the tokens and the lexer state, shared by the lexer, the printer and the parser |
| `frontend/parse_module.c` | the parser: the module and ptx_parse |
| `frontend/parse_directives.c` | the parser: .version, .target, .address_size, .file, .loc and the performance directives |
| `frontend/parse_declarations.c` | the parser: declarations and parameter lists |
| `frontend/parse_instructions.c` | the parser: operands and instructions |
| `frontend/parse_function.c` | the parser: statements, scopes and functions |
| `frontend/parse_regscope.c` | the registers of a function by block: a name declared again gets a name of its own |
| `frontend/parse_names.c` | the parser: the names of types, state spaces, special registers and linkages |
| `frontend/parse_core.c` | the parser: growing arrays, errors, limits and the token stream |
| `frontend/ptx_parse_private.h` | what the files of the parser share |
| `frontend/ptx_print.c` | the printer: a module back to canonical PTX text |
| `frontend/ptx_layout.c` | sizes, alignments and the layout of the parameters |
| `frontend/ops.c` | the instruction forms a module uses (the dry run) |
| `middle/build.c` | the NIR builder: ptx_to_nir and the design of the builder (read first) |
| `middle/ptx_nir_private.h` | the types the files of the builder share |
| `middle/ptx_nir_insns.h` | the lowerings of the instructions the files of the builder call |
| `middle/ptx_nir_joins.h` | the slot map of the joins (`joins.c`) |
| `middle/ptx_nir_kinds.h` | the kind of an address (`constmark.c`, `constaddr.c`) |
| `middle/ptx_nir_div64.h` | the functions of the f64 quotient, reciprocal and root, and the checks of their modifiers (included by `ptx_nir_private.h`) |
| `middle/ptx_nir_helpers.h` | the functions the files of the builder share (included by `ptx_nir_private.h`) |
| `middle/util.c` | errors, the types of values, scopes and symbols |
| `middle/operand.c` | special registers, operands, registers and the form checks |
| `middle/arith.c` | mov and the arithmetic table (add, sub, mul, mad, fma, div, rem), neg and rcp |
| `middle/float_arith.c` | the float forms of the arithmetic: min and max, div of f32, the fused forms, mul of f16x2 |
| `middle/ftz.c` | the flush of the denormals that `.ftz` asks for, by width |
| `middle/vecmov.c` | mov of a vector: the pack, the unpack and the sink `_` (two bytes of a b16, four bytes or two halves of a b32, two words or four halves of a b64) |
| `middle/abs.c` | abs |
| `middle/splitaddr.c` | an access through the selp of two addresses (a local object and a pointer): built twice behind the predicate, one copy for each address |
| `middle/addruse.c` | which registers of a function are ever used as an address (a loop keeps the space of those only) |
| `middle/constmark.c` | the kind of a register or an operand, the join of two kinds, the frame object of a direct slot |
| `middle/constslot.c` | the kinds the instructions that carry a kind give (`mov`, `cvta`, `add`, `sub`, `selp`, `min`, `max`, and `ld` from a local slot named directly), and the local slots a value of a kind is stored to |
| `middle/constbytes.c` | the bytes of a frame: what an access of another width, or at another offset, may have done to a slot that holds an address, and what a load of them may read |
| `middle/count.c` | the counts of the bits of a value: clz, popc and bfind |
| `middle/sqrt.c` | sqrt, the square root of the ISA |
| `middle/sqrtrn.c` | sqrt.rn.f32 correctly rounded: the approximation of 1/sqrt of the unit, fused multiply-add steps, and an exact integer decision of the last ulp (right for an approximation off by many ulps; the test prints the margin) |
| `middle/copysign.c` | copysign, the sign of one float on the value of another |
| `middle/prmt.c` | prmt, the permutation of the bytes of two registers |
| `middle/constframe.c` | the frame rule: the escapes of a frame's address and of an address stored by an atomic |
| `middle/constunit.c` | the kinds of a whole unit: an entry kernel and the calls it inlines, one instance of the callee for each call, the `.param` objects of the calls as slots, the frame rule |
| `middle/constaddr.c` | what the kind of an address allows: the refusals, and the space an access through an address of a kind reads |
| `middle/bitwise.c` | and, or, xor, not, shifts and setp |
| `middle/modifiers.c` | the modifiers that have no meaning in the builder (refused by name), and one rounding at most |
| `middle/rcp64.c` | rcp.rn.f64, correctly rounded for every input, and the instruction rcp of f32 (.rn, .rz, .rm, .rp, .approx, .ftz) |
| `middle/div64.c` | div.f64, and rcp.f64 of the directed roundings, correctly rounded in .rn, .rz, .rm and .rp: the quotient by the reciprocal and exact fused steps, the rounding by an integer move of one unit from the sign of the exact remainder; the branch on the exponent (fast64.c) sends operands well inside the range to the short path |
| `middle/sqrt64.c` | sqrt.f64 correctly rounded in the four roundings: the root from the seed of the inverse root, the exact remainder deciding the last bit, with a short path for a root well inside the range |
| `middle/dirf32.c` | div, rcp and sqrt of f32 with .rz, .rm and .rp (and .ftz): the result to nearest moved by one unit of the bits by the sign of an exact remainder computed in f64 |
| `middle/modrelocs.c` | the addresses inside the values of a .global object (a table of pointers): noted when the value is read, resolved when the layout of the module is done |
| `middle/fast64.c` | the short path of div, rcp and sqrt of f64: operands with an exponent in 2^-480 .. 2^480 need no scaling of denormals, no special case and no correctly rounded reciprocal; the branch on the exponent, the approximations from single precision, the quotient with one exact remainder |
| `middle/ex2.c` | ex2.approx and lg2.approx of an f32 (the hardware approximations) |
| `middle/minmax3.c` | min and max of three f32 values (sm_100) |
| `middle/f32x2.c` | add, sub, mul and fma of two f32 in a 64-bit register (sm_100), and the arithmetic forms that have a builder of their own |
| `middle/cvtpack.c` | cvt.rn.f16x2.f32 and cvt.rn.bf16x2.f32: two f32 into the halves of a register |
| `middle/cvtf8.c` | cvt.rn.satfinite.e4m3x2.f32, .e5m2x2.f32 and .e2m1x2.f32: two f32 rounded to nearest even on the grid of the format, with integers on the bits (no float instruction in the final code), saturated to MAX_NORM; a NaN is a NaN of the format (e2m1: MAX_NORM) |
| `middle/recursion.c` | a function that calls itself (directly or through others), built as three copies of it, one inside the other, each with the .param objects of its own as a call frame has (the layout of every function of a recursion is made once for each copy, callgraph.c): a call that would be a fourth (three copies of a function is the limit) is a mark (a nanosleep of a 64-bit time, which no instruction of the ISA has, then a trap) that must be dead once the constants are folded, or the kernel is refused with the function, the call and its line (a recursion that the constants decide to go deeper than three copies has a message of its own, with the limit); refused by name too: a function of a recursion with an object of memory of its own, or one that uses the address of a parameter or of an object of a call |
| `middle/cpasync.c` | cp.async (sm_80; .cg and .ca differ only in the cache, a hint that changes no value) of 4, 8 and 16 bytes from global to shared with src-size and ignore-src: built finished at the instruction, so commit_group, wait_group and wait_all build to nothing; the bulk, mbarrier and cache-hint forms are refused by name |
| `middle/constcarry.c` | the kind of the result of the instructions the carry list of `constslot.c` does not name: mad.lo of a plain index and stride plus an address, the width change of a shared address by an integer cvt, and the rest (MIXED with an address of constant data) |
| `middle/cvt.c` | cvt: the conversions, the integer roundings, the extension of a narrow result |
| `middle/selpbfe.c` | selp and bfe |
| `middle/bf16.c` | the conversions to and from bf16, in integer arithmetic |
| `middle/mem.c` | ld and st |
| `middle/memsem.c` | the modifiers .acquire and .release of ld and st, with the scope they need |
| `middle/paramscalar.c` | which .param objects of a call are scalars (NIR variables): every access of the object, in the function that declares it and in every function it is passed to, loads or stores it whole; decided at the layout, before the build |
| `middle/memvec.c` | the .v2 and .v4 forms of ld and st |
| `middle/workgroup.c` | the work group size of a kernel |
| `middle/nanosleep.c` | nanosleep |
| `middle/griddep.c` | griddepcontrol, built to nothing (the launch contract) |
| `middle/shared_refs.c` | the shared objects a kernel being built mentions (the others of the module take no room) |
| `middle/sync.c` | bar, membar and fence |
| `middle/warpdiv.c` | whether a `bar.warp.sync` is provably executed with the whole warp together (the divergence analysis of NIR on a copy) |
| `middle/warp.c` | shfl, vote and redux |
| `middle/cluster.c` | barrier.cluster, mapa and getctarank (the cluster of one block) |
| `middle/assumed.c` | the count of the accesses that took the global space for a pointer of no known origin (the warning of the compiler) |
| `middle/atomic.c` | atom and red |
| `middle/match.c` | match.any.sync and match.all.sync |
| `middle/matrix.c` | ldmatrix |
| `middle/mma.c` | mma.sync, as the cooperative-matrix operation of NAK |
| `middle/dot.c` | dp4a |
| `middle/forms.c` | the table of the instruction forms with the first target of each, and the one check that refuses a form below it |
| `middle/video.c` | the SIMD video instructions vsub4 and vset4 |
| `middle/special.c` | the special registers (%tid, %ctaid, %ntid, %nctaid and the rest) |
| `middle/flow.c` | blocks, branches, returns, guards and the dispatch of instructions |
| `middle/body.c` | the body of a function: declarations, labels and statements |
| `middle/call.c` | the inlining of a call |
| `middle/joins.c` | the state space of an address at the joins of the control flow |
| `middle/live.c` | the registers that are live at the labels of a function: blocks, the graph of the jumps, the sets of the reads and the sure writes, the solution backwards |
| `middle/constdata.c` | the initializers: constant data of `.const` and `.global`, the stores of `.local` |
| `middle/link.c` | the link of a module against our libdevice |
| `middle/layout.c` | the layout of the state spaces |
| `middle/callgraph.c` | the walk of the calls and the layout of a module |
| `middle/div.c` | div.rn.f32 from fused multiply-adds |
| `middle/lower.c` | ptx_nir_lower: the lowering for NAK |
| `chips/ptx_chips.h` | the SM registry: the row, the family and the lookup |
| `chips/chips.c` | the list of the SM families and the lookup |
| `chips/sm<N>x.c` | the SMs of one family (sm5x, sm6x, sm7x, sm8x, sm9x, sm10x, sm11x, sm12x) |
| `tests/parse/` | the parser test (nvptx_parse_test), one file per concern; `ptx_parse_test.c` is main; `namelist.c` is the lists of names (`.reg .b8 b0, b1;`) and the registers named without a `%` |
| `tests/card/` | the programs for a real card: see "The card programs" below |
| `tests/nir/` | the NIR builder test (ptx_nir_test), one file per concern |
| `tests/features/` | the feature test (ptx_features_test): barriers, atomics, division, fma, calls |
| `tests/features/splitaddr.c` | an access through the selp of two addresses: two spaces (split behind the predicate) and one space (ordinary) |
| `tests/features/refusals.c` | the helpers that check a refusal: of a module, of one instruction, a table of them, rows of text |
| `tests/features/paramwidth.c` | a .param object of a call stored whole and read with another width or offset, in the function that declares it and in the function it is passed to: the value is the bytes stored; the objects accessed whole stay variables |
| `tests/features/scratch_model.c` | the local memory of a straight-line kernel for the evaluator: a load reads the bytes the stores before it wrote, and a byte nobody wrote makes the value uncomputable |
| `tests/features/recursion_safety.c` | what a recursion does with its objects and what is refused: an object read after the call, a store after the result, the address of an object, a cycle where one function is unsafe, the mark that no program has, the function and line of the refusal |
| `tests/features/recursion_gen.c` | random recursive functions (objects of a call, loads and stores, whole and as halves, results stored at any place, calls) against an interpreter of the same program with a frame for every call: 2400 runs, none may differ; a copy that shares an object finds itself in it |
| `tests/features/cvt_f8.c` | cvt to e4m3x2, e5m2x2 and e2m1x2: every code, every midpoint and the floats at each side of it, the specials and random patterns against a reference that decodes the format from its definition and takes the nearest code (the even one at a tie); three planted faults of the reference must be found; the refusals by name |
| `tests/features/cpasync.c` | cp.async: the mask of src-size against a byte-by-byte host reference, the loads and stores of each form (a load that src-size may stop runs under a condition), the refusals |
| `tests/features/gates.c` | the checks in front of a form: the target of f32x2 and of min and max of three inputs (sm_100), the modifiers cvta refuses |
| `tests/features/dirf32.c` | div, rcp and sqrt of f32 with .rz, .rm and .rp and .ftz (the NIR of dirf32.c evaluated, and the instructions built from PTX) against the host with its rounding mode set |
| `tests/f32dir_sweep.c` | the same sequence in C over every f32 (rcp, sqrt) and as many pairs (div), against the host: `--stride 1` is all 2^32, the test runs every 4099th |
| `tests/features/sqrtrn.c` | sqrt.rn.f32 against the host root for every class of input, the hard cases near the midpoints, and the approximation of the unit off by up to its documented error either way |
| `tests/ptx_layout_test.c` | the layout test |
| `tests/ptx_chips_test.c` | the SM registry test |
| `tests/ptx_chips_fixture.c`, `tests/ptx_chips_fixture.h` | a made-up SM family for the SM registry test: it registers through the same mechanism as the real ones |
| `tests/ptx_test_util.h` | the counters and helpers every test program shares (and `ptx_test_util.c`) |
| `tests/nvptx_compile_test.py` | the test of nvptx-compile |
| `tests/nvptx_build_info_test.py` | the commit that `--version` reports: a git tree, a changed tree, an archive with the option, neither, and the program |
| `tests/nvptx_link_test.py` | the test of the link against the libdevice (`--libdevice`) |
| `tests/nvptx_ftz_test.py` | the machine code of f32 instructions without `.ftz` carries no FTZ and no DNZ bit (NAK_DEBUG=print) |
| `tests/nvptx_cvtf8_test.py` | the machine code of the cvt to the 8-bit and 4-bit float formats is integer instructions only (NAK_DEBUG=print), and the detector is tested |
| `tests/nvptx_device_test.py` | the test of the instructions the device has no encoding for (trap on every SM below 7.0) |
| `tests/ptx_live_test.c` | the test of the liveness of the registers (`middle/live.c`): hand-computed sets, the bound of the rounds, the dead registers for the fuzz |
| `tests/ptx_slot_oracle_test.c` | the oracle of the frame memory: the enumeration of the programs and the main; the operations of a program are in `tests/ptx_slot_ops.c`, the byte model and the comparison with the analysis in `tests/ptx_slot_model.c`, what they share in `tests/ptx_slot_oracle.h` |
| `tests/nvptx_files_test.py` | the layout of the sources: the size of a source of `frontend/`, `middle/` and `tests/`, and the meson and README rows of `middle/` |
| `tests/nvptx_fuzz_test.py` | random valid programs against the compiler: no access built for a memory it does not reach (`tests/fuzz/`) |
| `tests/nvptx_forms_test.py` | every form of the float instructions is built or refused with a message, never an abort |
| `tests/data/` | the sample modules and the golden files (`golden/`) |

## What slice 1 covers

- the module header: `.version`, `.target` (with its flags), `.address_size`;
- the module scope declarations and the functions (`.entry`, `.func`, the
  `.visible`, `.extern` and `.weak` linkage, the parameter and the return
  parameter lists, the `.maxntid`, `.reqntid`, `.minnctapersm`, `.maxnreg`
  and `.pragma` directives, which clang writes without a semicolon);
- `.noreturn`, between a function's parameter list and its body, before `;`
  or `{`: it is kept on the function and printed back, and the builder does
  not lower anything from it;
- the arrays: an array has a size ("name[1024]") or none at all ("name[]"),
  whose size is set at launch or at link time.  The second form is the
  dynamic shared memory of CUDA, which clang writes as
  ".extern .shared .align 16 .b8 smem[];";
- the initializers: ".const .b8 k[4] = {0, 1, 2, 3}" keeps its values, in the
  order of the source, one operand each; a scalar ".global .u32 x = 5" is one
  value, and an empty "= {}" is kept as an initializer with no values.  The
  builder keeps the values of a `.const` or a `.global` object as constant
  data (see "Constant data" below), stores those of a `.local` object at the
  start of its function, and refuses any other initializer, or one it cannot
  represent, with a message that names the object;
- the bodies: the declarations, the labels, the nested scopes (kept in the
  tree, because a declaration of PTX lives in the scope it was made in) and
  the instructions with their guard, their modifiers and their operands.  A
  label may name the labels a `brx.idx` may branch to with `.branchtargets`;
  the list is kept with the label;
- the operand forms: registers, special registers, symbols, integers in four
  bases, the float literals, the addresses, the vectors and the sink;
- the errors: an unknown directive, an unsupported version, a missing `;`
  and the rest, each with the line and the column.

Registers are scoped by the block that declares them, as PTX says: an inner block may declare a name again (`{ .reg .b32 %x; ... }` inside a
body that has a `%x`), and the name means the inner register inside the block and the outer one after it.  The builder keeps the registers of a
function in one table by name, so the parser gives every declaration of a name that the function declared before (nested or side by side, a
single register or a family `%r<9>`) a name of its own (`%x$2`, `%r$3_` with the elements `%r$3_0` ...) and renames the uses inside its block
(`frontend/parse_regscope.c`).  A name declared once keeps its name.  Without this an inner block overwrote the outer register of the same name,
and the program was compiled to wrong code without a message (Track #3090).  `tests/regscope_diff.py` writes random programs with shadowed names
and with unique names and requires the same code for both (`meson test nvptx_regscope`).

The literals follow the PTX ISA: an integer literal is signed unless its
magnitude does not fit in `.s64` or it carries the `U` suffix, and a decimal
float literal takes no suffix and is always 64 bits wide (the ISA, section
4.5).  A string keeps the spelling it had in the source, so that a pragma
with an escape in it is written back with the same escape.

A modifier that carries a scope keeps it whole: `ld.global.L1::no_allocate`,
`cp.async.bulk.shared::cluster` and `mma.sync.aligned.kind::mxf4` are read
as one word each, and the modifier is stored as `L1::no_allocate`.  The scope
that follows a `::` is an identifier: it starts with a letter or an
underscore, and it may hold digits after that, so `L1::123` is a number and
not a modifier and is refused.  A `::` that follows no identifier of the word
names no scope and is refused too.

A module names its version and its target: a module without `.version` or
without `.target` is refused with a named error.

The tree of a module has a size, and every limit says what it counts:

- `PTX_MAX_STMTS_PER_FUNC` (65536) counts the statements of **one function**:
  the count starts again at every function, so a module of many functions may
  hold more statements than that in all;
- `PTX_MAX_OPERANDS_PER_MODULE` (1048576) counts the operands of the
  instructions, the values of the initializers and the names of the
  `.branchtargets` lists of **the whole module**: that count never starts
  again;
- `PTX_MAX_MODULE_NODES` (524288) counts the nodes of the tree of **the whole
  module**: a function, a module declaration, a parameter of a function, a
  statement (an instruction, a declaration or a label) and a nested scope.  The
  count is made before the node is allocated, so that a module whose tree
  would grow without bound is refused before the memory is taken;
- `PTX_MAX_SCOPE_DEPTH` (64) is the depth of the nesting of the scopes of a
  body.  The parser reads a nested scope with a recursive call, so that depth
  is the depth of the C stack that the parse uses.

The library keeps these limits: it compiles inside the program of somebody else, and a module that holds gigabytes there is not acceptable.
`nvptx-compile --large` raises them together to one named set for the kernels that are built ahead of time (`ptx_limits_large` in `ptx.h`):
`PTX_LARGE_STMTS_PER_FUNC` (524288), `PTX_LARGE_MODULE_NODES` (1048576), `PTX_LARGE_OPERANDS_PER_MODULE` (4194304) and
`PTX_LARGE_INPUT_BYTES` (256 MiB); the parser takes the set as an argument (`ptx_parse_limited`, `ptx_parse` is the same with
`ptx_limits_default`).  The memory is about 4.5 KB for each statement end to end (the 816 bytes of the comment at `PTX_MAX_MODULE_NODES` are
the tree alone): measured with generated functions, 65000 statements take 1.3 s and 285 MB, 130000 take 2.8 s and 575 MB, 260000 take 6.5 s
and 1.1 GB, 520000 take 15 s and 2.3 GB; the time per doubling is 2.1 to 2.3 times, the parse alone is linear, and the pass that makes it a
little more than n log n above 130000 statements is not named yet.  `nvptx-compile --large` prints one line on standard error when a module
really is over the normal limits and refuses by name, before the compile, a module whose memory is more than the machine or the limits of
the process give.

A module that holds more than a limit is refused with a named error: "the
function holds more than 65536 statements", "the module holds more than
1048576 operands", "the module holds more than 524288 nodes" and "the scopes
are nested more than 64 deep".  The limits are above what the PTX of a
compiler holds, so that no real module is refused.

## What slice 1 does not cover

- NAK: slice 3, below.

## What slice 2 covers

The builder turns the tree of a module into NIR.  The model:

- PTX has one flat address space: an address is a 64-bit integer.  NIR has
  none: a pointer names a memory space.  The builder therefore gives every
  state space of the module one NIR variable, a byte-addressed array, and an
  address is a byte offset into the variable of its space.  The offset keeps
  all 64 bits.  The spaces are the parameter space (the arguments of the
  kernels and the parameters of the functions), the global space, the shared
  space and the local space;
- a load or a store may leave the state space out, when the address is a
  generic pointer.  The builder then takes the space the address names:
  - a `cvta` names it, an object of the module lives in the space it was
    declared in, and an `add` or a `sub` of an address keeps its space;
  - a 64-bit value loaded from the parameters of an **entry kernel** is
    assumed global: the launch passes global pointers, and a kernel cannot be
    given a shared or a local pointer.  The parameters of a call are objects of
    local memory, so their space is tracked as any other value.  A hand-written
    `.param` of an entry kernel that held a shared or a local pointer would be
    miscompiled;
  - a pointer spilled to the local memory and loaded back keeps the space it
    was stored with.  The builder assumes that stores through different bases
    of the stack do not overlap, which is what a compiler's stack layout does;
    a hand-written kernel that overlapped them could read a stale space;
  - the space of a register is merged where the control flow joins
    (`middle/joins.c`): a jump records the space of every register, and a
    label takes the space every way into it agrees on, for the registers that
    are live there.  `middle/live.c` finds them: the function is cut into
    blocks (a block ends at a `bra`, `brx`, `ret`, `exit`, `trap` and a call
    that does not return), the successors are the target of a `bra`, every
    entry of the `.branchtargets` of a `brx`, and the next block when the
    instruction has a guard or does not leave, and a register is live at a
    label when some way from it reads the register before a write that is sure
    (a write under a guard, and a write of a part of the register, are not).
    The guard is a read.  An instruction whose operands the builder has no
    role for reads all its registers and writes none, and a target that is not
    known leaves the function not analysed: every register is live.  The sets
    are found with a work list, from the last block to the first, in no more rounds than
    the function has blocks (one, when it has none): a bit of a set goes at least one step along a
    simple path to a read in each round.  A register that is not live
    at a label gets the state a function starts with: no known space, so a
    later read of it without a write in between is refused like the read of
    a register never written.  A wrong liveness therefore gives a refusal and
    never a wrong program.  A register on which two
    ways disagree, or on one of which it has no known space (a value loaded
    from memory), has no space at the label, and an access through it is
    refused with the way out (write `.global`, `.shared` or `.local` on the
    instruction).  A copy of such a register (`mov`, `add`) and a write under
    a guard that changes the space have none too.  A jump back to a label that
    is already written is refused when it changes or loses the space of a
    register the code after the label relied on.  The slots of the stack and
    the `.param` objects of a call are joined the same way: a slot on which the
    ways into a label, the two sides of a guard or the rets of a function give
    two spaces (or a space and none) holds a conflict, and a generic load
    through the pointer read from it is refused; a jump back that changes the
    space a slot had at the label is refused at the jump;
  - an address whose space is not known is refused;
  - a load may name a type smaller than the register it writes (the value is
    extended, with sign extension for a signed type and zero extension for an
    unsigned or bit type), and a store may write a type smaller than the source
    register (the low bits are written);
- the parameters and the objects a function declares belong to that
  function: its parameters start at offset zero of the parameter space and
  another function may use the same names.  Each space is as large as the
  largest function needs, because a launch runs one kernel;
- the registers of a function are NIR variables of the mode
  `nir_var_function_temp`.  They hold the value of the register until the
  next instruction writes to it;
- the instructions: `mov`, `add`, `sub`, `mul`, `mad`, `fma`, `div`, `rem`,
  `min`, `max`, `setp`, `clz`, `popc`, `bfind`, `prmt`,
  `cvt`, `cvta`, `ld`, `st`, `bra` and `ret`.  A widening operation
  (`add.wide.s32` and the rest) takes 32-bit operands and writes 64 bits;
  `mul.wide` and `mad.wide` of `s16` and `u16` take 16-bit operands and write
  a 32-bit register, and the addend of `mad.wide` has the width of the result.
  The result of an operation has the width of the register it goes into.
  `mul.hi` keeps the high half of the product and `mad.hi` adds `c` to that
  high half, `div` and `rem` of integers truncate toward zero, and a float
  has no `rem`.  `min` and `max` are the smaller and the larger of their
  operands, of `s32`, `u32`, `s64`, `u64`, `f32` and `f64` (a 64-bit integer
  form is lowered by NIR's 64-bit integer pass); the plain forms return the
  non-NaN operand when one is NaN, and the `.ftz`, `.NaN`, `.xorsign.abs` and
  `.relu` forms are refused, as are the 16-bit integer forms;
- `clz`, `popc` and `bfind` count the bits of a value: the number of its
  leading zeros, the number of its one bits and the position of its most
  significant non-sign bit (`0xffffffff` when there is none, and the
  `.shiftamt` form gives the shift that moves the bit to the top).  The
  source has the type of the instruction, of 32 or 64 bits, and the
  destination is a register of an integer type that holds the 32-bit count,
  zero-extended when it is wider.  The `.shiftamt` modifier is a form of
  `bfind` alone;
- `prmt` permutes the bytes of two registers: the default mode takes four
  selectors of four bits (the high bit of a selector replicates the sign of
  the byte) and the modes `.f4e`, `.b4e`, `.rc8`, `.ecl`, `.ecr` and `.rc16`
  take the two low bits of the control.  Its type is `.b32` (or `.u32`) and
  the result has that type: it goes into a register of any type of that
  width for `.b32`, and into one of an integer type for `.u32`;
- `copysign.f32` and `copysign.f64` give the magnitude bits of `b` and the
  sign bit of `a`;
- `bfe` of `s32`, `u32`, `s64` and `u64` with a position and a length that are
  constants inside the width of the register (a field that runs past it, and a
  position or length that is not a constant, are refused);
- `abs` of `s16`, `s32`, `s64`, `f32` and `f64`, and of the half types (`f16`,
  `bf16` and the packed `f16x2` and `bf16x2`, whose sign bits it clears).
  The absolute value of the most negative integer is itself, a float keeps the
  payload of a NaN, and `.ftz` (`f32`, `f16` and `f16x2`) sets a
  denormal operand to zero;
- `mov` with a vector on one side packs or unpacks a register.
  `mov.b32 {d0, d1}, s` unpacks `s` into `d0` (the low half) and `d1`, and
  `mov.b32 d, {s0, s1}` packs the two into `d`; `mov.b32` takes two
  16-bit elements, and `mov.b64` two 32-bit elements or four 16-bit ones.
  The register on the other side has the width of the type.  The sink `_`
  is a destination element whose value is discarded: `mov.b32 {_, %rs1}, %r1`
  reads the high half of a half2.  The vector-qualified `mov.v2` and
  `mov.v4` are refused;
- the float arithmetic is IEEE: every operation is rounded once, to nearest
  even, and it is neither reassociated nor contracted, as the ISA says of
  `add`, `sub` and `mul`.  Every float operation the builder makes is
  therefore marked exact, so that a pass of NIR cannot change the value:
  the algebraic pass of NIR rewrites `(a*b) + (a*c)` into `a*(b+c)` for an
  operation that is not marked exact.  The flush to zero of the denormals
  (`.ftz`) is a form of the floats and means what the ISA says for each:
  `div`, `mad`, `fma`, `neg`, `abs`, `rcp`, `setp` and `cvt` flush (by the
  width of the type: `f32`, `f16` and the halves of `f16x2`; `cvt.ftz` is the
  form of an `f32` source), and every other instruction that names `.ftz`, and
  the forms that would drop it (`.f64`, `.bf16`, the integers, `rcp.rn.approx`
  that names two forms), are refused rather than compiled with the flush
  dropped.  Without `.ftz` the denormals are kept: the shader states
  `float_controls_execution_mode` as denormals preserved at 16, 32 and 64 bits
  (middle/build.c).  Only the 32-bit bit changes the code: NAK sets FTZ on every
  f32 instruction when the shader says nothing, and flushes neither f16 nor f64
  by default (a double instruction has no FTZ bit at all), so the other two are
  stated and not observable; `tests/nvptx_ftz_test.py` reads the final
  instructions of the f32 operations, of sqrt, div, rcp, ex2 and lg2, and
  of an f16 and an f64 operation, and tests its own detector.
  `ex2.approx` and `lg2.approx` without `.ftz` scale the range around the unit
  of the hardware (a result or an input below 2^-126 goes through 2^(x/2) squared,
  or 2^24 times the input less 24), so a denormal is not flushed by the unit;
- the unordered comparisons of `setp` (`equ`, `neu`, `ltu`, `leu`, `gtu`,
  `geu`) are true when an operand is a NaN, and `num` and `nan` test the
  operands for one; they are forms of the floats, and an integer is refused;
- `match.any.sync.{b32,b64} d, a, mask` is the mask of the threads of the
  member mask that hold the value of `a` (NAK's `MATCH.ANY`), and
  `match.all.sync.{b32,b64} d|p, a, mask` gives `p` when every thread of the
  member mask holds the same value and then `d` is the member mask, else 0.
  The pair `d|p` is an operand of its own (a register and the predicate it
  comes with); `setp.cmp.type p|q, a, b` writes the complement of the
  comparison to `q`.  Any other instruction refuses a pair;
- `fma` takes `.f32` and `.f64` and, as the ISA says, needs a rounding mode:
  `.rn` builds one fused `ffma`, marked exact so that no pass splits it into
  a multiply and an add.  `.rz`, `.rm` and `.rp` are refused (NIR has no
  rounding mode on one operation), `fma` without a mode is refused, and so
  are the integer, `f16`, `f16x2` and `bf16` forms (the builder has no
  half-float type).  On `f32`, `.ftz` flushes the denormals of the operands
  and of the result and `.sat` saturates the result.  The ISA defines
  `.sat` on a float as the clamp to the range [0.0, 1.0], with a NaN
  becoming +0.0, and that is what the builder builds (the NIR operation
  `fsat`).  `mad.rn.f32` and `mad.rn.f64` are fused in the same way as
  `fma.rn`: the ISA gives `mad` the rounding mode `.rn` alone (`mad.rnd`),
  and without it the product is rounded to the precision of the type before
  the addition, which is two roundings, so `mad` of floats without `.rn` is
  refused.  The `f16` forms of `mad` are refused as well (this compiler builds `mad`
  for `f32` and `f64` only);
- `ld` and `st` with `.v2` and `.v4` read and write a vector of 2 or 4
  elements (at most 128 bits) in one access, aligned as the whole vector:
  `ld.global.v2.f32 {%f1, %f2}, [%rd1]`.  The sink `_` may stand in the
  vector of a load.  A vector load of the parameter space is built: each
  element is a read of its own, at its own offset and of its own width, with
  the space a single read of the parameter space gives; a vector store to the
  parameter space is refused;
- a guard (`@%p1`, `@!%p1`) is honoured on every instruction: the
  instruction runs in a block that is entered only when the predicate says
  so;
- a cluster is its one block: this device launches no cluster of more than one
  block.  `.reqnctapercluster` of 1, 1, 1 is accepted and a larger component
  or a zero is refused; `.maxclusterrank` is accepted for any rank of at
  least 1, because it bounds the size of the cluster and one block is within
  every bound.  A kernel names one of the two directives, not both.  The
  registers: `%clusterid.{x,y,z}` is `%ctaid.{x,y,z}` and
  `%nclusterid.{x,y,z}` is `%nctaid.{x,y,z}` (the number of clusters along
  the axis); `%cluster_ctaid.{x,y,z}` and `%cluster_ctarank` are 0;
  `%cluster_nctaid.{x,y,z}` and `%cluster_nctarank` are 1;
  `%is_explicit_cluster` is 1 when the kernel has `.reqnctapercluster` and 0
  when it does not (a `.maxclusterrank` alone leaves it 0).
  `barrier.cluster.arrive` is a release at the scope of the block
  (`.release`, the default, or `.relaxed`, which makes no fence),
  `barrier.cluster.wait` is the barrier of the block with an acquire.  These
  are refused: a modifier written twice, `.release` or `.relaxed` on a wait,
  and `.acquire` on an arrive.  `mapa{.shared::cluster}.{u32,u64}` of rank 0
  is the address it is given; another rank is refused when it is a constant,
  and a rank in a register is taken as 0 (the ISA leaves a rank outside the
  cluster undefined).  With `.shared::cluster` it takes a shared address.
  `getctarank` is 0.  The cluster features, the registers, the directives,
  `barrier.cluster`, `mapa` and `getctarank`, need a `.target` of sm_90 or
  higher on every target the module names, and the directives are checked for
  the kernel that is compiled.  The wait is where the threads of the block
  meet, so a thread that arrives, waits for a flag another thread sets after
  its own wait, and only then waits, deadlocks;
- the special registers `%tid`, `%ctaid`, `%ntid` and `%nctaid` with the
  components x, y and z (`%tid.w` is the zero the ISA gives it);
- the work group of the shader follows the PTX ISA: `.reqntid` is the exact
  size and makes it fixed; `.maxntid` is only an upper bound, so the size
  stays variable and the bound is kept in `info.cs.workgroup_size_hint`.  A
  kernel that names both must not ask for more than the bound.  The kernels
  of a module must agree, or none of them names a size.  A component outside
  1 to 65535 is refused, with the line and the name of the kernel;
- the name of an object is unique within its scope; blocks side by side may
  declare the same name, and an inner block may shadow an outer one.  A name
  that is used where it is not in scope is not merely "not declared": the
  diagnostic says where the name is declared, because it is in another
  scope, in another kernel or in a block that has closed;
- the type of a source register must be the type of the instruction: a float
  operation on an integer register would add the bit patterns as if they
  were floats, and NIR checks the size of a value but not whether it is a
  float or an integer.  A register of an untyped bit vector (the `.b` types)
  holds a value of any kind of that width, because the PTX of the NVPTX
  back-end declares the float values of a kernel that way;
- the alignment of a declaration must be a power of two, as the ISA says: the
  room of an object is taken at that alignment, and the compiler rounds up
  to it.  An alignment that is not a power of two is refused, with the line
  of the declaration;
- a state space holds at most 2147483647 bytes (2 GiB - 1): its size is the
  length of the array that holds it, and NIR keeps that length in a signed
  int.  A space that is larger is refused, with the limit and the line of
  the declaration that took the room;
- the errors: an instruction that is not supported yet, a register that is
  not declared, a state space that is not named, an address that is not an
  address, a comparison that is not supported or does not exist, a modifier
  the builder cannot honour (`.sat` outside `fma` and `mad` of `f32`, a rounding mode other than the default
  round to nearest, `.cc`), a wrong operand count, a duplicate label or
  object, a special register or component that does not exist, a state
  space that is too large (with the limit), each with the line of the
  instruction.

A diagnostic of the builder names the line of the statement it is about, and
not the column of a word in it: the column of a diagnostic of the builder is
always 1.  A diagnostic that is about the shape of the whole shader (a shader
of more than one kernel) has no line, because there is no statement it is
about.

The calls may not be nested deeper than 64 calls, the limit of the inlining:
the walk of the call graph is bounded in depth, and a chain of calls that is
deeper is refused with the limit.

## The device

`trap` and `brkpt` are the BPT instruction, which NAK encodes for SM 7.0 and
newer.  `nvptx-compile --sm N` for N below 70 refuses a module that uses
either (also one whose libdevice functions it calls do), with the line and the
SM it needs, and the dry run reports the form.

## What slice 2 does not cover yet

- the vector types, the warp-level instructions other than `shfl.sync`,
  `vote.sync` and `redux.sync`, and
  the rest of the ISA: each is refused with a message that names it.
- `bar.warp.sync membermask` is the three things the ISA says: the release of this thread's memory accesses (a NIR barrier with the memory
  scope of the subgroup, which NAK makes a MEMBAR of the block), the wait of the hardware WARPSYNC by the member mask (the NIR intrinsic
  `warp_sync_nv`; the mask is a constant or a 32-bit register; NAK emits it from sm_70 and the threads of an older warp run in step), and
  the acquire of the accesses of the others.  What a card has shown (an RTX 3060, sm_86, three boots on 2026-12-31): it does not hang
  where the whole warp is together (constant mask and register mask, full mask and two half masks) or at one barrier after the join of
  divergent paths; it HANGS, with no error, where lanes of different paths meet it each at its own barrier, with a constant or a register
  mask, with or without the read scoreboard of the register mask and with or without the yield bit of the instruction.  The compiler
  therefore accepts the form where its divergence analysis proves the warp together (`middle/warpdiv.c`: no enclosing `if` with a
  divergent condition and no enclosing loop with a divergent exit, loads of memory counted as divergent) and refuses it in every other
  code, naming the count and the kernel; no switch opens it.  Acceptance where the warp is together is measured on sm_86 only; on the
  other capabilities it is accepted by the same reasoning (the instruction is the same), not by a run.  What the rows show is "does not
  hang": no row has shown that the ORDER of the memory accesses around the barrier is kept, because the controls that were to fail
  without the barrier did not fail.  The latency class of WARPSYNC with a register source (chosen as decoupled) is unproven.  Not known:
  where two bar.warp.sync of one program may stand when the lanes are not together.
- The shared memory of a kernel is the room of the shared objects that it and the functions it names mention (`middle/shared_refs.c`): clang writes the
  `.shared` object of a kernel as a static at module scope, and a module of many kernels declares them all, so the objects of the other kernels take no
  room (a module of kernels of 40000 bytes each was refused as 'holds 370720 bytes').  A dynamic `.extern .shared` array is unchanged.
- A module with no kernel (device functions only, or nothing) is an image with no entry (`NVPTXIMG 1`, then `end`): it loads and has nothing to
  launch.  A module with data and no kernel is refused by name: the data region is placed by the kernels that use it.
- refused on purpose, with the reason in the message: `bar.arrive` and
  `bar.red` (NAK has one barrier that arrives and waits together), a barrier
  number other than 0, a thread count of `bar.sync` that is not the
  `.reqntid` size, calls through a register, calls of
  a function with no body, and recursion that is not decided by constants (a function
  that calls itself or another, copies of it one inside the other, the argument of the inner call a
  constant: `middle/recursion.c`).

## Slice 4: barriers, calls, atomics, division, dynamic shared memory

- `bar.sync` and `barrier.sync` (barrier 0) are a NIR workgroup barrier that
  orders shared and global memory; `membar.{cta,gl,sys}` and
  `fence.{sc,acq_rel,acquire,release}.{cta,gpu,sys}` are NIR memory barriers
  of that scope.  `.sys` is the cross-device scope of NIR (a scope of the
  fork, wider than the device), which NAK makes `MEMBAR.SYS`; `.acquire` and
  `.release` order one side of the fence only; a fence names one semantic and
  one scope.
- `atom` and `red` (global and shared; add, min, max, inc, dec, and, or, xor,
  exch, cas; 32 and 64 bits; `add.f32`; `inc` and `dec` are the wrapping
  forms, `.u32` only, NIR's `inc_wrap` and `dec_wrap`, `ATOM.INC` and
  `ATOM.DEC` in NAK) become NIR atomics; `.acquire`, `.release` and
  `.acq_rel` add a fence after, before or around.  `shfl.sync.{up,down,bfly,idx}.b32`
  follows the ISA (clamp, segment mask, out-of-range lanes keep their value);
  the member mask is assumed to name the running threads.  `vote.sync.{all,any,uni}.pred`
  and `vote.sync.ballot.b32` are a NIR ballot with the member mask applied to
  it, so the ballot of the masked lanes and their all, any and uni reductions
  follow the ISA; `redux.sync.{add,min,max}.{s32,u32}` and
  `redux.sync.{and,or,xor}.b32` are a NIR reduce of the masked lanes, with the
  identity of the operation for the lanes outside the mask.  `brx.idx` is a
  chain of comparisons of the index against each position of the
  `.branchtargets` list of its second operand (the label), from position 0
  up: index 0 goes to the first target, 1 to the second, and so on; for an
  index at or past the end of the list, the ISA leaves the behaviour
  undefined, and this implementation falls through to the code after the
  instruction.  `and`, `or`,
  `xor`, `not`, `shl` and `shr` follow the ISA, including counts of the width
  or more.
- `vsub4.u32.u32.u32 d, a, b, c` and `vset4.u32.u32.{eq,ne} d, a, b, c`
  take the ISA's default form: the mask `.b3210` selects all four bytes and
  the default `.asel`/`.bsel` pair corresponding bytes of a and b, so c, the
  merge source (it supplies the bytes that the mask leaves out; with the
  default all-bytes mask it is ignored), is unused.  `vsub4` is the four byte
  differences, byte by byte and without a borrow between them; `vset4.{eq,ne}`
  is the four byte comparisons, one or zero per byte.  `.s32` and `.u32` are
  both accepted: for `vsub4`, and for `vset4`'s eq and ne, the sign extension
  does not change the low byte or the equality, so a `.s32` form gives the
  `.u32` result; `vset4` refuses a mixed `.s32`/`.u32` pair, which the ISA
  extends differently.  The operand suffixes (`.mask`, `.asel`, `.bsel`) are
  not supported by this compiler (they are not parsed yet), and `.sat` and
  `.add` are refused with the modifier named.
- `ldmatrix.sync.aligned.m8n8.x{1,2,4}{.trans}{.shared{.cta}}.b16` is the
  shared-memory matrix load: each lane gives its own address in shared
  memory, and NAK's LDSM instruction takes the matrix count, the layout
  (`.trans` is the transposed form, which NAK calls `m8n8.trans`) and the
  per-lane address, through the NIR intrinsic
  `nir_intrinsic_cmat_load_shared_nv`.  The destination is a vector of one,
  two or four 32-bit registers, two 16-bit elements in each.  The other
  shapes and modifiers are refused, and an address that does not name the
  shared space is refused.  The address register may be 32 bits wide (the low 32 bits of a pointer
  converted to the shared space, which clang writes for an address given
  through inline assembly) or 64 bits; LDSM takes the low 32 bits either way.
- `mma.sync.aligned.{m16n8k16,m16n8k32}.row.col.{dtype}.{atype}.{btype}.{ctype}`
  is the warp-level matrix multiply-add.  The operands are written `d, a, b,
  c`, in the register order the ISA documents, and every register is `.b32`:

  | form | d | a | b | c |
  | --- | --- | --- | --- | --- |
  | `m16n8k16 f32.f16.f16.f32` | 4 | 4 | 2 | 4 |
  | `m16n8k16 f16.f16.f16.f16` | 2 | 4 | 2 | 2 |
  | `m16n8k32 s32.s8.s8.s32` (and the u8 and mixed forms) | 4 | 4 | 2 | 4 |

  The two registers of `d` and `c` in the f16 form hold two packed f16 values
  each.  NAK's HMMA (m16n8k16) and IMMA (m16n8k32) take exactly those
  fragments through the cooperative-matrix muladd intrinsic, whose flags name
  the shape and the element types, and whose `c` operand's width selects the
  f32 or f16 accumulate.  The other shapes, layouts, types and `.satfinite`
  are refused.  Three forms, complete:

  ```
  mma.sync.aligned.m16n8k16.row.col.f32.f16.f16.f32 {%r1,%r2,%r3,%r4}, {%r5,%r6,%r7,%r8}, {%r9,%r10}, {%r1,%r2,%r3,%r4};
  mma.sync.aligned.m16n8k16.row.col.f16.f16.f16.f16 {%r1,%r2}, {%r5,%r6,%r7,%r8}, {%r9,%r10}, {%r1,%r2};
  mma.sync.aligned.m16n8k32.row.col.s32.s8.s8.s32 {%r1,%r2,%r3,%r4}, {%r5,%r6,%r7,%r8}, {%r9,%r10}, {%r1,%r2,%r3,%r4};
  ```
- `cvt` with an integer rounding (`.rni`, `.rzi`, `.rmi`, `.rpi`): a float is
  rounded to an integer and converted to an integer type, or rounded to an
  integer and kept as the float of the same type (`cvt.rni.f32.f32`).  Any
  other use of an integer rounding is refused, and so is an instruction that
  names two roundings (`cvt.rni.rmi.s32.f32`, `cvt.rn.rzi.f32.f32`) or the
  roundings `.rna` and `.rs`.  A float to an integer is clamped to the range
  of the type (the largest value above it, the smallest below it, and the
  infinities likewise).  A NaN gives 0 when the source is not f64 and the
  result is at most 32 bits wide; in every other case (an f64 source, or a
  64-bit result) it gives the most significant bit of the result: 0x80000000
  for `.s32` and `.u32`, 0x8000000000000000 for `.s64` and `.u64`, 0x8000 for
  `.s16` and `.u16`, and 0x80 for `.s8` and `.u8`.  A result narrower than its register (`cvt.s8.s32` into a `.b16`) is sign- or
  zero-extended to the register by the signedness of the type.
- An `atom` or a `red` that names no state space (clang writes it so when the pointer is spilled to the stack and read back, as an
  unoptimised build does) takes the space of its address by the rule of the loads: the space the address was made in (`cvta.shared`, an
  object, a pointer followed through a call or a local slot), or global for a pointer of no known origin.  An address of local memory, of
  a parameter or of a constant has no atomics and is refused by name.  A pointer of no known origin used with no space is an assumption
  (the launch passes global pointers): the compiler says on standard error how many accesses took it, "warning: N accesses through a
  pointer of no known origin take the global space"; a pointer made global by `cvta.to.global` is known and is not counted.
- An access (`ld`, `st`, `atom`, `red`) through the result of a `selp.b64` of two addresses of
  two spaces (clang's `p == null ? &local : p`) is built twice behind the predicate of the
  `selp`, each copy in the space of its address.  For this selp of two spaces alone: the access
  must follow the `selp` in the same run of instructions (no label, no write of what it chose
  from), the register must have that selp as its only write, and the selp must not be under a
  predicate (a guarded selp may leave the old address in the register), or the access is refused;
  an access that names a space is believed, not split (a `.global` access of a local address is
  refused).  One of the two addresses may be the address of a kernel parameter or of a table (clang's
  `p ? *p : field`) for a READ: the copy that reads it reads the constant buffer and the global load
  of the other copy runs only where the pointer is not null; the other address must be a pointer of no
  special kind (two constant-buffer addresses, or one with a shared or local address, stay refused), and a
  write through such a selp stays refused.  A `selp` of two addresses of one space is an ordinary register, with the ordinary
  rules of the flow (a label, another write or a guard between the `selp` and the access are
  no refusal).  An atomic through a selp of two spaces takes the space of each address (shared or
  global); local memory has no atomics, so a selp with a local address is refused for an atom or
  a red.  A register that holds data (a double, a count) keeps no space at a loop: only a register
  an access, a store or a call uses as an address does.  An add or a sub of two registers makes
  both of them addresses, because either may be the pointer, so a loop that adds an offset that it
  also writes with another space is refused (the test in `tests/features/joins.c` pins it); the
  predicate of a selp is no address.
- An instruction names one rounding at most (`.rn`, `.rna`, `.rz`, `.rm`, `.rp`,
  `.rs`, `.rni`, `.rzi`, `.rmi`, `.rpi`): the same word twice (`rcp.rn.rn.f64`)
  or two of them is refused, for every instruction.  A modifier the builder
  does not give a meaning (`.rzi` outside cvt, `.rna`, `.rs`, `.satfinite`,
  `.pzo`, `.shiftamt`, `.sat`) is refused by name by the arithmetic, cvt, ld,
  st, mov and cvta (the other instructions have checks of their own), and cvt
  refuses every word that is not a type, a rounding it builds or `.ftz`.  An internal error
  (the builder reached what cannot happen, NAK failing on a module the
  builder accepted) is exit status 3, never a refusal.
- `rcp.rn.f64`: the reciprocal rounded to nearest even for every input
  (middle/rcp64.c: the mantissa by fused Newton steps and a last check of
  half an ulp, the exponent by an integer add, a result in the denormal grid
  rounded once with the ties settled by the sign of the exact residual).
  `rcp.approx.ftz.f64` and the other roundings are refused.
- the half types: a `.f16` register holds a half, a `.bf16` register holds
  its 16 bits, and a `.f16x2` register holds two halves.  `cvt.rn.f16.f32`,
  `cvt.f32.f16`, `cvt.rn.bf16.f32` and `cvt.f32.bf16` round to nearest even
  as the ISA says (bf16 is converted with NIR's bf2f and f2bf), and
  `mul.rn.f16x2` multiplies the two halves of each operand (NAK's HMUL2).
  The packed half conversion and the other packed half arithmetic are
  refused with their names.
- the conversions to and from `bf16` are built from the bits: NAK has no
  `f2bf` or `bf2f`.  `cvt.rn.bf16.f32` rounds the low half to nearest even
  and keeps a NaN a NaN, `cvt.rn.bf16.f64` rounds once (through the round to
  odd, so that no double rounding changes the result), an integer of up to 32
  bits goes through `f64`, which holds it exactly, and a 64-bit integer is
  refused;
- `.func` calls are inlined where they stand.  The `.param` objects of the
  call live in local memory; the parameters of the function are those
  objects.  A function nothing calls takes no room, and the shared and local
  objects of a called function sit beside the kernel's.  A recursion
  whose depth the constants decide is built as copies of the function, each with objects of its own, three copies at most (a
  deeper one is refused with the limit);
  any other is refused, with the names (`middle/recursion.c`).
- `cvt.rn.satfinite.e4m3x2.f32`, `.e5m2x2.f32` (sm_89) and `.e2m1x2.f32` (an architecture-specific or
  family-specific target of sm_100 or higher: sm_100a, sm_120a, sm_100f ...) `d, a, b` (middle/cvtf8.c, PTX ISA
  9.7.10.24): `a` goes to the upper byte (nibble for e2m1x2) of `d`, `b` to the lower one; each is rounded to
  nearest even on the grid of the format, a magnitude above MAX_NORM (448, 57344, 6.0) gives MAX_NORM with the sign
  of the input (the infinities too), a NaN gives a NaN of the format (e2m1x2: +MAX_NORM), the sign of a zero is kept.
  The rounding `.rn` and `.satfinite` are mandatory, as the ISA says; `.relu`, `.rz`, `.pzo`, `.scaled`, a source
  of `.f16x2` or `.bf16x2`, and the other 8-bit, 6-bit and 4-bit formats are refused by name.
- `griddepcontrol.launch_dependents` and `griddepcontrol.wait` (sm_90) build to
  nothing: the first is a hint without a guarantee, and the second has nothing
  to wait for while the launch does not overlap grids (the contract is in
  `ptx_launch.h`).  Any other action, a type or an operand is refused.
- `nanosleep.u32 t` suspends the thread for about `t` nanoseconds (the NIR
  intrinsic `nanosleep_nv`, NAK's `NANOSLEEP`, sm_70 and later);
- `div.rn.f32` is IEEE division, correctly rounded for every input
  (`middle/div.c`, from fused multiply-adds, branch free; `.ftz` flushes
  denormals).  `div.approx.f32` and `div.full.f32` use the reciprocal as the
  ISA allows; `div.f32` with no form is refused.  The test checks the result
  against the division of the host for every class of input and for a
  reciprocal that is exact and off by up to three ulps.
- dynamic shared memory: `.extern .shared` arrays all start at the end of the
  static shared memory, which the compiler pads to their alignment; the launch
  adds its dynamic bytes to `shared_bytes`.  `--json` reports
  `dynamic_shared` (`used`, `offset`, `align`).
- `ptx_launch.h` is the one exported header: the layout of constant buffer 0
  and `ptx_param_layout`, the one function that lays the `.param` list out
  (the builder and `nvptx-compile` both use it).

## Slice 3: NAK and `nvptx-compile`

`ptx_nir_lower` (`middle/lower.c`) takes the NIR of the builder, built for
one kernel (`ptx_to_nir_ex` with `ptx_nir_params.entry`), to what NAK reads:

- the memory: `.global` is an access with the 64-bit address, `.shared` and
  `.local` take the 32-bit offset (shared and scratch), and `.param` is a read
  of constant buffer 0 (below);
- the control flow: `nir_lower_goto_ifs` makes the `bra` graph into ifs and
  loops, `nir_lower_returns` takes the returns of the middle out;
- the registers: `nir_lower_vars_to_ssa` makes them SSA values with phis;
- `%nctaid` and `%ntid` come from constant buffer 0 (`%ntid` is a constant
  for a kernel with `.reqntid`).

The lowering takes the module the shader was built from as well: the NIR
does not carry the line of the statement it came from, so the diagnostics of
the lowering that are about the kernel (its parameters weigh too much, the
shader holds more than one kernel) take the line of the kernel from the
module.  The checks that are about one statement are made by the builder,
which knows the line of the statement: a store to the parameter space is
refused there, with the line of the store.

Constant data: the values of the initialized `.const` and `.global` objects
are the bytes of one array, the const arena, whose offsets are the addresses
of the objects (`mov.b64 %rd, table` is the offset; `cvta.const` and
`cvta.global` keep it).  A read is a read of the constant buffer
`PTX_CBUF_CONST_INDEX` (1) of `ptx_launch.h`, up to 65536 bytes.  A short
initializer zero fills the elements it leaves out (the ISA, as clang writes
a string without its last zero); a value must fit its element, an integer is refused in a float table
(write the bits as `0f` or `0d`) and the address of an object is not a value
yet.  The object is read only: a store to it is refused, an initialized
`.global` table included.  `nvptx-compile` writes the bytes after the code of
each kernel in an image of version 2 (`NVPTXIMG 2`; an image with no table
stays version 1) and reports `const_bytes`; the launch must bind them.  A
`.local` initializer is a store of every element at the start of the function
that declares it.

The constant buffer 0 of a launch holds `%nctaid` at 0x00, `%ntid` at 0x0c
and the parameters of the kernel, laid out as its `.param` list says, at 0x20
(at most 32764 bytes of them).  The launch (libnvrm) fills it.

`nvptx-compile --sm N` is the helper libcuda starts: PTX on standard input,
the answer of `lib/libcuda/cuda_compiler.c` (`NVPTXIMG 1`) on standard
output, a refusal as exit status 1 with the diagnostic on standard error (a
wrong command line is 2, and a fault of the compiler itself, an internal error,
is 3).
`--json` describes the kernels instead (`nvptx-compile.schema.json`).  See
`nvptx-compile.1`.  It refuses: bad PTX, an instruction or a form that is not
supported yet, a `.target` newer than the SM, an SM it does not know,
parameters over 32764 bytes, a block over 1024 threads, shared memory over
65535 bytes and a kernel name over 255 bytes.

`nvptx-compile --version` says which source the compiler was built from: the
full openmesa commit, whether the tree had changes that were not recorded in it
(`yes`, `no` or `unknown`) and where the commit comes from (`git`, `option` or
`unknown`); `--version --json` writes the same as one object
(`nvptx-compile.version.schema.json`, schema version 1: `commit` is null and
`modified` is null when they are not known).  The answer is made at every build.
A tree without git (an unpacked archive) takes the commit from the build option
`-Dnvptx-commit=<40 hexadecimal digits>` and does not know whether it was
modified; with neither git nor the option everything is `unknown`, never a guess.
A test kit that uses a compiler from a copy of the tree can ask it, and a
compiler without the commit it should have (for example one that lacks a
feature of a later commit) is found by the answer.

`nvptx-compile --dry` is the survey: it reads the module and reports the
instruction forms it uses.  The first line names the SM, the number of forms
and the number of them without a NIR lowering; then one line per form: the
form's name, how many times the module uses it, the line of its first use,
and whether the builder has a lowering of its opcode.  `--dry --json` writes
the same report as JSON (`nvptx-compile.dry.schema.json`, schema version 1).
A dry run builds nothing, so it answers for a module the compiler would
refuse and it does not check the PTX target against the device; a report of
forms the builder cannot lower exits 0, because the report is the answer.

The answer is about the *opcode*: a form of an opcode the builder lowers may
still be refused (a load that names no state space, a type the builder has no
value for), and the dry run does not build, so it does not find those.  A
compiler run finds the first of them.

`--libdevice <file>` links the module against our libdevice: the file is our
libdevice (`lib/cuda-native/libdevice` of nvidia-gb10-freebsd) compiled to
PTX by the SDK's clang (`-x cuda --cuda-device-only -S`), and the functions
the module's calls reach are copied into it and inlined by the callgraph; the
declarations those functions name are copied too, and one with an initializer
(the `.const` tables of the libdevice) is still refused by the layout.  With
`--dry` the calls that neither the module nor the libdevice defines are
reported as warnings on standard error, so the survey says which calls cannot
be linked; the survey does not walk the libdevice's own forms (they are the
libdevice's, not the kernel's) and its exit status stays 0.

The build and the dry run ask one lookup, `ptx_nir_find_lowering`, so the two
cannot disagree about which opcode the builder lowers.

The SMs the helper knows are rows in `chips/<family>.c`.  `chips/ptx_chips.h`
names the columns: `.sm = PTX_SM(12, 0)` is `--sm 120`, and `.max_warps_per_sm`
is 32, 48 or 64.  A new SM is a row in its family file.  A new family is a
file, an `extern` declaration and a list entry in `chips/chips.c`, and one line
in `meson.build`.  `ptx_chips_test` checks that the rows are unique, in
ascending order, carry a warp count of the enum, and that no shipped SM was
removed or changed (its list is in the test).

NAK knows SM 12.0 (Blackwell, the RTX 5060 Ti): the encoder, the latencies
and the legalization all have it, so nothing is missing for 120.  The code
has not run on a device yet.  A block whose size is set at launch is compiled
for `.maxntid`, or 1024 threads, so the register limit lets every legal launch
run.

## The space of an access

One analysis decides the space of every access (`middle/constmark.c`,
`constslot.c`, `constunit.c`, `constaddr.c`).  The data of an initialized
object (`.const`, or `.global` with an initializer, a table) is constant buffer
1 of the launch and the address of the object is an offset into it; the address
of a by-value parameter of the kernel is an offset into constant buffer 0; the
address of a shared object is an offset into the shared window, and that of a
local object an offset into the frame.  An ordinary global access cannot read
the buffers, and a pointer of one space read as another is a silent wrong
read, so every register has a KIND for the whole function, from all its
definitions: TABLE, PARAM, SHARED, LOCAL (the start of a frame object) or LOCALX
(inside one), none (data, or a plain pointer), MIXED (an address that was made
into something else, or that two definitions give differently) and UNKNOWN (a
value loaded after an address was stored to memory).  The analysis covers a
unit: an entry kernel and the calls it inlines, each call an instance of the
callee with its own registers, and the `.param` objects of a call are slots that
the caller and the callee share.

The rules.  A value of kind K holds one address of K and a rest with none: an
address plus or minus a plain value keeps K, a plain value plus an address too,
`selp`, `min` and `max` keep K when both sides have it, `mov` and `cvta` carry
it (`cvta.shared`, `.local` and `.param` of a plain value give SHARED, LOCAL and
PARAM: the program says where the offset points).  The difference of two
addresses of one space is a number.  A plain value minus an address, the sum of
two addresses, a difference of two spaces and every other instruction that takes
an address give MIXED, which is refused as an address, stored, passed or used by
an atomic.  An access reads the space of the kind (TABLE and PARAM only read; a
space named on the instruction must agree); a register that holds no address is
a plain pointer, global, or the space the instruction names.  A table address is
never stored except in a local slot named directly (the `-O0` spill, a call's
parameter); the address of a parameter, a shared or a local object stored through
any other address makes every value loaded afterwards UNKNOWN, which is refused
as an address.  The bytes of a frame are slots: an access of another width, or
at another offset, that may overlap a slot holding an address makes the value a
load of it gives MIXED, because the bytes may then be a part of an address, or
a copy of one.  An access through an address inside the frame is at an offset
the analysis does not know: it may touch any slot of the frame, whatever its
width, so every slot of the frame that may hold an address becomes MIXED and a
load through one is MIXED when the frame may hold an address.  A load changes
nothing: the slots keep what they hold.  A copy of an address made a byte at a
time through an address inside the frame (what clang does with a struct at
`-O0`) is such an access: the slots that hold an address are lost and the copy
is refused.  An access through an address that is lost (MIXED or UNKNOWN) is
believed where the instruction names `.shared` or `.local`, but what it reads is
then UNKNOWN when a slot of the kernel holds an address, and what it writes may
be in any slot of the kernel.  A frame whose
address is used other than as the base of an access or by the carry list and
that holds the address of something else in a slot is refused.  A table whose
initializer holds the address of another is refused where it is declared.  Every
refusal names the instruction and the line.

What is outside the claim: an address rebuilt from its bits through branches,
a 64-bit constant equal to a window address, an offset that the host passes as a
plain integer.  The old guess of the space of a register (the spill maps and the
checks at labels) still runs beside the analysis until it is removed; the
generic access of NAK (`MemSpace::Generic`) replaces the refusals when the
windows are set up.  `tests/nvptx_kinds_test.py` holds the cases with the real
modules of clang 19 and 23 in `tests/data/kinds/`, `tests/nvptx_spaces_test.py`
the programs of the reviews (`tests/data/spaces/`), and `tests/nvptx_fuzz_test.py`
random programs against the real addresses of every access.

## The API

```c
struct ptx_module *ptx_parse(void *mem_ctx, const char *text, size_t len,
                              struct ptx_diag *diag);
void ptx_print(FILE *f, const struct ptx_module *m);
struct nir_shader *ptx_to_nir(void *mem_ctx, const struct ptx_module *module,
                              struct ptx_diag *diag);
```

`ptx_parse` returns NULL and fills `diag` on the first error, and clears
`diag` when the module is good; `diag` may be NULL.  Everything it allocates
is `ralloc`ed under `mem_ctx`.  `ptx_print` writes canonical PTX text that
`ptx_parse` reads back into an equal module.  `ptx_to_nir` returns the NIR of
the module and fills `diag` the same way; the NIR of a module is not SSA yet,
so the caller keeps the types of GLSL alive (`glsl_type_singleton_init_or_ref`)
while it holds it.

## The test

```
meson test -C cloudbsd-build/mesa --suite nvptx --print-errorlogs
```

`nvptx_compile` runs the helper on the corpus, reads the answer the way
libcuda does, compares the golden answer for vector_add
(`tests/data/golden/vector_add.sm120.nvptximg`; written when
`NVPTX_COMPILE_TEST_UPDATE=1`) and drives every refusal.

The test programs are `tests/ptx_parse_test.c`, `tests/ptx_nir_test.c`,
`tests/ptx_features_test.c` (barriers, atomics, shuffles, shifts, calls,
dynamic shared memory, division) and `tests/ptx_layout_test.c`;
their data is the PTX that our own clang 23 produced, in `tests/data/`.

The NIR test builds the kernels of the corpus, checks that the NIR is valid
and compares it with the reference file that goes with the kernel, in
`tests/data/golden/`.  The reference files are written when the environment
holds `PTX_NIR_TEST_UPDATE=1`; without it, a kernel whose reference file is
missing or different fails the test.

The two programs share what they have in common, the counts of the checks,
the reading of the files and the parsing of a file: that is
`tests/ptx_test_util.h`.

## The card programs

Nothing this compiler makes has run on a card until `tests/card/` runs.  It holds small PTX kernels, one for each
family of instructions the compiler builds (integer, float with and without `.ftz`, conversions, the packs to the 8-bit and 4-bit float formats, `f32x2`, min and
max of three, `ex2`, `lg2`, `sqrt`, `rcp`, `div`, atomics, barriers and shared memory, shuffles and votes, local
and constant memory, tables of addresses, `selp`, `cp.async`, calls, loops, recursion), each reading its inputs from a buffer and
writing its results to another, with the inputs and the expected results made on the host (`card_fmt.py` and
`card_fref.py` compute the floats from exact rational numbers; the specials come first: zeros, denormals, NaN,
infinity, halfway cases of the roundings, then a dense sweep).

    sh tests/card/run.sh --libcuda LIBCUDA --compiler NVPTX_COMPILE --runner NVPTX_CARD_RUNNER --out DIR

`card_gen.py` writes the programs and the files for each (`.ptx`, `.in`, `.exp`, `.poison`, `.spec`), `nvptx_card_runner`
loads each with the driver (`cuModuleLoadData`, which runs `CUDA_NATIVE_PTX_COMPILER`), fills the output with the poison,
launches, and writes `.got` and `.status`; `card_compare.py` says for each program PASS, FAIL (naming the program, element,
word, input, expected and received bits), PARTLY RUN or NOT RUN.  A program the driver did not run, or whose kernel
wrote none of its words, is NOT RUN and is never counted as right; a program that needs a newer target than `--sm` (the
text carries the chosen `.target`) is listed as NOT FOR TARGET, apart from NOT RUN; an unknown program name, an empty
selection and a comparison of nothing are errors; the exit status is 0 only when every program passed
(1 for a failure, 3 when nothing failed and some did not run or are not for this target).  The approximate instructions are compared to the
bound of the manual (`ex2` 2 ulp, `lg2` 2^-22, `rcp.approx` 1 ulp), not for equality.  `unit_error` measures
`rsqrt.approx`, `rcp.approx`, `ex2` and `lg2` of the unit over a dense sweep and writes the largest relative error
in each direction to `DIR/unit_error.txt`: that is the real margin of the exact `sqrt.rn`.  `nvptx_card_standin` is a
libcuda that computes nothing: `tests/card/card_selftest.py` (the test `nvptx_card`) runs the runner against it and
requires every program to come out NOT RUN, and tests the comparison itself and the references.
