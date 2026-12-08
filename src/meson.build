subdir('net')
json_glib = dependency('json-glib-1.0')
gio = dependency('gio-2.0')

install_data('../misc/org.turbomost.Login.desktop', install_dir: datadir / 'applications')
if find_program('update-desktop-database', required: false).found()
  import('gnome').post_install(update_desktop_database: true)
endif
