python = import('python').find_installation(modules: ['pyte'], required: false)
if python.found()
  # The window is tested with the Markdown of C, which a build with no Lua has too.
  pty_env = {'TURBOMOST_MARKDOWN': 'c'}
  foreach size : [['80', '24'], ['120', '40']]
    test('chat-pty-' + 'x'.join(size), python,
      args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc'] + size,
      timeout: 30,
      suite: 'pty',
      env: pty_env,
    )
  endforeach
  test('chat-pty-private-token', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc'],
    suite: 'pty',
    env: pty_env,
  )
  test('chat-pty-custom', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--custom'],
    suite: 'pty',
    env: pty_env,
  )
  test('chat-pty-menu', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--menu'],
    suite: 'pty',
    env: pty_env,
  )
  test('chat-pty-learn', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--learn'],
    suite: 'pty',
    env: pty_env,
  )
  test('chat-pty-alert', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--alert'],
    suite: 'pty',
    env: pty_env,
  )
  test('chat-pty-react', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--react'],
    timeout: 60,
    suite: 'pty',
    env: pty_env,
  )
  test('chat-pty-scheduled', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--scheduled'],
    suite: 'pty',
    env: pty_env,
  )
  test('chat-pty-threads', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--threads'],
    suite: 'pty',
    env: pty_env,
  )
  test('chat-pty-commands', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--commands'],
    suite: 'pty',
    env: pty_env,
  )
  test('chat-pty-presence', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--presence'],
    suite: 'pty',
    env: pty_env,
  )
  test('chat-pty-files', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--files'],
    suite: 'pty',
    env: pty_env,
  )
  test('chat-pty-picture', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--picture'],
    suite: 'pty',
    env: pty_env,
  )
  test('chat-pty-servers', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--servers'],
    suite: 'pty',
    env: pty_env,
  )
  test('chat-pty-notify', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--notify'],
    suite: 'pty',
    env: pty_env,
  )
  test('chat-pty-login', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--login'],
    suite: 'pty',
    env: pty_env,
  )
  test('chat-pty-password-login', python,
    args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--login-password'],
    suite: 'pty',
    env: pty_env,
  )
  if lua.found()
    test('chat-pty-markdown', python,
      args: [files('chat-pty.py'), turbomost, meson.project_source_root() / 'misc', '--markdown'],
      suite: 'pty',
      # The engine of the sources, not one installed before
      env: {'TURBOMOST_LUA_MARKDOWN': meson.project_source_root() / 'src/markdown/lua-markdown/lib'},
    )
  endif
else
  warning('Python 3 with pyte is required for the chat PTY tests')
endif

mm_request_test = executable('mm-request-test', 'mm-request.c', '../src/mm/api.c',
  dependencies: libmc_dep,
  link_with: http_transport,
)
test('mm-request', mm_request_test)

test('fuzzy', executable('fuzzy-test', 'fuzzy.c', '../src/fuzzy.c', dependencies: libmc_dep))
test('ctl', executable('ctl-test', 'ctl.c', '../src/ctl/parse.c', '../src/mentions.c', '../src/emoji-names.c', '../src/drafts.c', '../src/servers.c',
    '../src/net/http-file.c', '../src/model.c', dependencies: [libmc_dep, json_glib]))
test('scheduled-queue', executable('scheduled-queue-test', 'scheduled-queue.c', '../src/scheduled-queue.c',
    '../src/model.c', dependencies: [libmc_dep, json_glib]))

if lua.found()
  test('markdown', executable('markdown-test', 'markdown.c', '../src/markdown/message.c',
      '../src/markdown/renderer.c', '../src/markdown/terminal-text.c', '../src/message-text.c',
      '../src/emoji-names.c',
      c_args: ['-DDATADIR="/nonexistent/"',
               '-DMARKDOWN_SOURCE_DIR="@0@"'.format(meson.project_source_root() / 'src/markdown/lua-markdown/lib')],
      dependencies: [libmc_dep, lua]))
endif

mm_session_test = executable('mm-session-test', 'mm-session.c',
  '../src/mm/api.c', '../src/mm/json.c', '../src/mm/session.c', '../src/mm/result.c',
  '../src/mm/ws.c', '../src/mm/channels.c',
  '../src/mm/posts.c', '../src/mm/scheduled.c', '../src/mm/threads.c', '../src/mm/commands.c', '../src/mm/status.c', '../src/mm/search.c', '../src/mm/saved.c', '../src/mm/emoji.c', '../src/mentions.c', '../src/mm/notify.c', '../src/model.c', '../src/fuzzy.c',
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
