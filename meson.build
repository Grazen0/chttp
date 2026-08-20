project(
  'http-server',
  'c',
  meson_version : '>= 1.3.0',
  version : '0.1.0',
  default_options : [
    'c_std=c23',
    'warning_level=3',
  ],
)

cc = meson.get_compiler('c')

add_project_arguments(cc.get_supported_arguments([
	'-D_POSIX_C_SOURCE=200809L',
]), language: 'c')

subdir('src')
subdir('examples')
