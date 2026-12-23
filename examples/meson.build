subdir('hello')

subdir('get_matching')

dpdk_init = executable(
  'dpdk_init',
  'dpdk_init.c',
  dependencies: [portals_dep, dpdk_dep],
)

dpdk_core_bench = executable(
  'dpdk_core_bench',
  'dpdk_core_bench.c',
  dependencies: [portals_dep, dpdk_dep],
)

dpdk_core_bench_args_test = executable(
  'dpdk_core_bench_args_test',
  '../tests/dpdk_core_bench_args.c',
  dependencies: [portals_dep, dpdk_dep],
  build_by_default: false,
)
test('dpdk_core_bench_args', dpdk_core_bench_args_test)

dpdk_core_bench_monitor_test = executable(
  'dpdk_core_bench_monitor_test',
  '../tests/dpdk_core_bench_monitor.c',
  dependencies: [portals_dep, dpdk_dep],
  build_by_default: false,
)

init_queue = executable('init_queue', 'init_queue.c', dependencies: portals_dep)

put_to_self = executable(
  'put_to_self',
  'put_to_self.c',
  dependencies: portals_dep,
)

search = executable('search', 'search.c', dependencies: portals_dep)

get_id = executable('get_id', 'get_id.c', dependencies: portals_dep)

put_to_self_logical = executable(
  'put_to_self_logical',
  'put_to_self_logical.c',
  dependencies: portals_dep,
)

ping_pong = executable('ping_pong', 'ping_pong.c', dependencies: portals_dep)

reduce = executable('reduce', 'reduce.c', dependencies: portals_dep)

hello = find_program('hello.sh')

get_matching = find_program('get_matching.sh')

dpdk_test = find_program('sh')
dpdk_test_script = files('../tests/dpdk_init.sh')
test(
  'dpdk_core_bench_monitor',
  dpdk_test,
  args: [dpdk_test_script, dpdk_core_bench_monitor_test],
  timeout: 30,
  is_parallel: false,
)
test(
  'dpdk_init',
  dpdk_test,
  args: [dpdk_test_script, dpdk_init],
  env: ['PORTALS4_NET=127.0.0.0/24'],
)
test(
  'dpdk_init_invalid_option',
  dpdk_test,
  args: [dpdk_test_script, dpdk_init, '--invalid-eal-option'],
  should_fail: true,
)

test('init_queue', init_queue, is_parallel: false)
test('put_to_self', put_to_self, is_parallel: false)
test('search', search, is_parallel: false)
test('get_id', get_id, is_parallel: false)
test(
  'get_id_default_network',
  find_program('env'),
  args: ['-u', 'PORTALS4_NET', get_id],
  is_parallel: false,
)
test(
  'get_id_invalid_network',
  get_id,
  env: ['PORTALS4_NET=127.0.0.1/33'],
  should_fail: true,
  is_parallel: false,
)
test('put_to_self_logical', put_to_self_logical, is_parallel: false)
test('ping_pong', ping_pong, is_parallel: false, args: ['1'])
test('reduce', reduce, is_parallel: false)
test(
  'hello',
  hello,
  args: [dpdk_test_script, hello_server, hello_client],
  env: ['PORTALS4_NET=127.0.0.0/24', 'PORTALS4_DPDK=invalid'],
  is_parallel: false,
)
test('get_matching', get_matching, is_parallel: false)
