project('Portails4', 'c')

dpdk_dep = dependency('libdpdk', method: 'pkg-config')
portals4_headers = include_directories('portals/include')
swptl_debug = true
subdir('swptl')
subdir('portals')
subdir('examples')
