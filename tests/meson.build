python = import('python').find_installation(modules: ['pyte'], required: false)
if python.found()
  foreach size : [['80', '24'], ['120', '40']]
    test('chat-pty-' + 'x'.join(size), python,
      args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc'] + size,
      timeout: 30,
      suite: 'pty',
    )
  endforeach
  test('chat-pty-private-token', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc'],
    suite: 'pty',
  )
  test('chat-pty-custom', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--custom'],
    suite: 'pty',
  )
  test('chat-pty-menu', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--menu'],
    suite: 'pty',
  )
  test('chat-pty-files', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--files'],
    suite: 'pty',
  )
  test('chat-pty-picture', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--picture'],
    suite: 'pty',
  )
  test('chat-pty-servers', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--servers'],
    suite: 'pty',
  )
  test('chat-pty-notify', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--notify'],
    suite: 'pty',
  )
  test('chat-pty-login', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--login'],
    suite: 'pty',
  )
  test('chat-pty-password-login', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--login-password'],
    suite: 'pty',
  )
else
  warning('Python 3 with pyte is required for the chat PTY tests')
endif

mm_request_test = executable('mm-request-test', 'mm-request.c', '../src/mm/api.c',
  dependencies: libmc_dep,
  link_with: http_transport,
)
test('mm-request', mm_request_test)

test('fuzzy', executable('fuzzy-test', 'fuzzy.c', '../src/fuzzy.c', dependencies: libmc_dep))

mm_session_test = executable('mm-session-test', 'mm-session.c',
  '../src/mm/api.c', '../src/mm/json.c', '../src/mm/session.c', '../src/mm/result.c',
  '../src/mm/ws.c', '../src/mm/channels.c',
  '../src/mm/posts.c', '../src/mm/search.c', '../src/mm/notify.c', '../src/model.c', '../src/fuzzy.c',
  dependencies: [libmc_dep, json_glib],
  link_with: http_transport,
)
test('mm-session', mm_session_test)

loopback_python = import('python').find_installation(required: false)
if loopback_python.found()
  test('skins', loopback_python, args: [files('skins.py'), meson.project_source_root() / 'misc/skins'])
  http_loopback_test = executable('http-loopback-test', 'http-loopback.c',
    dependencies: libmc_dep,
    link_with: http_transport,
  )
  test('login-console', loopback_python, args: [files('login-console.py'), turbomost])
  test('desktop-paste', loopback_python, args: [files('desktop-paste.py'), turbomost])
  test('login-no-host', loopback_python, args: [files('login-console.py'), turbomost, 'no-host'])
  test('login-callback', loopback_python, args: [files('login-console.py'), turbomost, 'callback'])
  test('http-loopback', loopback_python, args: [files('http-loopback.py'), http_loopback_test])
endif

oauth_test = executable('oauth-test', 'oauth.c',
  '../src/oauth.c', '../src/mm/api.c', '../src/mm/json.c', '../src/model.c',
  dependencies: [libmc_dep, json_glib, gio],
  link_with: http_transport,
)
test('oauth', oauth_test)

desktop_login_test = executable('desktop-login-test', 'desktop-login.c',
  '../src/desktop-login.c', '../src/oauth.c', '../src/mm/api.c', '../src/mm/json.c', '../src/model.c',
  dependencies: [libmc_dep, json_glib, gio],
  link_with: http_transport,
)
test('desktop-login', desktop_login_test)

dbus_run_session = find_program('dbus-run-session', required: false)
gdbus_tool = find_program('gdbus', required: false)
if loopback_python.found() and dbus_run_session.found() and gdbus_tool.found()
  test('desktop-callback', loopback_python,
    args: [files('desktop-callback.py'), turbomost, dbus_run_session.full_path()],
  )
endif
