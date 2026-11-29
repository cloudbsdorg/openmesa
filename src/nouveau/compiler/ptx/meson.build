# Copyright (c) 2026 REVYTECH, Inc.
# SPDX-License-Identifier: MIT
#
# CloudBSD fork: libnvptx, the PTX front end of native CUDA (Track #2426).

libnvptx = static_library(
  'nvptx',
  files(
    'ptx_lex.c',
    'ptx_parse.c',
    'ptx_print.c',
  ),
  dependencies : [idep_mesautil],
  include_directories : include_directories('.'),
)

# CloudBSD fork: the NIR builder, the second slice of the front end.  It is
# a library of its own because it needs NIR and the parser does not.
libnvptx_nir = static_library(
  'nvptx_nir',
  files(
    'ptx_nir.c',
  ),
  link_with : libnvptx,
  dependencies : [idep_nir, idep_mesautil],
  include_directories : include_directories('.'),
)

nvptx_parse_test = executable(
  'nvptx_parse_test',
  files('tests/ptx_parse_test.c'),
  link_with : libnvptx,
  dependencies : [idep_mesautil],
  include_directories : include_directories('.'),
)

nvptx_nir_test = executable(
  'ptx_nir_test',
  files('tests/ptx_nir_test.c'),
  link_with : libnvptx_nir,
  dependencies : [idep_nir, idep_mesautil],
  include_directories : include_directories('.'),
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
