# Copyright (c) 2026 REVYTECH, Inc.
# SPDX-License-Identifier: MIT
#
# CloudBSD fork: libnvptx, the PTX front end of native CUDA (Track #2426).

libnvptx = static_library(
  'nvptx',
  files(
    'frontend/ops.c',
    'frontend/parse_core.c',
    'frontend/parse_declarations.c',
    'frontend/parse_directives.c',
    'frontend/parse_function.c',
    'frontend/parse_instructions.c',
    'frontend/parse_module.c',
    'frontend/parse_names.c',
    'frontend/parse_regscope.c',
    'frontend/ptx_layout.c',
    'frontend/lex_chars.c',
    'frontend/lex_number.c',
    'frontend/lex_words.c',
    'frontend/ptx_lex.c',
    'frontend/ptx_print.c',
  ),
  dependencies : [idep_mesautil],
  include_directories : include_directories('.', 'frontend'),
)

# CloudBSD fork: the NIR builder, the second slice of the front end.  It is
# a library of its own because it needs NIR and the parser does not.
libnvptx_nir = static_library(
  'nvptx_nir',
  files(
    'middle/abs.c',
    'middle/addruse.c',
    'middle/splitaddr.c',
    'middle/arith.c',
    'middle/bf16.c',
    'middle/assumed.c',
    'middle/atomic.c',
    'middle/bitwise.c',
    'middle/body.c',
    'middle/build.c',
    'middle/call.c',
    'middle/cluster.c',
    'middle/constaddr.c',
    'middle/constbytes.c',
    'middle/constdata.c',
    'middle/constmark.c',
    'middle/constslot.c',
    'middle/constframe.c',
    'middle/count.c',
    'middle/cvt.c',
    'middle/cvtpack.c',
    'middle/cvtf8.c',
    'middle/sqrtrn.c',
    'middle/cpasync.c',
    'middle/recursion.c',
    'middle/constcarry.c',
    'middle/constunit.c',
    'middle/copysign.c',
    'middle/callgraph.c',
    'middle/div.c',
    'middle/rcp64.c',
    'middle/div64.c',
    'middle/fast64.c',
    'middle/dirf32.c',
    'middle/sqrt64.c',
    'middle/dot.c',
    'middle/flow.c',
    'middle/minmax3.c',
    'middle/ex2.c',
    'middle/f32x2.c',
    'middle/forms.c',
    'middle/griddep.c',
    'middle/layout.c',
    'middle/modrelocs.c',
    'middle/modifiers.c',
    'middle/link.c',
    'middle/matrix.c',
    'middle/mma.c',
    'middle/float_arith.c',
    'middle/ftz.c',
    'middle/joins.c',
    'middle/live.c',
    'middle/special.c',
    'middle/warp.c',
    'middle/lower.c',
    'middle/match.c',
    'middle/mem.c',
    'middle/memsem.c',
    'middle/paramscalar.c',
    'middle/memvec.c',
    'middle/operand.c',
    'middle/nanosleep.c',
    'middle/prmt.c',
    'middle/selpbfe.c',
    'middle/sqrt.c',
    'middle/shared_refs.c',
    'middle/sync.c',
    'middle/warpdiv.c',
    'middle/vecmov.c',
    'middle/video.c',
    'middle/util.c',
    'middle/workgroup.c',
  ),
  link_with : libnvptx,
  dependencies : [idep_nir, idep_mesautil],
  include_directories : include_directories('.', 'frontend', 'middle', '..'),
)

# CloudBSD fork: the counters of the checks, shared by the files of a test
# program (tests/ptx_test_util.h).
ptx_test_util_sources = files('tests/ptx_test_util.c')

nvptx_parse_test = executable(
  'nvptx_parse_test',
  [
    files('tests/parse/diagnostics.c'),
    files('tests/parse/fixtures.c'),
    files('tests/parse/forms.c'),
    files('tests/parse/hand.c'),
    files('tests/parse/limits.c'),
    files('tests/parse/lists.c'),
    files('tests/parse/ptx_parse_test.c'),
    files('tests/parse/roundtrip.c'),
    files('tests/parse/samples.c'),
    files('tests/parse/modifiers.c'),
    files('tests/parse/namelist.c'),
    files('tests/parse/scope_util.c'),
    files('tests/parse/scopes.c'),
    files('tests/parse/tree.c'),
    ptx_test_util_sources,
  ],
  link_with : libnvptx,
  dependencies : [idep_mesautil],
  include_directories : include_directories('.', 'tests', 'tests/parse'),
)

nvptx_nir_test = executable(
  'ptx_nir_test',
  [
    files('tests/nir/arith.c'),
    files('tests/nir/corpus.c'),
    files('tests/nir/fixtures.c'),
    files('tests/nir/layout.c'),
    files('tests/nir/lowering.c'),
    files('tests/nir/ptx_nir_test.c'),
    files('tests/nir/structure.c'),
    ptx_test_util_sources,
  ],
  link_with : libnvptx_nir,
  dependencies : [idep_nir, idep_mesautil],
  include_directories : include_directories('.', 'tests', 'tests/nir'),
)

# CloudBSD fork: the checksum of the sources, made at every build: the test
# program prints it and the runner of the suite compares it with the tree, so
# that a program left over from an older build is not taken for this one
# (tests/source_stamp.py).
nvptx_source_stamp = custom_target(
  'ptx_source_stamp',
  output : 'ptx_source_stamp.h',
  command : [prog_python, files('tests/source_stamp.py'),
             meson.current_source_dir(), '--header', '@OUTPUT@'],
  build_always_stale : true,
)

nvptx_features_test = executable(
  'ptx_features_test',
  [
    nvptx_source_stamp,
    files('tests/features/absval.c'),
    files('tests/features/bf16.c'),
    files('tests/features/bitfield.c'),
    files('tests/features/bits_div.c'),
    files('tests/features/brx.c'),
    files('tests/features/cluster.c'),
    files('tests/features/calls.c'),
    files('tests/features/constdata.c'),
    files('tests/features/copysign.c'),
    files('tests/features/cvt.c'),
    files('tests/features/wide.c'),
    files('tests/features/counts.c'),
    files('tests/features/moddata.c'),
    files('tests/features/dot.c'),
    files('tests/features/fence.c'),
    files('tests/features/fixtures.c'),
    files('tests/features/refusals.c'),
    files('tests/features/ftzforms.c'),
    files('tests/features/joins.c'),
    files('tests/features/spills.c'),
    files('tests/features/sqrt.c'),
    files('tests/features/localinit.c'),
    files('tests/features/fma.c'),
    files('tests/features/half.c'),
    files('tests/features/match.c'),
    files('tests/features/matrix.c'),
    files('tests/features/minmax.c'),
    files('tests/features/minmax3.c'),
    files('tests/features/f32x2.c'),
    files('tests/features/exp_log.c'),
    files('tests/features/cvt_pack.c'),
    files('tests/features/cvt_f8.c'),
    files('tests/features/cpasync.c'),
    files('tests/features/gates.c'),
    files('tests/features/recursion.c'),
    files('tests/features/recursion_safety.c'),
    files('tests/features/recursion_gen.c'),
    files('tests/features/sqrtrn.c'),
    files('tests/features/div64.c'),
    files('tests/features/dirf32.c'),
    files('tests/features/formcheck.c'),
    files('tests/features/mem.c'),
    files('tests/features/splitaddr.c'),
    files('tests/features/nanosleep.c'),
    files('tests/features/forms.c'),
    files('tests/features/griddep.c'),
    files('tests/features/prototypes.c'),
    files('tests/features/ptx_features_test.c'),
    files('tests/features/paramwidth.c'),
    files('tests/features/rcp.c'),
    files('tests/features/scratch_model.c'),
    files('tests/features/select.c'),
    files('tests/features/sync.c'),
    files('tests/features/trap.c'),
    files('tests/features/unordered.c'),
    files('tests/features/vecmem.c'),
    files('tests/features/vecmov.c'),
    files('tests/features/video.c'),
    files('tests/features/vote.c'),
    ptx_test_util_sources,
  ],
  link_with : libnvptx_nir,
  dependencies : [idep_nir, idep_mesautil],
  include_directories : include_directories('.', 'tests', 'tests/features', '..'),
)

# CloudBSD fork (Track #3063): div, rcp and sqrt of f32 rounded toward zero, minus and plus infinity, over the domain (a sample by default:
# every 4099th float; run it with --stride 1 for all 2^32).
nvptx_f32dir_sweep = executable(
  'f32dir_sweep',
  files('tests/f32dir_sweep.c'),
  c_args : ['-O2'],
  link_args : ['-lm', '-pthread'],
)

test(
  'nvptx_f32dir',
  nvptx_f32dir_sweep,
  args : ['--jobs', '4', '--stride', '4099'],
  suite : ['nvptx'],
  timeout : 600,
)

nvptx_layout_test = executable(
  'ptx_layout_test',
  [files('tests/ptx_layout_test.c'), ptx_test_util_sources],
  link_with : libnvptx,
  dependencies : [idep_mesautil],
  include_directories : include_directories('.', 'tests'),
)

# CloudBSD fork: the oracle of the frame memory (Track #2433).  It drives the
# slot functions of the NIR builder directly, without the parser.
nvptx_slot_oracle_test = executable(
  'ptx_slot_oracle_test',
  [files('tests/ptx_slot_oracle_test.c', 'tests/ptx_slot_ops.c', 'tests/ptx_slot_model.c'),
   ptx_test_util_sources],
  link_with : libnvptx_nir,
  dependencies : [idep_nir, idep_mesautil],
  include_directories : include_directories('.', 'tests', 'middle'),
)

# CloudBSD fork: the liveness of the registers (middle/live.c): hand-computed
# sets on small graphs, and the dead registers for the interpreter of the fuzz.
nvptx_live_test = executable(
  'ptx_live_test',
  [files('tests/ptx_live_test.c'), ptx_test_util_sources],
  link_with : libnvptx_nir,
  dependencies : [idep_nir, idep_mesautil],
  include_directories : include_directories('.', 'tests', 'middle'),
)

test(
  'nvptx_live',
  nvptx_live_test,
  suite : ['nvptx'],
)

test(
  'nvptx_features',
  nvptx_features_test,
  suite : ['nvptx'],
  workdir : meson.current_source_dir() / 'tests' / 'data',
)

# CloudBSD fork (Track #3063): div, rcp and sqrt of f64 in the four roundings against the exact result, made with Python integers.
test(
  'nvptx_fdiv64',
  prog_python,
  args : [files('tests/nvptx_fdiv64_test.py'), nvptx_features_test, '--cases', '20000'],
  suite : ['nvptx'],
  timeout : 1800,
)

# CloudBSD fork (Track #3063): the forms that promise a rounding (add, sub, mul, fma, mad, cvt) against the exact reference.
test(
  'nvptx_forms',
  prog_python,
  args : [files('tests/nvptx_form_test.py'), nvptx_features_test, '--cases', '2000'],
  suite : ['nvptx'],
  timeout : 1800,
)

test(
  'nvptx_layout',
  nvptx_layout_test,
  suite : ['nvptx'],
)

test(
  'nvptx_slot_oracle',
  nvptx_slot_oracle_test,
  suite : ['nvptx'],
  # Every small program of the frame memory: the enumeration is deep.
  timeout : 300,
)

test(
  'nvptx_parse',
  nvptx_parse_test,
  suite : ['nvptx'],
  workdir : meson.current_source_dir() / 'tests' / 'data',
)

test(
  'nvptx_nir',
  nvptx_nir_test,
  suite : ['nvptx'],
  workdir : meson.current_source_dir() / 'tests' / 'data',
)

# CloudBSD fork: the SM registry of nvptx-compile, one file per family
# (chips/ptx_chips.h): the tool and its test build the same list.
ptx_chips_sources = files(
  'chips/chips.c',
  'chips/sm5x.c',
  'chips/sm6x.c',
  'chips/sm7x.c',
  'chips/sm8x.c',
  'chips/sm9x.c',
  'chips/sm10x.c',
  'chips/sm11x.c',
  'chips/sm12x.c',
)

nvptx_chips_test = executable(
  'ptx_chips_test',
  [
    files('tests/ptx_chips_test.c', 'tests/ptx_chips_fixture.c'),
    ptx_chips_sources,
    ptx_test_util_sources,
  ],
  dependencies : [idep_mesautil],
  include_directories : include_directories('.', 'tests'),
)

test(
  'nvptx_chips',
  nvptx_chips_test,
  suite : ['nvptx'],
)

# CloudBSD fork: the revision that nvptx-compile is built from, made at every
# build (build_info.py): the commit, and whether the tree had changes that
# were not recorded in it.  A tree without git takes the commit of the option
# nvptx-commit; with neither the answer is "unknown".  Made at every run of
# ninja, so it costs one `git status` of the tree each time; the build
# directory of the tree is not counted as a change.
nvptx_build_info = custom_target(
  'ptx_build_info',
  output : 'ptx_build_info.h',
  command : [prog_python, files('build_info.py'), meson.project_source_root(),
             '--commit', get_option('nvptx-commit'),
             '--exclude', meson.project_build_root(), '--header', '@OUTPUT@'],
  build_always_stale : true,
)

# CloudBSD fork: the PTX compiler of native CUDA, the helper libcuda starts.
nvptx_compile = executable(
  'nvptx-compile',
  [files('nvptx_compile.c', 'output.c', 'report.c', 'targets.c'),
   nvptx_build_info,
   ptx_chips_sources],
  link_with : libnvptx_nir,
  dependencies : [idep_nak, idep_nir, idep_nvidia_headers, idep_mesautil],
  include_directories : [include_directories('.'), inc_src],
  install : true,
  install_dir : get_option('libexecdir') / 'cuda-native',
)

# CloudBSD fork (Track #3090): a register declared again in a block is a register of its own; random programs written with shadowed names and
# with unique names must compile to the same code.
test(
  'nvptx_regscope',
  prog_python,
  args : [files('tests/regscope_diff.py'), nvptx_compile, '600', '1'],
  suite : ['nvptx'],
  timeout : 1800,
)

# CloudBSD fork (Track #3091): legal PTX that made the code generator panic compiles.
test(
  'nvptx_panic',
  prog_python,
  args : [files('tests/nvptx_panic_test.py'), nvptx_compile],
  suite : ['nvptx'],
)

# CloudBSD fork: the limits of the parser and nvptx-compile --large.
test(
  'nvptx_large',
  prog_python,
  args : [files('tests/nvptx_large_test.py'), nvptx_compile],
  suite : ['nvptx'],
  timeout : 600,
)

test(
  'nvptx_compile',
  prog_python,
  args : [
    files('tests/nvptx_compile_test.py'),
    nvptx_compile,
    meson.current_source_dir() / 'tests' / 'data',
  ],
  # About 800 builds of small modules, which take half a minute and more on a
  # loaded host: more than the 30 seconds meson allows a test by default.
  timeout : 300,
  suite : ['nvptx'],
)

test(
  'nvptx_kinds',
  prog_python,
  args : [
    files('tests/nvptx_kinds_test.py'),
    nvptx_compile,
    meson.current_source_dir() / 'tests' / 'data',
  ],
  timeout : 300,
  suite : ['nvptx'],
)

test(
  'nvptx_spaces',
  prog_python,
  args : [
    files('tests/nvptx_spaces_test.py'),
    nvptx_compile,
    meson.current_source_dir() / 'tests' / 'data',
  ],
  timeout : 300,
  suite : ['nvptx'],
)

test(
  'nvptx_fuzz',
  prog_python,
  args : [
    files('tests/nvptx_fuzz_test.py'),
    nvptx_compile,
    nvptx_live_test,
  ],
  timeout : 300,
  suite : ['nvptx'],
)

test(
  'nvptx_files',
  prog_python,
  args : [
    files('tests/nvptx_files_test.py'),
    meson.current_source_dir(),
  ],
  suite : ['nvptx'],
)

# CloudBSD fork: no form of a float instruction stops the compiler (#2970).
test(
  'nvptx_forms',
  prog_python,
  args : [
    files('tests/nvptx_forms_test.py'),
    nvptx_compile,
  ],
  suite : ['nvptx'],
  timeout : 300,
)

test(
  'nvptx_link',
  prog_python,
  args : [
    files('tests/nvptx_link_test.py'),
    nvptx_compile,
    meson.current_source_dir() / 'tests' / 'data',
  ],
  suite : ['nvptx'],
)

test(
  'nvptx_ftz',
  prog_python,
  args : [files('tests/nvptx_ftz_test.py'), nvptx_compile],
  suite : ['nvptx'],
)

test(
  'nvptx_cvtf8',
  prog_python,
  args : [files('tests/nvptx_cvtf8_test.py'), nvptx_compile],
  suite : ['nvptx'],
)

test(
  'nvptx_memorder',
  prog_python,
  args : [files('tests/nvptx_memorder_test.py'), nvptx_compile],
  suite : ['nvptx'],
)

test(
  'nvptx_device',
  prog_python,
  args : [files('tests/nvptx_device_test.py'), nvptx_compile],
  suite : ['nvptx'],
)

# CloudBSD fork: the programs for the card (tests/card/): the runner, the stand-in library that computes nothing, and the
# test of both.  The runner opens a libcuda by path, so it links nothing.
nvptx_card_runner = executable(
  'nvptx_card_runner',
  files('tests/card/card_runner.c'),
  dependencies : [dep_dl],
)

nvptx_card_standin = shared_library(
  'nvptx_card_standin',
  files('tests/card/card_standin.c'),
  include_directories : include_directories('tests/card'),
)

test(
  'nvptx_card',
  prog_python,
  args : [
    files('tests/card/card_selftest.py'),
    nvptx_compile,
    nvptx_card_runner,
    nvptx_card_standin,
  ],
  suite : ['nvptx'],
  timeout : 600,
)

# CloudBSD fork: nvptx-compile --version: the three sources of the commit (git, the option, none), a changed tree, and the two forms.
test(
  'nvptx_build_info',
  prog_python,
  args : [files('tests/nvptx_build_info_test.py'), files('build_info.py'), nvptx_compile, meson.current_source_dir()],
  suite : ['nvptx'],
)

install_man('nvptx-compile.1')
install_headers('ptx_launch.h', subdir : 'cuda-native')
install_data(
  'nvptx-compile.schema.json',
  'nvptx-compile.version.schema.json',
  install_dir : get_option('datadir') / 'cuda-native',
)
