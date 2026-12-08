mm_request_test = executable('mm-request-test', 'mm-request.c', '../src/mm-api.c',
  dependencies: libmc_dep,
  link_with: http_transport,
)
test('mm-request', mm_request_test)

mm_session_test = executable('mm-session-test', 'mm-session.c',
  '../src/mm-api.c', '../src/mm-json.c', '../src/mm-session.c', '../src/model.c',
  dependencies: [libmc_dep, json_glib],
  link_with: http_transport,
)
test('mm-session', mm_session_test)

loopback_python = import('python').find_installation(required: false)
if loopback_python.found()
  http_loopback_test = executable('http-loopback-test', 'http-loopback.c',
    dependencies: libmc_dep,
    link_with: http_transport,
  )
  test('http-loopback', loopback_python, args: [files('http-loopback.py'), http_loopback_test])
endif

oauth_test = executable('oauth-test', 'oauth.c',
  '../src/oauth.c', '../src/mm-api.c', '../src/mm-json.c', '../src/model.c',
  dependencies: [libmc_dep, json_glib, gio],
  link_with: http_transport,
)
test('oauth', oauth_test)

desktop_login_test = executable('desktop-login-test', 'desktop-login.c',
  '../src/desktop-login.c', '../src/oauth.c', '../src/mm-api.c', '../src/mm-json.c', '../src/model.c',
  dependencies: [libmc_dep, json_glib, gio],
  link_with: http_transport,
)
test('desktop-login', desktop_login_test)
