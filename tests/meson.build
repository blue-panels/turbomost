mm_request_test = executable('mm-request-test', 'mm-request.c', '../src/mm-api.c',
  dependencies: libmc_dep,
  link_with: http_transport,
)
test('mm-request', mm_request_test)

loopback_python = import('python').find_installation(required: false)
if loopback_python.found()
  http_loopback_test = executable('http-loopback-test', 'http-loopback.c',
    dependencies: libmc_dep,
    link_with: http_transport,
  )
  test('http-loopback', loopback_python, args: [files('http-loopback.py'), http_loopback_test])
endif
