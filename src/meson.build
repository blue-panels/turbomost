subdir('net')
json_glib = dependency('json-glib-1.0')
gio = dependency('gio-2.0')

turbomost = executable('turbomost',
  'main.c', 'keymap.c', 'feed.c', 'chat.c', 'chat-menu.c', 'skin-picker.c', 'skin-color.c', 'search-window.c', 'pick-window.c', 'notify-window.c', 'sound.c', 'notifier.c', 'sound-picker.c', 'fuzzy.c', 'attachment.c', 'picture-window.c', 'files-table.c', 'emoji-picker.c', 'clipboard.c', 'browser.c', 'model.c', 'login.c', 'servers.c', 'oauth.c', 'desktop-login.c',
  'mm-api.c', 'mm-json.c', 'mm-session.c',
  c_args: ['-DSYSCONFDIR="@0@/"'.format(pkgsysconfdir), '-DDATADIR="@0@/"'.format(pkgdatadir),
           '-DLOCALEDIR="@0@"'.format(localedir)],
  dependencies: [libmc_dep, intl, json_glib, gio],
  link_with: http_transport,
  implicit_include_directories: false,
  install: true,
)

install_data('../misc/org.turbomost.Login.desktop', install_dir: datadir / 'applications')
if find_program('update-desktop-database', required: false).found()
  import('gnome').post_install(update_desktop_database: true)
endif
