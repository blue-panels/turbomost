subdir('net')
json_glib = dependency('json-glib-1.0')
gio = dependency('gio-2.0')

# Messages drawn by lua-markdown: the engine goes with the data of turbomost; a run from the
# build, as the tests do, finds it in the sources.
markdown_sources = []
markdown_args = []
if lua.found()
  markdown_sources = ['markdown/renderer.c', 'markdown/terminal-text.c', 'markdown/message.c']
  markdown_args = ['-DMARKDOWN_SOURCE_DIR="@0@"'.format(meson.current_source_dir() / 'markdown' / 'lua-markdown' / 'lib')]
  install_subdir('markdown/lua-markdown/lib', install_dir: pkgdatadir / 'lua-markdown',
    strip_directory: true)
endif

turbomost = executable('turbomost',
  'main.c', 'version.c', 'about.c', 'keymap.c', 'key-learn.c', 'skin-picker.c', 'skin-color.c', 'search-window.c',
  'pick-window.c', 'notify-window.c', 'sound.c', 'notifier.c', 'tray.c', 'sound-picker.c',
  'fuzzy.c', 'attachment.c', 'picture-window.c', 'files-table.c', 'members-table.c', 'threads-list.c', 'emoji-picker.c', 'emoji-names.c', 'message-text.c', 'clipboard.c',
  'browser.c', 'external-viewer.c', 'scheduled-queue.c', 'scheduled-send.c', 'headless.c', 'drafts.c', 'ctl/ctl.c', 'ctl/common.c', 'ctl/read.c', 'ctl/write.c', 'ctl/scheduled.c', 'ctl/search.c',
  'ctl/unread.c', 'ctl/people.c', 'ctl/watch.c', 'ctl/parse.c', 'mentions.c', 'model.c', 'login.c', 'servers.c', 'oauth.c', 'desktop-login.c',
  'mm/api.c', 'mm/json.c', 'mm/session.c', 'mm/result.c', 'mm/ws.c', 'mm/channels.c',
  'mm/posts.c', 'mm/scheduled.c', 'mm/threads.c', 'mm/commands.c', 'mm/status.c', 'mm/search.c', 'mm/saved.c', 'mm/emoji.c', 'mm/notify.c',
  'feed/feed.c', 'feed/attachment.c', 'feed/react.c', 'feed/markdown.c', 'feed/search.c', 'feed/select.c',
  'chat/chat.c', 'chat/draw.c', 'chat/tree.c', 'chat/compose.c', 'chat/pasted.c', 'chat/servers.c', 'chat/notify.c',
  'chat/files.c', 'chat/hints.c', 'chat/links.c', 'chat/members.c', 'chat/search.c', 'chat/threads.c', 'chat/presence.c', 'chat/scheduled.c', 'chat/menu.c',
  markdown_sources,
  c_args: ['-DSYSCONFDIR="@0@/"'.format(pkgsysconfdir), '-DDATADIR="@0@/"'.format(pkgdatadir),
           '-DLOCALEDIR="@0@"'.format(localedir)] + markdown_args,
  dependencies: [libmc_dep, intl, json_glib, gio, lua],
  link_with: http_transport,
  implicit_include_directories: false,
  install: true,
)

# The roff is made from doc/man/turbomost.md by maint/update-man-in.sh before a commit; the build
# only puts the version in.
custom_target('turbomost.1',
  input: '../doc/man/roff/turbomost.1.in',
  output: 'turbomost.1',
  command: [find_program('sed'), '-e', 's|{{MAN_VERSION}}|@0@|g'.format(meson.project_version().split('-')[0]),
            '@INPUT@'],
  capture: true,
  install: true,
  install_dir: get_option('mandir') / 'man1',
)
install_symlink('turbomost-kitty.1', pointing_to: 'turbomost.1', install_dir: get_option('mandir') / 'man1')
install_data('../misc/org.turbomost.Login.desktop', '../misc/turbomost.desktop',
  install_dir: datadir / 'applications')
install_data('../misc/about.txt', install_dir: pkgdatadir)
install_data('../misc/icons/turbomost.svg', '../misc/icons/turbomost-unread.svg',
  install_dir: datadir / 'icons/hicolor/scalable/apps')
install_data('../misc/icons/turbomost.png', '../misc/icons/turbomost-unread.png',
  install_dir: datadir / 'icons/hicolor/128x128/apps')
install_data('../misc/icons/turbomost.png', '../misc/icons/turbomost.png',
  rename: ['kitty.app.png', 'kitty.app-128.png'], install_dir: pkgdatadir / 'kitty')
configure_file(input: '../misc/turbomost-kitty.in', output: 'turbomost-kitty',
  configuration: {'bindir': bindir, 'pkgdatadir': pkgdatadir},
  install: true, install_dir: bindir, install_mode: 'rwxr-xr-x')
if find_program('update-desktop-database', required: false).found()
  import('gnome').post_install(update_desktop_database: true,
    gtk_update_icon_cache: find_program('gtk-update-icon-cache', required: false).found())
endif
