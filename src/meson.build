http_args = [
  '-DBUILDING_HTTP',
]

http_dependencies = [
]

http_sources = [
  'http_server.c',
]

http_lib = library(
  'http-server',
  http_sources,
  install : true,
  c_shared_args : http_args,
  gnu_symbol_visibility : 'hidden',
  dependencies : http_dependencies,
)

# Make this library usable as a Meson subproject.
http_dep = declare_dependency(
  include_directories : include_directories('.'),
  dependencies : http_dependencies,
  link_with : http_lib,
)
meson.override_dependency('http', http_dep)

# Make this library usable from the system's
# package manager.
install_headers('http_server.h', subdir : 'http')

pkg_mod = import('pkgconfig')
pkg_mod.generate(
  http_lib,
  description : 'A simple HTTP server library.',
  subdirs : 'http',
)


