subdir('net')
json_glib = dependency('json-glib-1.0')
gio = dependency('gio-2.0')

turbomost = executable('turbomost',
  'main.c', 'keymap.c', 'skin-picker.c', 'skin-color.c', 'search-window.c',
  'pick-window.c', 'notify-window.c', 'sound.c', 'notifier.c', 'tray.c', 'sound-picker.c',
  'fuzzy.c', 'attachment.c', 'picture-window.c', 'files-table.c', 'members-table.c', 'emoji-picker.c', 'emoji-names.c', 'clipboard.c',
  'browser.c', 'model.c', 'login.c', 'servers.c', 'oauth.c', 'desktop-login.c',
  'mm/api.c', 'mm/json.c', 'mm/session.c', 'mm/result.c', 'mm/ws.c', 'mm/channels.c',
  'mm/posts.c', 'mm/search.c', 'mm/notify.c',
  'feed/feed.c', 'feed/markdown.c', 'feed/search.c', 'feed/select.c',
  'chat/chat.c', 'chat/draw.c', 'chat/tree.c', 'chat/compose.c', 'chat/servers.c', 'chat/notify.c',
  'chat/files.c', 'chat/links.c', 'chat/members.c', 'chat/search.c', 'chat/menu.c',
  c_args: ['-DSYSCONFDIR="@0@/"'.format(pkgsysconfdir), '-DDATADIR="@0@/"'.format(pkgdatadir),
           '-DLOCALEDIR="@0@"'.format(localedir)],
  dependencies: [libmc_dep, intl, json_glib, gio],
  link_with: http_transport,
  implicit_include_directories: false,
  install: true,
)

install_man('../misc/turbomost.1')
install_symlink('turbomost-kitty.1', pointing_to: 'turbomost.1', install_dir: get_option('mandir') / 'man1')
install_data('../misc/org.turbomost.Login.desktop', '../misc/turbomost.desktop',
  install_dir: datadir / 'applications')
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
