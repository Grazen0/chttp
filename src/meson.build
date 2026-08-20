chttp_args = [
  '-DBUILDING_CHTTP',
]

chttp_dependencies = [
]

chttp_sources = [
  'chttp.c',
]

chttp_lib = library(
  'chttp',
  chttp_sources,
  install : true,
  c_shared_args : chttp_args,
  gnu_symbol_visibility : 'hidden',
  dependencies : chttp_dependencies,
)

# Make this library usable as a Meson subproject.
chttp_dep = declare_dependency(
  include_directories : include_directories('.'),
  dependencies : chttp_dependencies,
  link_with : chttp_lib,
)
meson.override_dependency('chttp', chttp_dep)

# Make this library usable from the system's
# package manager.
install_headers('chttp.h', subdir : 'chttp')

pkg_mod = import('pkgconfig')
pkg_mod.generate(
  chttp_lib,
  description : 'A simple HTTP server library.',
  subdirs : 'chttp',
)
