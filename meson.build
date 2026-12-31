project(
  'kajo',
  ['c', 'cpp'],
  version: '0.1.0',
  meson_version: '>= 1.3.0',
  default_options: [
    'c_std=c17',
    'cpp_std=c++17',
    'warning_level=0',
    'prefix=~/.local',
  ],
)

add_project_arguments(
  '-Wall',
  '-Wextra',
  '-Wno-unused-parameter',
  '-DKAJO_SOURCE_DIR="' + meson.current_source_dir() + '"',
  '-DKAJO_DATA_DIR="' + (get_option('prefix') / get_option('datadir') / 'kajo') + '"',
  language: ['c', 'cpp'],
)

cc = meson.get_compiler('c')
m_dep = cc.find_library('m', required: true)
pam_dep = cc.find_library('pam', required: true)

gtk4_dep = dependency('gtk4', version: '>= 4.12')
gtk4_wayland_dep = dependency('gtk4-wayland', required: true)
layer_shell_dep = dependency('gtk4-layer-shell-0', 'gtk4-layer-shell', fallback: ['gtk4-layer-shell', 'gtk_layer_shell'])
wayland_client_dep = dependency('wayland-client', required: true)
wayland_protocols_dep = dependency('wayland-protocols', required: true)
xkbcommon_dep = dependency('xkbcommon', required: true)
json_glib_dep = dependency('json-glib-1.0')
gio_dep = dependency('gio-2.0')
gio_unix_dep = dependency('gio-unix-2.0')
pulse_dep = dependency('libpulse')
pulse_glib_dep = dependency('libpulse-mainloop-glib')
poppler_dep = dependency('poppler-glib')
archive_dep = dependency('libarchive')
mpv_dep = dependency('mpv')
egl_dep = dependency('egl')
glesv2_dep = dependency('glesv2')
gtksourceview_dep = dependency('gtksourceview-5')
uade_dep = dependency('libuade')
bencode_dep = cc.find_library('bencodetools', required: true)
sidplayfp_dep = dependency('libsidplayfp')
stilview_dep = dependency('libstilview')
gme_dep = dependency('libgme')
openmpt_dep = dependency('libopenmpt')
xmp_dep = dependency('libxmp')
sqlite3_dep = dependency('sqlite3')
gcrypt_dep = dependency('libgcrypt')
adflib_dep = dependency('adflib', required: false)
if not adflib_dep.found()
  cmake = import('cmake')
  adflib_sp = cmake.subproject('adflib')
  adflib_dep = adflib_sp.dependency('adf')
endif
elf_dep = dependency('libelf', required: false)
dw_dep = dependency('libdw', required: false)
amiga_extra_deps = []
amiga_c_args = []
if elf_dep.found() and dw_dep.found()
  amiga_extra_deps += [elf_dep, dw_dep]
  amiga_c_args += '-DHAVE_ELFUTILS=1'
endif
glycin_dep = dependency('glycin-2', required: false)
glycin_gtk4_dep = dependency('glycin-gtk4-2', required: false)
rsvg_dep = dependency('librsvg-2.0', required: false)
exif_dep = dependency('libexif', required: false)

soup_dep = dependency('libsoup-3.0')
microdns_dep = dependency('microdns')
protobuf_c_dep = dependency('libprotobuf-c')
protoc_c = find_program('protoc-c', required: true)
avformat_dep = dependency('libavformat')
avcodec_dep = dependency('libavcodec')
avutil_dep = dependency('libavutil')
swresample_dep = dependency('libswresample')
swscale_dep = dependency('libswscale')

cpp = meson.get_compiler('cpp')
dl_dep = cc.find_library('dl', required: true)
threads_dep = dependency('threads')

fs = import('fs')
cef_opt = get_option('web_cef')
cef_lib_dir = get_option('cef_lib_dir')
cef_include_dir = get_option('cef_include_dir')
cef_src_dir = get_option('cef_src_dir')
cef_has_files = (
  cpp.has_header(cef_include_dir / 'include/cef_version.h')
  and fs.exists(cef_lib_dir / 'libcef.so')
  and fs.exists(cef_src_dir / 'libcef_dll/CMakeLists.txt')
)
if cef_opt.enabled() and not cef_has_files
  error('web_cef enabled but CEF headers/library (' + cef_include_dir + ', ' + cef_lib_dir + '/libcef.so, ' + cef_src_dir + '/libcef_dll/CMakeLists.txt) not found')
endif
build_web_cef = not cef_opt.disabled() and cef_has_files
if build_web_cef
  cef_lib_dep = cpp.find_library('cef', dirs: [cef_lib_dir], required: true)
  cef_wrapper_list = run_command(
    'python3',
    files('scripts/list_cef_wrapper_sources.py'),
    cef_src_dir / 'libcef_dll/CMakeLists.txt',
    check: true,
  )
  cef_wrapper_sources = files(cef_wrapper_list.stdout().strip().split('\n'))
  cef_dll_wrapper = static_library(
    'cef_dll_wrapper',
    cef_wrapper_sources,
    cpp_args: [
      '-std=c++20',
      '-w',
      '-isystem', cef_include_dir,
      '-I' + cef_src_dir,
      '-DWRAPPING_CEF_SHARED',
      '-DCEF_API_VERSION=CEF_API_VERSION_EXPERIMENTAL',
    ],
    override_options: ['warning_level=0', 'cpp_std=c++20'],
    pic: true,
    build_by_default: false,
  )
endif

wayland_scanner = find_program('wayland-scanner', required: true)
wl_protocols_dir = wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir')
ext_idle_notify_xml = wl_protocols_dir / 'staging/ext-idle-notify/ext-idle-notify-v1.xml'

ext_idle_notify_header = custom_target(
  'ext-idle-notify-v1-client-protocol.h',
  input: ext_idle_notify_xml,
  output: 'ext-idle-notify-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)

ext_idle_notify_code = custom_target(
  'ext-idle-notify-v1-protocol.c',
  input: ext_idle_notify_xml,
  output: 'ext-idle-notify-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

vkbd_xml = files('protocol/virtual-keyboard-unstable-v1.xml')

vkbd_header = custom_target(
  'virtual-keyboard-unstable-v1-client-protocol.h',
  input: vkbd_xml,
  output: 'virtual-keyboard-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)

vkbd_code = custom_target(
  'virtual-keyboard-unstable-v1-protocol.c',
  input: vkbd_xml,
  output: 'virtual-keyboard-unstable-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

im_xml = files('protocol/input-method-unstable-v2.xml')

im_header = custom_target(
  'input-method-unstable-v2-client-protocol.h',
  input: im_xml,
  output: 'input-method-unstable-v2-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)

im_code = custom_target(
  'input-method-unstable-v2-protocol.c',
  input: im_xml,
  output: 'input-method-unstable-v2-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

sources = files(
  'src/main.c',
  'src/shell.c',
  'src/panel.c',
  'src/autohide.c',
  'src/dbus_helpers.c',
  'src/audio/pa_conn.c',
  'src/widgets/registry.c',
  'src/widgets/clock.c',
  'src/widgets/volume.c',
  'src/widgets/workspaces.c',
  'src/widgets/window.c',
  'src/widgets/keyboard-layout.c',
  'src/widgets/battery.c',
  'src/widgets/backlight.c',
  'src/widgets/cpu-mem.c',
  'src/widgets/custom-script.c',
  'src/widgets/power.c',
  'src/widgets/network.c',
  'src/widgets/bluetooth.c',
  'src/widgets/media.c',
  'src/widgets/idle-inhibitor.c',
  'src/widgets/dnd.c',
  'src/widgets/privacy.c',
  'src/widgets/tray.c',
  'src/widgets/launcher.c',
  'src/widgets/notifications.c',
  'src/widgets/control-center.c',
  'src/widgets/theme.c',
  'src/widgets/osk.c',
  'src/osd/osd.c',
  'src/osk/osk_xkb.c',
  'src/osk/osk.c',
  'src/notifications/daemon.c',
  'src/launcher/launcher_surface.c',
  'src/lock/pam_auth.c',
  'src/lock/screensaver.c',
  'src/lock/auth_ui_helpers.c',
  'src/lock/session_lock.c',
  'src/lock/idle_manager.c',
  'src/hardware/hw_caps.c',
  'src/hardware/kbd_backlight.c',
  'src/hardware/touch_gestures.c',
  'src/posture/posture_manager.c',
  'src/vendor/tinyexpr/tinyexpr.c',
  'src/ipc/socket.c',
  'src/ipc/ipc_client.c',
  'src/compositor/niri.c',
  'src/portal/portal_settings.c',
)

fs = import('fs')
blueprint_compiler = find_program('blueprint-compiler', required: true)

blueprints = files(
  'data/ui/network_popover.blp',
  'data/ui/volume_popover.blp',
  'data/ui/battery_popover.blp',
  'data/ui/backlight_popover.blp',
  'data/ui/privacy_popover.blp',
  'data/ui/cpu_mem_popover.blp',
  'data/ui/bluetooth_popover.blp',
  'data/ui/notifications_popover.blp',
  'data/ui/media_popover.blp',
  'data/ui/control_center_popover.blp',
  'data/ui/theme_popover.blp',
  'data/ui/osd_window.blp',
  'data/ui/launcher_window.blp',
  'data/ui/files_window.blp',
  'data/ui/player_window.blp',
)

compiled_blueprints = []
foreach bp : blueprints
  compiled_ui = custom_target(
    'bp_' + fs.name(bp),
    input: bp,
    output: '@BASENAME@.ui',
    command: [blueprint_compiler, 'compile', '@INPUT@', '--output', '@OUTPUT@'],
    build_by_default: true,
  )
  compiled_blueprints += compiled_ui
endforeach

gnome = import('gnome')
shell_resources = gnome.compile_resources(
  'kajo-resources',
  'data/resources.gresource.xml',
  source_dir: ['data', meson.current_build_dir()],
  dependencies: compiled_blueprints,
)

kajo_toml_lib = static_library(
  'kajo-toml',
  files('src/vendor/tomlc17/tomlc17.c'),
)

kajo_config_sources = files(
  'src/config/kajo_config_schema.c',
  'src/config/kajo_config_comp.c',
  'src/config/kajo_config_migrate.c',
  'src/config/kajo_config_store.c',
  'src/config/schemas/schema_theme.c',
  'src/config/schemas/schema_shell.c',
  'src/config/schemas/schema_ide.c',
  'src/config/schemas/schema_files.c',
  'src/config/schemas/schema_mod.c',
  'src/config/schemas/schema_web.c',
  'src/config/schemas/schema_amiga.c',
  'src/config/schemas/schema_search.c',
)

kajo_search_lib = static_library(
  'kajo-search',
  files('src/common/kajo_search_db.c'),
  dependencies: [gio_dep, gio_unix_dep, json_glib_dep, sqlite3_dep],
)
kajo_search_dep = declare_dependency(
  link_with: kajo_search_lib,
  dependencies: [gio_dep, gio_unix_dep, json_glib_dep, sqlite3_dep],
)

kajo_indexd_exe = executable(
  'kajo-indexd',
  files(
    'src/index/main.c',
    'src/index/index_ignore.c',
    'src/index/index_watcher.c',
    'src/index/index_server.c',
  ) + kajo_config_sources,
  dependencies: [kajo_search_dep, m_dep],
  link_with: kajo_toml_lib,
  install: true,
)

# Sources shared by every executable are compiled once instead of once per binary.
kajo_core = static_library(
  'kajo-core',
  kajo_config_sources + files(
    'src/theme.c',
    'src/theme_export.c',
    'src/icons.c',
    'src/common/alive_token.c',
    'src/common/spawn_detached.c',
    'src/common/kajo_chrome.c',
    'src/common/kajo_match.c',
    'src/compositor/niri.c',
    'src/compositor/kajo_comp_ipc.c',
    'src/app_init.c',
  ),
  dependencies: [gtk4_dep, json_glib_dep, gio_dep, gio_unix_dep, m_dep],
  link_with: kajo_toml_lib,
)

executable(
  'kajo',
  sources,
  ext_idle_notify_header,
  ext_idle_notify_code,
  vkbd_header,
  vkbd_code,
  im_header,
  im_code,
  shell_resources,
  dependencies: [
    layer_shell_dep,
    gtk4_dep,
    gtk4_wayland_dep,
    wayland_client_dep,
    xkbcommon_dep,
    json_glib_dep,
    gio_dep,
    gio_unix_dep,
    pulse_dep,
    pulse_glib_dep,
    pam_dep,
    m_dep,
    kajo_search_dep,
  ],
  link_with: kajo_core,
  install: true,
)

amiga_core_lib = static_library(
  'kajo-amiga-core',
  files(
    'src/amiga/amiga_decode.c',
    'src/amiga/amiga_adf.c',
    'src/amiga/amiga_project.c',
    'src/amiga/amiga_build.c',
    'src/amiga/amiga_rsp.c',
    'src/amiga/amiga_rsp_parse.c',
    'src/amiga/amiga_symbols.c',
    'src/amiga/amiga_disasm.c',
    'src/amiga/amiga_hunk_disasm.c',
    'src/amiga/amiga_runner.c',
  ),
  c_args: amiga_c_args,
  dependencies: [gio_dep, gio_unix_dep, json_glib_dep, adflib_dep, m_dep] + amiga_extra_deps,
  link_with: kajo_toml_lib,
)
amiga_core_dep = declare_dependency(
  link_with: [amiga_core_lib, kajo_toml_lib],
  compile_args: amiga_c_args,
  dependencies: [gio_dep, gio_unix_dep, json_glib_dep, adflib_dep, m_dep] + amiga_extra_deps,
)

settings_sources = files(
  'src/settings/main.c',
  'src/settings/settings_window.c',
  'src/settings/settings_common.c',
  'src/settings/pages/page_panel.c',
  'src/settings/pages/page_widgets.c',
  'src/settings/pages/page_niri.c',
  'src/settings/pages/page_niri_effects.c',
  'src/settings/pages/page_displays.c',
  'src/settings/pages/page_network.c',
  'src/settings/pages/page_bluetooth.c',
  'src/settings/pages/page_audio.c',
  'src/settings/pages/page_input.c',
  'src/audio/pa_conn.c',
  'src/settings/pages/page_notifications.c',
  'src/settings/pages/page_theme.c',
  'src/settings/pages/page_ide.c',
  'src/settings/pages/page_mod.c',
  'src/settings/pages/page_web.c',
  'src/settings/pages/page_amiga.c',
  'src/settings/pages/page_search.c',
  'src/settings/pages/page_about.c',
  'src/dbus_helpers.c',
  'src/hardware/hw_caps.c',
  'src/hardware/kbd_backlight.c',
  'src/ipc/ipc_client.c',
)

executable(
  'kajo-settings',
  settings_sources,
  shell_resources,
  dependencies: [
    gtk4_dep,
    layer_shell_dep,
    json_glib_dep,
    gio_dep,
    gio_unix_dep,
    pulse_dep,
    pulse_glib_dep,
    m_dep,
    amiga_core_dep,
    kajo_search_dep,
  ],
  link_with: kajo_core,
  install: true,
)

greeter_sources = files(
  'src/greeter/main.c',
  'src/lock/auth_ui_helpers.c',
  'src/greeter/greetd_ipc.c',
  'src/greeter/greeter_users.c',
  'src/lock/pam_auth.c',
  'src/icons.c',
)

executable(
  'kajo-greeter',
  greeter_sources,
  shell_resources,
  dependencies: [
    gtk4_dep,
    layer_shell_dep,
    json_glib_dep,
    gio_dep,
    gio_unix_dep,
    pam_dep,
  ],
  link_with: kajo_core,
  install: true,
)

files_sources = files(
  'src/files/main.c',
  'src/files/files_window.c',
  'src/files/files_window_views.c',
  'src/files/files_thumb_cache.c',
  'src/files/files_window_ctxmenu.c',
  'src/files/files_window_keys.c',
  'src/files/files_model.c',
  'src/files/files_network.c',
  'src/files/files_portal.c',
  'src/files/files_chooser.c',
  'src/files/files_ops.c',
  'src/files/files_ops_archive.c',
  'src/files/files_dnd.c',
  'src/files/files_diskimage.c',
  'src/files/files_sidebar.c',
  'src/files/files_quicklook.c',
  'src/files/files_quicklook_loaders.c',
  'src/common/pdf_render.c',
  'src/player/player_mpv.c',
  'src/compositor/niri.c',
)

executable(
  'kajo-files',
  files_sources,
  shell_resources,
  dependencies: [
    gtk4_dep,
    gtk4_wayland_dep,
    json_glib_dep,
    gio_dep,
    gio_unix_dep,
    poppler_dep,
    archive_dep,
    mpv_dep,
    egl_dep,
    glesv2_dep,
    m_dep,
  ],
  link_with: kajo_core,
  install: true,
)

install_data(
  'data/org.kajo.Files.desktop',
  'data/org.kajo.Settings.desktop',
  install_dir: get_option('datadir') / 'applications',
)

cast_channel_proto = custom_target(
  'cast-channel-proto',
  input: files('protocol/cast_channel.proto'),
  output: ['cast_channel.pb-c.c', 'cast_channel.pb-c.h'],
  command: [
    protoc_c,
    '--proto_path=' + (meson.current_source_dir() / 'protocol'),
    '--c_out=@OUTDIR@',
    '@PLAINNAME@',
  ],
)

kajo_cast_proto = static_library(
  'kajo-cast-proto',
  cast_channel_proto,
  c_args: ['-w'],
  dependencies: [protobuf_c_dep],
)

kajo_cast_core_lib = static_library(
  'kajo-cast-core',
  files(
    'src/cast/kajo_cast_source.c',
    'src/cast/kajo_cast_profile.c',
    'src/cast/kajo_cast_discovery.c',
    'src/cast/cast_server.c',
    'src/cast/castv2_channel.c',
    'src/cast/kajo_cast_session.c',
  ),
  cast_channel_proto[1],
  dependencies: [gio_dep, gio_unix_dep, json_glib_dep, soup_dep, microdns_dep, protobuf_c_dep, threads_dep, m_dep],
  link_with: kajo_cast_proto,
)
kajo_cast_core_dep = declare_dependency(
  link_with: [kajo_cast_core_lib, kajo_cast_proto],
  sources: cast_channel_proto[1],
  dependencies: [gio_dep, gio_unix_dep, json_glib_dep, soup_dep, microdns_dep, protobuf_c_dep, threads_dep, m_dep],
)

kajo_cast_av_lib = static_library(
  'kajo-cast-av',
  files(
    'src/cast/cast_av_probe.c',
    'src/cast/cast_av_vtt.c',
    'src/cast/cast_av_remux.c',
  ),
  dependencies: [kajo_cast_core_dep, avformat_dep, avcodec_dep, avutil_dep, swresample_dep, swscale_dep, m_dep],
)
kajo_cast_av_dep = declare_dependency(
  link_with: kajo_cast_av_lib,
  dependencies: [kajo_cast_core_dep, avformat_dep, avcodec_dep, avutil_dep, swresample_dep, swscale_dep, m_dep],
)

kajo_cast_ui_lib = static_library(
  'kajo-cast-ui',
  files(
    'src/cast/kajo_cast_ui.c',
  ),
  dependencies: [gtk4_dep, kajo_cast_core_dep],
)
kajo_cast_ui_dep = declare_dependency(
  link_with: kajo_cast_ui_lib,
  dependencies: [gtk4_dep, kajo_cast_core_dep],
)

player_sources = files(
  'src/player/main.c',
  'src/player/player_window.c',
  'src/player/player_popovers.c',
  'src/player/player_cast.c',
  'src/player/player_mpv.c',
  'src/player/player_queue.c',
  'src/player/player_mpris.c',
  'src/compositor/niri.c',
)

executable(
  'kajo-player',
  player_sources,
  shell_resources,
  dependencies: [
    gtk4_dep,
    json_glib_dep,
    gio_dep,
    gio_unix_dep,
    mpv_dep,
    egl_dep,
    glesv2_dep,
    m_dep,
    kajo_cast_ui_dep,
    kajo_cast_av_dep,
  ],
  link_with: kajo_core,
  install: true,
)

install_data(
  'data/org.kajo.Player.desktop',
  'data/org.kajo.Mod.desktop',
  'data/org.kajo.Web.desktop',
  install_dir: get_option('datadir') / 'applications',
)

web_core_sources = files(
  'src/web/web_model.c',
  'src/web/web_sync_merge.c',
  'src/web/web_media_sniff_core.c',
  'src/web/web_abp_compiler.c',
)

if build_web_cef
  web_cef_sources = files(
    'src/web_cef/main.cc',
    'src/web_cef/cef_app.cc',
    'src/web_cef/cef_adblock.cc',
    'src/web_cef/cef_chrome_state.cc',
    'src/web_cef/cef_chrome_ui.cc',
    'src/web_cef/cef_chrome_assets_bar.cc',
    'src/web_cef/cef_chrome_assets_rail.cc',
    'src/web_cef/cef_chrome_assets_overlay.cc',
    'src/web_cef/cef_chrome_pages.cc',
    'src/web_cef/cef_clipboard.cc',
    'src/web_cef/cef_ipc.cc',
    'src/web_cef/cef_media_dl.cc',
    'src/web_cef/cef_media_proxy.cc',
    'src/web_cef/cef_media_net.cc',
    'src/web_cef/cef_notify.cc',
    'src/web_cef/cef_prefs_helper.cc',
    'src/web_cef/cef_tab.cc',
    'src/web_cef/cef_webapp_window.cc',
    'src/web_cef/cef_webapps.cc',
    'src/web_cef/cef_window.cc',
    'src/web_cef/cef_window_tabs.cc',
    'src/web_cef/cef_window_state.cc',
    'src/web_cef/cef_window_events.cc',
    'src/web_cef/cef_window_menus.cc',
    'src/web/web_model.c',
    'src/web/web_sync_merge.c',
    'src/web/web_media_sniff_core.c',
    'src/web/web_storage.c',
    'src/compositor/niri.c',
    'src/compositor/kajo_comp_ipc.c',
    'src/common/spawn_detached.c',
  ) + kajo_config_sources

  executable(
    'kajo-web',
    web_cef_sources,
    include_directories: include_directories('src'),
    cpp_args: [
      '-std=c++20',
      '-fno-stack-protector',
      '-isystem', cef_include_dir,
      '-DCEF_API_VERSION=CEF_API_VERSION_EXPERIMENTAL',
      '-DKAJO_CEF_LIB_DIR="' + cef_lib_dir + '"',
    ],
    override_options: ['cpp_std=c++20'],
    build_rpath: cef_lib_dir,
    install_rpath: cef_lib_dir,
    link_with: [cef_dll_wrapper, kajo_toml_lib],
    dependencies: [
      cef_lib_dep,
      gio_dep,
      gio_unix_dep,
      json_glib_dep,
      sqlite3_dep,
      gcrypt_dep,
      m_dep,
      dl_dep,
      threads_dep,
    ],
    install: true,
  )
endif

mod_engine_sources = files(
  'src/mod/mod_archive.c',
  'src/mod/mod_engine.c',
  'src/mod/mod_backend_uade.c',
  'src/mod/mod_backend_sid.cpp',
  'src/mod/mod_backend_gme.c',
  'src/mod/mod_backend_openmpt.c',
  'src/mod/mod_audio.c',
  'src/mod/mod_playlist.c',
  'src/mod/mod_library_model.c',
)

mod_engine_deps = [
  gio_dep,
  gio_unix_dep,
  archive_dep,
  pulse_dep,
  uade_dep,
  bencode_dep,
  sidplayfp_dep,
  stilview_dep,
  gme_dep,
  openmpt_dep,
  xmp_dep,
  m_dep,
]

mod_sources = files(
  'src/mod/main.c',
  'src/mod/mod_window.c',
  'src/mod/mod_inspector.c',
  'src/mod/mod_playlist_view.c',
  'src/mod/mod_library_view.c',
  'src/mod/mod_vis.c',
  'src/mod/mod_index_enrich.c',
) + mod_engine_sources

executable(
  'kajo-mod',
  mod_sources,
  shell_resources,
  dependencies: [
    gtk4_dep,
    json_glib_dep,
    kajo_search_dep,
  ] + mod_engine_deps,
  link_with: kajo_core,
  install: true,
)

# Tree-sitter syntax engine (optional: each grammar degrades to the heuristic
# lexer when its library is missing). Grammars without headers/.pc files
# (go) are declared by hand in ide_ts.c and located with find_library().
ts_core_dep = dependency('tree-sitter', required: false)
ts_defs = []
ts_link_deps = [ts_core_dep]
if ts_core_dep.found()
  ts_defs += '-DHAVE_TREE_SITTER=1'
  foreach lang : ['c', 'java', 'go', 'cpp', 'rust', 'bash', 'javascript', 'typescript', 'tsx', 'json', 'toml', 'yaml', 'css', 'html', 'lua', 'm68k', 'systemverilog']
    lib = cc.find_library('tree-sitter-' + lang, required: false)
    if lib.found()
      ts_defs += '-DHAVE_TS_' + lang.to_upper() + '=1'
      ts_link_deps += lib
    endif
  endforeach
endif
ide_ts_lib = static_library(
  'kajo-ide-ts',
  files('src/ide/ide_ts.c', 'src/ide/ide_ts_queries.c'),
  dependencies: [gio_dep] + ts_link_deps,
  c_args: ts_defs,
)
ide_ts_dep = declare_dependency(
  link_with: ide_ts_lib,
  dependencies: ts_link_deps,
)

ide_core_lib = static_library(
  'kajo-ide-core',
  files(
    'src/ide/ide_fsm.c',
    'src/ide/ide_fsm_tables.c',
    'src/ide/ide_buffer.c',
    'src/ide/ide_session.c',
    'src/ide/ide_syntax.c',
    'src/ide/ide_gutter.c',
    'src/ide/ide_editor_ops.c',
    'src/ide/ide_tree.c',
    'src/ide/ide_picker.c',
    'src/ide/ide_search.c',
    'src/ide/ide_tasks.c',
    'src/ide/ide_native_exe.c',
    'src/ide/ide_lsp_client.c',
    'src/ide/ide_lsp_parse.c',
    'src/ide/ide_lsp_servers.c',
    'src/ide/ide_jsonrpc.c',
    'src/ide/ide_markdown.c',
    'src/ide/ide_markdown_embeds.c',
    'src/ide/ide_mermaid.c',
    'src/common/alive_token.c',
    'src/common/pdf_render.c',
  ),
  dependencies: [
    gtk4_dep,
    gtksourceview_dep,
    json_glib_dep,
    gio_dep,
    gio_unix_dep,
    poppler_dep,
    archive_dep,
    m_dep,
    ide_ts_dep,
  ],
)
ide_core_dep = declare_dependency(
  link_with: ide_core_lib,
  dependencies: [
    gtk4_dep,
    gtksourceview_dep,
    json_glib_dep,
    gio_dep,
    gio_unix_dep,
    poppler_dep,
    archive_dep,
    m_dep,
    ide_ts_dep,
  ],
)

ide_sources = files(
  'src/ide/main.c',
  'src/ide/ide_window.c',
  'src/ide/ide_window_ui.c',
  'src/ide/ide_actions.c',
  'src/ide/ide_lsp.c',
  'src/ide/ide_lsp_popovers.c',
  'src/ide/ide_lsp_actions.c',
  'src/ide/ide_dap.c',
  'src/ide/ide_dap_ui.c',
  'src/ide/ide_dap_client.c',
  'src/ide/ide_dap_launch.c',
  'src/ide/ide_dap_java.c',
  'src/ide/ide_agent_ipc.c',
  'src/ide/ide_strip_layout.c',
  'src/ide/ide_strip_graph.c',
  'src/ide/ide_strip_graph_ts.c',
  'src/ide/ide_strip_view.c',
  'src/ide/ide_strip_tiles.c',
  'src/ide/ide_strip_canvas.c',
  'src/comp/core/comp_spring.c',
  'src/compositor/niri.c',
)

executable(
  'kajo-ide',
  ide_sources,
  shell_resources,
  dependencies: [ide_core_dep],
  link_with: kajo_core,
  install: true,
)

amiga_ui_lib_sources = files(
  'src/amiga/amiga_window.c',
  'src/amiga/amiga_window_chrome.c',
  'src/amiga/amiga_window_debug.c',
  'src/amiga/amiga_window_disasm.c',
  'src/amiga/amiga_window_drawer.c',
  'src/amiga/amiga_window_inspector.c',
  'src/amiga/amiga_window_lsp.c',
  'src/amiga/amiga_window_manifest.c',
  'src/amiga/amiga_window_preview.c',
  'src/amiga/amiga_window_search.c',
  'src/amiga/amiga_debug_sidebar.c',
  'src/amiga/amiga_disasm_view.c',
  'src/amiga/amiga_mem_view.c',
  'src/amiga/amiga_project_ui.c',
  'src/amiga/amiga_bitplane_view.c',
  'src/amiga/amiga_copper_view.c',
  'src/amiga/amiga_chips_view.c',
  'src/amiga/amiga_dma_view.c',
  'src/amiga/amiga_hrm_view.c',
)

amiga_ui_sources = files('src/amiga/main.c') + amiga_ui_lib_sources

executable(
  'kajo-amiga',
  amiga_ui_sources,
  shell_resources,
  dependencies: [ide_core_dep, amiga_core_dep],
  link_with: kajo_core,
  install: true,
)

install_data(
  'data/org.kajo.IDE.desktop',
  'data/org.kajo.Amiga.desktop',
  install_dir: get_option('datadir') / 'applications',
)

viewer_c_args = []
viewer_deps = [
  gtk4_dep,
  gtksourceview_dep,
  json_glib_dep,
  gio_dep,
  gio_unix_dep,
  poppler_dep,
  archive_dep,
  m_dep,
  ide_ts_dep,
]
if glycin_dep.found() and glycin_gtk4_dep.found()
  viewer_c_args += '-DHAVE_GLYCIN=1'
  viewer_deps += [glycin_dep, glycin_gtk4_dep]
endif
if rsvg_dep.found()
  viewer_c_args += '-DHAVE_LIBRSVG=1'
  viewer_deps += rsvg_dep
endif
if exif_dep.found()
  viewer_c_args += '-DHAVE_LIBEXIF=1'
  viewer_deps += exif_dep
endif

viewer_sources = files(
  'src/viewer/main.c',
  'src/viewer/viewer_window.c',
  'src/viewer/viewer_model.c',
  'src/viewer/viewer_sidebar.c',
  'src/viewer/viewer_pdf.c',
  'src/viewer/viewer_markdown.c',
  'src/viewer/viewer_image.c',
  'src/common/pdf_render.c',
  'src/common/spawn_detached.c',
  'src/ide/ide_markdown.c',
  'src/ide/ide_markdown_embeds.c',
  'src/ide/ide_mermaid.c',
  'src/ide/ide_syntax.c',
  'src/compositor/niri.c',
)

executable(
  'kajo-viewer',
  viewer_sources,
  shell_resources,
  c_args: viewer_c_args,
  dependencies: viewer_deps,
  link_with: kajo_core,
  install: true,
)

install_data(
  'data/org.kajo.Viewer.desktop',
  install_dir: get_option('datadir') / 'applications',
)

monitor_sources = files(
  'src/monitor/main.c',
  'src/monitor/monitor_sys.c',
  'src/monitor/monitor_graph.c',
  'src/monitor/monitor_window.c',
  'src/monitor/monitor_procs.c',
  'src/monitor/monitor_perf.c',
)

executable(
  'kajo-monitor',
  monitor_sources,
  shell_resources,
  dependencies: [gtk4_dep, json_glib_dep, gio_dep, gio_unix_dep, m_dep],
  link_with: kajo_core,
  install: true,
)

install_data(
  'data/org.kajo.Monitor.desktop',
  install_dir: get_option('datadir') / 'applications',
)

install_data(
  'data/session/kajo-session',
  'data/greetd/kajo-greeter-session',
  install_dir: get_option('bindir'),
  install_mode: 'rwxr-xr-x',
)

install_data(
  'data/greetd/comp-greeter.toml',
  'data/greetd/niri-greeter.kdl',
  install_dir: get_option('datadir') / 'kajo' / 'greetd',
)

install_data(
  'data/session/kajo.desktop',
  'data/session/kajo-debug.desktop',
  'data/session/kajo-niri.desktop',
  install_dir: get_option('datadir') / 'wayland-sessions',
)

install_data(
  'data/session/kajo-portals.conf',
  install_dir: get_option('datadir') / 'xdg-desktop-portal',
)

install_data(
  'data/session/kajo.portal',
  'data/session/kajo-files.portal',
  install_dir: get_option('datadir') / 'xdg-desktop-portal' / 'portals',
)

portal_service_conf = configuration_data()
portal_service_conf.set('BINDIR', get_option('prefix') / get_option('bindir'))
configure_file(
  input: 'data/session/org.freedesktop.impl.portal.desktop.kajo.Files.service.in',
  output: 'org.freedesktop.impl.portal.desktop.kajo.Files.service',
  configuration: portal_service_conf,
  install: true,
  install_dir: get_option('datadir') / 'dbus-1' / 'services',
)

if get_option('prefix').startswith('/usr')
  systemd_user_unit_dir = get_option('prefix') / 'lib' / 'systemd' / 'user'
else
  systemd_user_unit_dir = get_option('datadir') / 'systemd' / 'user'
endif

configure_file(
  input: 'data/systemd/kajo-files-portal.service.in',
  output: 'kajo-files-portal.service',
  configuration: portal_service_conf,
  install: true,
  install_dir: systemd_user_unit_dir,
)

configure_file(
  input: 'data/systemd/kajo-indexd.service.in',
  output: 'kajo-indexd.service',
  configuration: portal_service_conf,
  install: true,
  install_dir: systemd_user_unit_dir,
)

install_data(
  'data/systemd/kajo-comp.service',
  'data/systemd/kajo.service',
  'data/systemd/kajo-shutdown.target',
  install_dir: systemd_user_unit_dir,
)

install_subdir(
  'data/defaults',
  install_dir: get_option('datadir') / 'kajo' / 'defaults',
  strip_directory: true,
)

install_subdir(
  'data/icons',
  install_dir: get_option('datadir') / 'kajo' / 'icons',
  strip_directory: true,
)

install_subdir(
  'data/shaders',
  install_dir: get_option('datadir') / 'kajo' / 'shaders',
  strip_directory: true,
)

install_subdir(
  'data/ide',
  install_dir: get_option('datadir') / 'kajo' / 'ide',
  strip_directory: true,
)

install_data(
  'data/icons/kajo.svg',
  'data/icons/kajo-symbolic.svg',
  'data/icons/kajo-comp.svg',
  'data/icons/kajo-ide.svg',
  'data/icons/kajo-amiga.svg',
  'data/icons/kajo-files.svg',
  'data/icons/kajo-player.svg',
  'data/icons/kajo-mod.svg',
  'data/icons/kajo-web.svg',
  'data/icons/kajo-viewer.svg',
  'data/icons/kajo-monitor.svg',
  'data/icons/kajo-settings.svg',
  'data/icons/kajo-greeter.svg',
  install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'scalable' / 'apps',
)

# --- Automated Test Suite (meson test -C builddir) ---

test_config_exe = executable(
  'test-config',
  files('tests/test_config.c') + kajo_config_sources,
  dependencies: [gio_dep, json_glib_dep, m_dep],
  link_with: kajo_toml_lib,
  build_by_default: false,
)
test('config-roundtrip', test_config_exe,
  env: {'KAJO_SOURCE_ROOT': meson.project_source_root()})

test_fuzz_toml_exe = executable(
  'test-fuzz-toml-config',
  files('tests/fuzz/fuzz_toml_config.c') + kajo_config_sources,
  dependencies: [gio_dep, json_glib_dep, m_dep],
  link_with: kajo_toml_lib,
  build_by_default: false,
)
test('fuzz-toml-config', test_fuzz_toml_exe)

test_pam_exe = executable(
  'test-pam-auth',
  files('tests/test_pam_auth.c', 'src/lock/pam_auth.c'),
  dependencies: [gio_dep, pam_dep],
  build_by_default: false,
)
test('pam-auth', test_pam_exe)

test_idle_exe = executable(
  'test-idle-manager',
  files('tests/test_idle_manager.c', 'src/lock/idle_manager.c'),
  ext_idle_notify_header,
  ext_idle_notify_code,
  dependencies: [gtk4_dep, gtk4_wayland_dep, wayland_client_dep, gio_dep, gio_unix_dep],
  build_by_default: false,
)
test('idle-manager', test_idle_exe)

test_screensaver_lifecycle_exe = executable(
  'test-screensaver-lifecycle',
  files('tests/test_screensaver_lifecycle.c'),
  dependencies: [gtk4_dep, layer_shell_dep, gio_dep, m_dep],
  build_by_default: false,
)

test_notification_daemon_exe = executable(
  'test-notification-daemon',
  files('tests/test_notification_daemon.c'),
  dependencies: [gtk4_dep, layer_shell_dep, gio_dep, m_dep],
  build_by_default: false,
)

test_ipc_exe = executable(
  'test-ipc',
  files('tests/test_ipc.c', 'src/ipc/socket.c', 'src/ipc/ipc_client.c'),
  dependencies: [gtk4_dep, gio_dep, gio_unix_dep],
  build_by_default: false,
)
test('ipc-socket', test_ipc_exe)

test_autohide_exe = executable(
  'test-autohide',
  files('tests/test_autohide.c', 'src/autohide.c') + kajo_config_sources,
  dependencies: [layer_shell_dep, gtk4_dep, json_glib_dep, gio_dep],
  link_with: kajo_toml_lib,
  build_by_default: false,
)
test('autohide-state', test_autohide_exe)

test_greetd_exe = executable(
  'test-greetd-ipc',
  files('tests/test_greetd_ipc.c', 'src/greeter/greetd_ipc.c', 'src/greeter/greeter_users.c'),
  dependencies: [gio_dep, gio_unix_dep, json_glib_dep],
  build_by_default: false,
)
test('greetd-ipc', test_greetd_exe)

test_greeter_lifecycle_exe = executable(
  'test-greeter-lifecycle',
  files('tests/test_greeter_lifecycle.c', 'src/lock/auth_ui_helpers.c', 'src/greeter/greeter_users.c'),
  dependencies: [gtk4_dep, layer_shell_dep, gio_dep, json_glib_dep],
  build_by_default: false,
)

widget_sources = kajo_config_sources + files(
  'src/audio/pa_conn.c',
  'src/theme.c',
  'src/icons.c',
  'src/common/alive_token.c',
  'src/common/spawn_detached.c',
  'src/dbus_helpers.c',
  'src/hardware/hw_caps.c',
  'src/hardware/kbd_backlight.c',
  'src/compositor/niri.c',
  'src/compositor/kajo_comp_ipc.c',
  'src/widgets/registry.c',
  'src/widgets/clock.c',
  'src/widgets/volume.c',
  'src/widgets/workspaces.c',
  'src/widgets/window.c',
  'src/widgets/keyboard-layout.c',
  'src/widgets/battery.c',
  'src/widgets/backlight.c',
  'src/widgets/cpu-mem.c',
  'src/widgets/custom-script.c',
  'src/widgets/power.c',
  'src/widgets/network.c',
  'src/widgets/bluetooth.c',
  'src/widgets/media.c',
  'src/widgets/idle-inhibitor.c',
  'src/widgets/dnd.c',
  'src/widgets/privacy.c',
  'src/widgets/tray.c',
  'src/widgets/launcher.c',
  'src/widgets/notifications.c',
  'src/widgets/control-center.c',
  'src/widgets/theme.c',
  'src/widgets/osk.c',
)

test_registry_exe = executable(
  'test-registry',
  files('tests/test_registry.c'),
  widget_sources,
  shell_resources,
  dependencies: [
    layer_shell_dep,
    gtk4_dep,
    json_glib_dep,
    gio_dep,
    gio_unix_dep,
    pulse_dep,
    pulse_glib_dep,
    m_dep,
  ],
  link_with: kajo_toml_lib,
  build_by_default: false,
)

test_icon_cache_and_widgets_exe = executable(
  'test-icon-cache-and-widgets',
  files(
    'tests/test_icon_cache_and_widgets.c',
    'src/icons.c',
    'src/widgets/window.c',
    'src/widgets/notifications.c',
    'src/widgets/workspaces.c',
    'src/launcher/launcher_surface.c',
    'src/vendor/tinyexpr/tinyexpr.c',
    'src/common/spawn_detached.c',
    'src/common/kajo_match.c',
  ),
  shell_resources,
  dependencies: [
    layer_shell_dep,
    gtk4_dep,
    json_glib_dep,
    gio_dep,
    gio_unix_dep,
    m_dep,
    kajo_search_dep,
  ],
  build_by_default: false,
)

test_cpu_mem_exe = executable(
  'test-cpu-mem',
  files(
    'tests/test_cpu_mem.c',
    'src/widgets/cpu-mem.c',
    'src/hardware/hw_caps.c',
    'src/common/alive_token.c',
    'src/common/spawn_detached.c',
    'src/compositor/kajo_comp_ipc.c',
  ),
  shell_resources,
  dependencies: [gtk4_dep, gio_dep, gio_unix_dep, json_glib_dep, m_dep],
  build_by_default: false,
)

test_osk_xkb_exe = executable(
  'test-osk-xkb',
  files('tests/test_osk_xkb.c', 'src/osk/osk_xkb.c'),
  dependencies: [gio_dep, xkbcommon_dep],
  build_by_default: false,
)
test('osk-xkb', test_osk_xkb_exe)

test_touch_gestures_exe = executable(
  'test-touch-gestures',
  files('tests/test_touch_gestures.c', 'src/hardware/touch_gestures.c'),
  dependencies: [layer_shell_dep, gtk4_dep, gtk4_wayland_dep, wayland_client_dep, gio_dep, gio_unix_dep, m_dep],
  build_by_default: false,
)
test('touch-gestures', test_touch_gestures_exe)

test_files_model_exe = executable(
  'test-files-model',
  files('tests/test_files_model.c', 'src/files/files_model.c', 'src/files/files_network.c', 'src/files/files_dnd.c', 'src/files/files_ops.c', 'src/files/files_ops_archive.c', 'src/files/files_diskimage.c', 'src/common/spawn_detached.c', 'src/common/kajo_match.c'),
  dependencies: [gtk4_dep, gio_dep, gio_unix_dep, archive_dep],
  build_by_default: false,
)
test('files-model', test_files_model_exe)

test_files_thumb_cache_exe = executable(
  'test-files-thumb-cache',
  files(
    'tests/test_files_thumb_cache.c',
    'src/files/files_thumb_cache.c',
    'src/common/alive_token.c',
  ),
  dependencies: [gtk4_dep, gio_dep],
  build_by_default: false,
)
test('files-thumb-cache', test_files_thumb_cache_exe)

test_portals_exe = executable(
  'test-portals',
  files(
    'tests/test_portals.c',
    'src/portal/portal_settings.c',
    'src/files/files_portal.c',
    'src/files/files_model.c',
    'src/files/files_network.c',
  ),
  dependencies: [gtk4_dep, gio_dep, gio_unix_dep, json_glib_dep, archive_dep, m_dep],
  link_with: kajo_core,
  build_by_default: false,
)
test('portals', test_portals_exe)

test_kajo_match_exe = executable(
  'test-kajo-match',
  files('tests/test_kajo_match.c', 'src/common/kajo_match.c'),
  dependencies: [gio_dep],
  build_by_default: false,
)
test('kajo-match', test_kajo_match_exe)

test_search_db_exe = executable(
  'test-search-db',
  files('tests/test_search_db.c'),
  dependencies: [kajo_search_dep],
  build_by_default: false,
)
test('search-db', test_search_db_exe,
  depends: [kajo_indexd_exe],
  env: {'KAJO_INDEXD_BIN': kajo_indexd_exe.full_path()},
  timeout: 30)

test_spawn_detached_exe = executable(
  'test-spawn-detached',
  files('tests/test_spawn_detached.c', 'src/common/spawn_detached.c'),
  dependencies: [gio_dep],
  build_by_default: false,
)
test('spawn-detached', test_spawn_detached_exe)

test_alive_token_exe = executable(
  'test-alive-token',
  files('tests/test_alive_token.c', 'src/common/alive_token.c', 'src/dbus_helpers.c'),
  dependencies: [gio_dep, gio_unix_dep],
  build_by_default: false,
)
test('alive-token', test_alive_token_exe)

test_player_queue_exe = executable(
  'test-player-queue',
  files('tests/test_player_queue.c', 'src/player/player_queue.c', 'src/player/player_mpv.c', 'src/common/kajo_match.c'),
  dependencies: [gtk4_dep, gio_dep, gio_unix_dep, mpv_dep, egl_dep, glesv2_dep, m_dep],
  build_by_default: false,
)
test('player-queue', test_player_queue_exe)

test_cast_exe = executable(
  'test-cast',
  files('tests/test_cast.c'),
  dependencies: [kajo_cast_core_dep, kajo_cast_av_dep],
  build_by_default: false,
)
test('cast', test_cast_exe, timeout: 60)

test_niri_exe = executable(
  'test-niri',
  files('tests/test_niri.c', 'src/compositor/niri.c', 'src/compositor/kajo_comp_ipc.c'),
  dependencies: [gio_dep, gio_unix_dep, json_glib_dep],
  build_by_default: false,
)
test('niri-ipc', test_niri_exe)

test_ide_fsm_exe = executable(
  'test-ide-fsm',
  files('tests/test_ide_fsm.c', 'src/ide/ide_fsm.c', 'src/ide/ide_fsm_tables.c'),
  dependencies: [gio_dep],
  build_by_default: false,
)
test('ide-fsm', test_ide_fsm_exe)

test_ide_buffer_exe = executable(
  'test-ide-buffer',
  files(
    'tests/test_ide_buffer.c',
    'src/ide/ide_buffer.c',
    'src/ide/ide_syntax.c',
    'src/ide/ide_gutter.c',
    'src/ide/ide_tree.c',
    'src/ide/ide_picker.c',
    'src/ide/ide_search.c',
    'src/ide/ide_tasks.c',
    'src/ide/ide_native_exe.c',
    'src/ide/ide_fsm.c',
    'src/ide/ide_fsm_tables.c',
    'src/common/alive_token.c',
    'src/common/kajo_match.c',
  ),
  dependencies: [gtk4_dep, gtksourceview_dep, gio_dep, json_glib_dep, m_dep, ide_ts_dep],
  build_by_default: false,
)

test_ide_session_exe = executable(
  'test-ide-session',
  files(
    'tests/test_ide_session.c',
    'src/ide/ide_window.c',
    'src/ide/ide_window_ui.c',
    'src/ide/ide_actions.c',
    'src/ide/ide_lsp.c',
    'src/ide/ide_lsp_popovers.c',
    'src/ide/ide_lsp_actions.c',
    'src/ide/ide_dap.c',
    'src/ide/ide_dap_ui.c',
    'src/ide/ide_dap_client.c',
    'src/ide/ide_dap_launch.c',
    'src/ide/ide_dap_java.c',
    'src/ide/ide_agent_ipc.c',
    'src/ide/ide_strip_layout.c',
    'src/ide/ide_strip_graph.c',
    'src/ide/ide_strip_graph_ts.c',
    'src/ide/ide_strip_view.c',
    'src/ide/ide_strip_tiles.c',
    'src/ide/ide_strip_canvas.c',
    'src/comp/core/comp_spring.c',
    'src/compositor/niri.c',
  ),
  shell_resources,
  dependencies: [ide_core_dep],
  link_with: kajo_core,
  build_by_default: false,
)

test_dap_client_exe = executable(
  'test-dap-client',
  files('tests/test_dap_client.c', 'src/ide/ide_dap_client.c', 'src/ide/ide_dap_launch.c', 'src/ide/ide_native_exe.c', 'src/ide/ide_dap_java.c', 'src/ide/ide_lsp_servers.c', 'src/ide/ide_jsonrpc.c'),
  dependencies: [gio_dep, json_glib_dep],
  build_by_default: false,
)
test('dap-client', test_dap_client_exe, timeout: 60)

test_ide_tasks_exe = executable(
  'test-ide-tasks',
  files('tests/test_ide_tasks.c', 'src/ide/ide_tasks.c', 'src/ide/ide_native_exe.c'),
  dependencies: [gio_dep, json_glib_dep],
  build_by_default: false,
)
test('ide-tasks', test_ide_tasks_exe)

test_ide_ts_exe = executable(
  'test-ide-ts',
  files('tests/test_ide_ts.c'),
  dependencies: [gio_dep, ide_ts_dep],
  build_by_default: false,
)
test('ide-ts', test_ide_ts_exe)

test_lsp_client_exe = executable(
  'test-lsp-client',
  files('tests/test_lsp_client.c', 'src/ide/ide_lsp_client.c', 'src/ide/ide_lsp_servers.c', 'src/ide/ide_jsonrpc.c'),
  dependencies: [gio_dep, json_glib_dep],
  build_by_default: false,
)
test('lsp-client', test_lsp_client_exe, timeout: 60)

test_amiga_decode_exe = executable(
  'test-amiga-decode',
  files('tests/test_amiga_decode.c'),
  dependencies: [amiga_core_dep],
  build_by_default: false,
)
test('amiga-decode', test_amiga_decode_exe)

test_amiga_project_exe = executable(
  'test-amiga-project',
  files('tests/test_amiga_project.c'),
  dependencies: [amiga_core_dep],
  build_by_default: false,
)
test('amiga-project', test_amiga_project_exe)

test_amiga_adf_exe = executable(
  'test-amiga-adf',
  files('tests/test_amiga_adf.c'),
  dependencies: [amiga_core_dep],
  build_by_default: false,
)
test('amiga-adf', test_amiga_adf_exe)

test_amiga_build_exe = executable(
  'test-amiga-build',
  files('tests/test_amiga_build.c'),
  dependencies: [amiga_core_dep],
  build_by_default: false,
)
test('amiga-build', test_amiga_build_exe, timeout: 30)

test_amiga_rsp_exe = executable(
  'test-amiga-rsp',
  files('tests/test_amiga_rsp.c'),
  dependencies: [amiga_core_dep],
  build_by_default: false,
)
test('amiga-rsp', test_amiga_rsp_exe,
  env: {'KAJO_SOURCE_ROOT': meson.project_source_root()},
  timeout: 30)

test_amiga_symbols_exe = executable(
  'test-amiga-symbols',
  files('tests/test_amiga_symbols.c'),
  dependencies: [amiga_core_dep],
  build_by_default: false,
)
test('amiga-symbols', test_amiga_symbols_exe)

test_amiga_disasm_exe = executable(
  'test-amiga-disasm',
  files('tests/test_amiga_disasm.c'),
  dependencies: [amiga_core_dep],
  build_by_default: false,
)
test('amiga-disasm', test_amiga_disasm_exe)

test_amiga_runner_exe = executable(
  'test-amiga-runner',
  files('tests/test_amiga_runner.c'),
  dependencies: [amiga_core_dep],
  build_by_default: false,
)
test('amiga-runner', test_amiga_runner_exe, timeout: 30)

test_ide_ipc_exe = executable(
  'test-ide-ipc',
  files(
    'tests/test_ide_ipc.c',
    'src/ide/ide_lsp.c',
    'src/ide/ide_lsp_parse.c',
    'src/ide/ide_lsp_popovers.c',
    'src/ide/ide_lsp_actions.c',
    'src/ide/ide_lsp_client.c',
    'src/ide/ide_jsonrpc.c',
    'src/ide/ide_lsp_servers.c',
    'src/ide/ide_dap.c',
    'src/ide/ide_dap_ui.c',
    'src/ide/ide_dap_client.c',
    'src/ide/ide_dap_launch.c',
    'src/ide/ide_dap_java.c',
    'src/ide/ide_agent_ipc.c',
    'src/ide/ide_markdown.c',
    'src/ide/ide_markdown_embeds.c',
    'src/ide/ide_mermaid.c',
    'src/common/alive_token.c',
    'src/common/pdf_render.c',
    'src/common/spawn_detached.c',
    'src/common/kajo_match.c',
    'src/ide/ide_buffer.c',
    'src/ide/ide_syntax.c',
    'src/ide/ide_picker.c',
    'src/ide/ide_search.c',
    'src/ide/ide_tasks.c',
    'src/ide/ide_native_exe.c',
  ),
  dependencies: [gtk4_dep, gtksourceview_dep, json_glib_dep, gio_dep, gio_unix_dep, poppler_dep, archive_dep, m_dep, ide_ts_dep],
  build_by_default: false,
)

test_ide_strip_exe = executable(
  'test-ide-strip',
  files(
    'tests/test_ide_strip.c',
    'src/ide/ide_strip_layout.c',
    'src/comp/core/comp_spring.c',
  ),
  dependencies: [gio_dep, m_dep],
  build_by_default: false,
)
test('ide-strip', test_ide_strip_exe)

test_ide_strip_graph_exe = executable(
  'test-ide-strip-graph',
  files(
    'tests/test_ide_strip_graph.c',
    'src/ide/ide_strip_graph.c',
    'src/ide/ide_strip_graph_ts.c',
    'src/ide/ide_lsp.c',
    'src/ide/ide_lsp_parse.c',
    'src/ide/ide_lsp_popovers.c',
    'src/ide/ide_lsp_actions.c',
    'src/ide/ide_lsp_client.c',
    'src/ide/ide_jsonrpc.c',
    'src/ide/ide_lsp_servers.c',
    'src/common/alive_token.c',
    'src/common/kajo_match.c',
    'src/ide/ide_buffer.c',
    'src/ide/ide_syntax.c',
    'src/ide/ide_picker.c',
    'src/ide/ide_search.c',
    'src/ide/ide_tasks.c',
    'src/ide/ide_native_exe.c',
  ),
  dependencies: [gtk4_dep, gtksourceview_dep, json_glib_dep, gio_dep, gio_unix_dep, m_dep, ide_ts_dep],
  build_by_default: false,
)
test('ide-strip-graph', test_ide_strip_graph_exe, timeout: 60)

test_mod_router_exe = executable(
  'test-mod-router',
  files('tests/test_mod_router.c') + mod_engine_sources,
  dependencies: mod_engine_deps,
  build_by_default: false,
)
test('mod-router', test_mod_router_exe)

test_mod_index_exe = executable(
  'test-mod-index',
  files('tests/test_mod_index.c', 'src/mod/mod_index_enrich.c') + mod_engine_sources,
  dependencies: mod_engine_deps + [kajo_search_dep],
  build_by_default: false,
)
test('mod-index', test_mod_index_exe, timeout: 60)

test_viewer_model_exe = executable(
  'test-viewer-model',
  files(
    'tests/test_viewer_model.c',
    'src/viewer/viewer_model.c',
    'src/ide/ide_markdown.c',
    'src/ide/ide_markdown_embeds.c',
    'src/ide/ide_mermaid.c',
    'src/ide/ide_syntax.c',
    'src/common/pdf_render.c',
    'src/common/spawn_detached.c',
  ),
  dependencies: [gtk4_dep, gtksourceview_dep, gio_dep, poppler_dep, archive_dep, m_dep, ide_ts_dep],
  build_by_default: false,
)
test('viewer-model', test_viewer_model_exe)

test_monitor_exe = executable(
  'test-monitor',
  files(
    'tests/test_monitor.c',
    'src/monitor/monitor_sys.c',
    'src/monitor/monitor_graph.c',
    'src/monitor/monitor_window.c',
    'src/monitor/monitor_procs.c',
    'src/monitor/monitor_perf.c',
  ),
  shell_resources,
  dependencies: [gtk4_dep, json_glib_dep, gio_dep, gio_unix_dep, m_dep],
  link_with: kajo_core,
  build_by_default: false,
)
test('monitor', test_monitor_exe)

test_viewer_pdf_exe = executable(
  'test-viewer-pdf',
  files(
    'tests/test_viewer_pdf.c',
    'src/viewer/viewer_pdf.c',
    'src/viewer/viewer_sidebar.c',
    'src/viewer/viewer_model.c',
    'src/common/pdf_render.c',
    'src/common/spawn_detached.c',
  ),
  dependencies: [gtk4_dep, gio_dep, poppler_dep, m_dep],
  build_by_default: false,
)

test_window_lifecycle_exe = executable(
  'test-window-lifecycle',
  files(
    'tests/test_window_lifecycle.c',
    'src/viewer/viewer_window.c',
    'src/viewer/viewer_model.c',
    'src/viewer/viewer_sidebar.c',
    'src/viewer/viewer_pdf.c',
    'src/viewer/viewer_markdown.c',
    'src/viewer/viewer_image.c',
    'src/ide/ide_window.c',
    'src/ide/ide_window_ui.c',
    'src/ide/ide_actions.c',
    'src/ide/ide_editor_ops.c',
    'src/ide/ide_fsm.c',
    'src/ide/ide_fsm_tables.c',
    'src/ide/ide_buffer.c',
    'src/ide/ide_session.c',
    'src/ide/ide_syntax.c',
    'src/ide/ide_gutter.c',
    'src/ide/ide_tree.c',
    'src/ide/ide_picker.c',
    'src/ide/ide_search.c',
    'src/ide/ide_tasks.c',
    'src/ide/ide_native_exe.c',
    'src/ide/ide_lsp.c',
    'src/ide/ide_lsp_parse.c',
    'src/ide/ide_lsp_popovers.c',
    'src/ide/ide_lsp_actions.c',
    'src/ide/ide_lsp_client.c',
    'src/ide/ide_jsonrpc.c',
    'src/ide/ide_lsp_servers.c',
    'src/ide/ide_dap.c',
    'src/ide/ide_dap_ui.c',
    'src/ide/ide_dap_client.c',
    'src/ide/ide_dap_launch.c',
    'src/ide/ide_dap_java.c',
    'src/ide/ide_agent_ipc.c',
    'src/ide/ide_markdown.c',
    'src/ide/ide_markdown_embeds.c',
    'src/ide/ide_mermaid.c',
    'src/ide/ide_strip_layout.c',
    'src/ide/ide_strip_graph.c',
    'src/ide/ide_strip_graph_ts.c',
    'src/ide/ide_strip_view.c',
    'src/ide/ide_strip_tiles.c',
    'src/ide/ide_strip_canvas.c',
    'src/comp/core/comp_spring.c',
    'src/player/player_window.c',
    'src/player/player_popovers.c',
    'src/player/player_cast.c',
    'src/player/player_mpv.c',
    'src/player/player_queue.c',
    'src/player/player_mpris.c',
    'src/files/files_window.c',
    'src/files/files_window_views.c',
    'src/files/files_thumb_cache.c',
    'src/files/files_window_ctxmenu.c',
    'src/files/files_window_keys.c',
    'src/files/files_model.c',
    'src/files/files_network.c',
    'src/files/files_portal.c',
    'src/files/files_chooser.c',
    'src/files/files_ops.c',
    'src/files/files_ops_archive.c',
    'src/files/files_dnd.c',
    'src/files/files_diskimage.c',
    'src/files/files_sidebar.c',
    'src/files/files_quicklook.c',
    'src/files/files_quicklook_loaders.c',
    'src/common/pdf_render.c',
  ),
  shell_resources,
  c_args: viewer_c_args,
  dependencies: viewer_deps + [gtk4_wayland_dep, mpv_dep, egl_dep, glesv2_dep, kajo_cast_ui_dep, kajo_cast_av_dep],
  link_with: kajo_core,
  build_by_default: false,
)

test_amiga_lifecycle_exe = executable(
  'test-amiga-lifecycle',
  files('tests/test_amiga_lifecycle.c') + amiga_ui_lib_sources,
  shell_resources,
  dependencies: [ide_core_dep, amiga_core_dep],
  link_with: kajo_core,
  build_by_default: false,
)

test_kajo_chrome_exe = executable(
  'test-kajo-chrome',
  files('tests/test_kajo_chrome.c'),
  dependencies: [gtk4_dep, gio_dep],
  link_with: kajo_core,
  build_by_default: false,
)

test_web_model_exe = executable(
  'test-web-model',
  files('tests/test_web_model.c', 'src/web/web_storage.c') + web_core_sources + kajo_config_sources,
  dependencies: [gio_dep, json_glib_dep, sqlite3_dep, gcrypt_dep, m_dep],
  link_with: kajo_toml_lib,
  build_by_default: false,
)
test('web-model', test_web_model_exe)

if build_web_cef
  test_web_cef_adblock_exe = executable(
    'test-web-cef-adblock',
    files('tests/test_web_cef_adblock.cc', 'src/web_cef/cef_adblock.cc'),
    include_directories: include_directories('src'),
    cpp_args: ['-std=c++20'],
    override_options: ['cpp_std=c++20'],
    dependencies: [gio_dep, threads_dep],
    build_by_default: false,
  )
  test('web-cef-adblock', test_web_cef_adblock_exe)

  test_web_cef_core_exe = executable(
    'test-web-cef-core',
    files(
      'tests/test_web_cef_core.cc',
      'src/web_cef/cef_chrome_state.cc',
      'src/web_cef/cef_chrome_pages.cc',
      'src/web_cef/cef_prefs_helper.cc',
      'src/web_cef/cef_ipc.cc',
      'src/web_cef/cef_media_dl.cc',
      'src/web_cef/cef_media_proxy.cc',
      'src/web_cef/cef_notify.cc',
      'src/web_cef/cef_webapps.cc',
    ),
    include_directories: include_directories('src'),
    cpp_args: ['-std=c++20', '-isystem', cef_include_dir],
    override_options: ['cpp_std=c++20'],
    dependencies: [gio_dep, json_glib_dep, threads_dep],
    build_by_default: false,
  )
  test('web-cef-core', test_web_cef_core_exe)
endif

# ─── kajo-comp (compositor) ───────────────────────────────────────────────
# Pure core: no wlroots, Vulkan or GLib headers (spec §7.2.4). Built with the
# stricter warning set from spec §7.2.2; -Werror is applied here only.
comp_strict_args = [
  '-Wall', '-Wextra', '-Werror', '-Wshadow', '-Wnull-dereference', '-Wformat=2',
  '-Wstrict-prototypes', '-Wmissing-prototypes', '-Wconversion', '-Wsign-conversion',
  '-Wvla', '-Wundef', '-fno-common', '-D_POSIX_C_SOURCE=200809L',
] + cc.get_supported_arguments(['-ftrivial-auto-var-init=zero', '-fstack-protector-strong'])
comp_xkb_dep   = dependency('xkbcommon')
comp_pcre2_dep = dependency('libpcre2-8')
# The vendored TOML parser is third-party code: built without the strict set.
comp_toml_lib = kajo_toml_lib
comp_core_lib = static_library(
  'kajo-comp-core',
  files(
    'src/comp/core/comp_diag.c',
    'src/comp/core/comp_spring.c',
    'src/comp/core/comp_layout.c',
    'src/comp/core/comp_layout_float.c',
    'src/comp/core/comp_overview_core.c',
    'src/comp/core/comp_motion.c',
    'src/comp/core/comp_binds.c',
    'src/comp/core/comp_rules.c',
    'src/comp/core/comp_config.c',
    'src/comp/core/comp_config_effects.c',
    'src/comp/core/comp_fx_core.c',
    'src/comp/core/comp_chooser_state.c',
    'src/comp/core/comp_touch.c',
    'src/comp/core/comp_gesture.c',
  ),
  c_args: comp_strict_args,
  link_with: comp_toml_lib,
  dependencies: [m_dep, comp_xkb_dep, comp_pcre2_dep],
)
comp_core_dep = declare_dependency(link_with: [comp_core_lib, comp_toml_lib],
                                   dependencies: [m_dep, comp_xkb_dep, comp_pcre2_dep])

test_comp_spring_exe = executable(
  'test-comp-spring',
  files('tests/test_comp_spring.c'),
  dependencies: [comp_core_dep, gio_dep],
  build_by_default: false,
)
test('comp-spring', test_comp_spring_exe)

test_comp_layout_exe = executable(
  'test-comp-layout',
  files('tests/test_comp_layout.c'),
  dependencies: [comp_core_dep, gio_dep],
  build_by_default: false,
)
test('comp-layout', test_comp_layout_exe)

test_comp_motion_exe = executable(
  'test-comp-motion',
  files('tests/test_comp_motion.c'),
  dependencies: [comp_core_dep, gio_dep],
  build_by_default: false,
)
test('comp-motion', test_comp_motion_exe)

test_comp_config_exe = executable(
  'test-comp-config',
  files('tests/test_comp_config.c'),
  dependencies: [comp_core_dep, gio_dep],
  build_by_default: false,
)
test('comp-config', test_comp_config_exe,
  env: {'KAJO_SOURCE_ROOT': meson.project_source_root()})

test_comp_fx_core_exe = executable(
  'test-comp-fx-core',
  files('tests/test_comp_fx_core.c'),
  dependencies: [comp_core_dep, gio_dep],
  build_by_default: false,
)
test('comp-fx-core', test_comp_fx_core_exe)

# The compositor binary. System headers are included as -isystem so the strict
# warning set applies to our code only (spec §7.2.2).
#
# wlroots comes from Kajo's fork (subprojects/wlroots, a git submodule pinned at
# a kajo-* tag; docs/spec_wlroots_fork.md). It is built statically and never
# installed (install with --skip-subprojects). Upstream's defaults are kept
# (spec C1); features kajo-comp relies on are required so a missing dependency
# fails the build instead of silently dropping the feature (spec K4).
if get_option('wlroots') == 'fork'
  comp_wlroots_proj = subproject('wlroots', default_options: [
    'default_library=static',
    'examples=false',
    'werror=false',
    'xwayland=enabled',
    'session=enabled',
    'color-management=enabled',
  ])
  comp_wlroots_dep = comp_wlroots_proj.get_variable('wlroots').as_system()
else
  comp_wlroots_dep = dependency('wlroots-0.20', include_type: 'system', required: true)
endif
comp_have_kfx = comp_wlroots_dep.get_variable('have_kfx', default_value: 'false')

comp_fx_shader_headers = []
if comp_have_kfx == 'true'
  glslang = find_program('glslang', 'glslangValidator', required: true)
  fx_shader_inc = meson.current_source_dir() / 'src/comp/fx/shaders'
  comp_fx_shader_specs = [
    ['shadow.frag', 'shadow_frag.h', 'shadow_frag_spv'],
    ['dim.frag', 'dim_frag.h', 'dim_frag_spv'],
    ['blur_down.frag', 'blur_down_frag.h', 'blur_down_frag_spv'],
    ['blur_up.frag', 'blur_up_frag.h', 'blur_up_frag_spv'],
    ['glass.frag', 'glass_frag.h', 'glass_frag_spv'],
    ['glass_dual.frag', 'glass_dual_frag.h', 'glass_dual_frag_spv'],
    ['transition_single.frag', 'transition_single_frag.h', 'transition_single_frag_spv'],
    ['transition_resize.frag', 'transition_resize_frag.h', 'transition_resize_frag_spv'],
  ]
  foreach spec : comp_fx_shader_specs
    comp_fx_shader_headers += custom_target(
      spec[1],
      input: files('src/comp/fx/shaders' / spec[0]),
      output: spec[1],
      depend_files: files('src/comp/fx/shaders/fx_common.glsl'),
      command: [
        glslang, '-V', '-I' + fx_shader_inc, '@INPUT@',
        '-o', '@OUTPUT@', '--vn', spec[2], '--quiet',
      ],
    )
  endforeach
  comp_fx_sources = files(
    'src/comp/fx/fx_registry.c',
    'src/comp/fx/fx_runtime.c',
    'src/comp/fx/fx_shadow.c',
    'src/comp/fx/fx_dim.c',
    'src/comp/fx/fx_glass.c',
    'src/comp/fx/fx_transition.c',
  )
else
  comp_fx_sources = files('src/comp/fx/fx_stub.c')
endif
comp_wl_server_dep = dependency('wayland-server', include_type: 'system')
comp_talloc_dep = dependency('talloc', include_type: 'system')

wlr_layer_shell_server_h = custom_target(
  'wlr-layer-shell-unstable-v1-protocol.h',
  input: files('protocol/wlr-layer-shell-unstable-v1.xml'),
  output: 'wlr-layer-shell-unstable-v1-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
wlr_output_power_server_h = custom_target(
  'wlr-output-power-management-unstable-v1-protocol.h',
  input: files('protocol/wlr-output-power-management-unstable-v1.xml'),
  output: 'wlr-output-power-management-unstable-v1-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)

kajo_comp_exe = executable(
  'kajo-comp',
  files(
    'src/comp/main.c',
    'src/comp/comp_listen.c',
    'src/comp/comp_server.c',
    'src/comp/comp_output.c',
    'src/comp/comp_window.c',
    'src/comp/comp_window_chrome.c',
    'src/comp/comp_layer.c',
    'src/comp/comp_lock_idle.c',
    'src/comp/comp_protocols.c',
    'src/comp/comp_xwayland.c',
    'src/comp/comp_input.c',
    'src/comp/comp_drag.c',
    'src/comp/comp_ipc.c',
    'src/comp/comp_ipc_watch.c',
    'src/comp/comp_spawn.c',
    'src/comp/comp_text.c',
    'src/comp/comp_surface_mirror.c',
    'src/comp/comp_switcher.c',
    'src/comp/comp_overview.c',
    'src/comp/comp_scene_snapshot.c',
    'src/comp/comp_screenshot.c',
    'src/comp/comp_screenshot_ui.c',
  ),
  comp_fx_sources,
  comp_fx_shader_headers,
  wlr_layer_shell_server_h,
  wlr_output_power_server_h,
  c_args: comp_strict_args + ['-DWLR_USE_UNSTABLE'],
  dependencies: [comp_core_dep, comp_wlroots_dep, comp_wl_server_dep, comp_talloc_dep,
                 dependency('libinput', include_type: 'system'),
                 dependency('xkbcommon', include_type: 'system'),
                 dependency('cairo', include_type: 'system'),
                 dependency('pangocairo', include_type: 'system'),
                 dependency('libpng', include_type: 'system')],
  install: true,
)

xdg_shell_client_h = custom_target(
  'xdg-shell-client-protocol.h',
  input: wl_protocols_dir / 'stable/xdg-shell/xdg-shell.xml',
  output: 'xdg-shell-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
xdg_shell_client_c = custom_target(
  'xdg-shell-protocol.c',
  input: wl_protocols_dir / 'stable/xdg-shell/xdg-shell.xml',
  output: 'xdg-shell-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
xdg_dec_client_h = custom_target(
  'xdg-decoration-unstable-v1-client-protocol.h',
  input: wl_protocols_dir / 'unstable/xdg-decoration/xdg-decoration-unstable-v1.xml',
  output: 'xdg-decoration-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
xdg_dec_client_c = custom_target(
  'xdg-decoration-unstable-v1-protocol.c',
  input: wl_protocols_dir / 'unstable/xdg-decoration/xdg-decoration-unstable-v1.xml',
  output: 'xdg-decoration-unstable-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
spb_client_h = custom_target(
  'single-pixel-buffer-v1-client-protocol.h',
  input: wl_protocols_dir / 'staging/single-pixel-buffer/single-pixel-buffer-v1.xml',
  output: 'single-pixel-buffer-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
spb_client_c = custom_target(
  'single-pixel-buffer-v1-protocol.c',
  input: wl_protocols_dir / 'staging/single-pixel-buffer/single-pixel-buffer-v1.xml',
  output: 'single-pixel-buffer-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
wlr_layer_shell_client_h = custom_target(
  'wlr-layer-shell-unstable-v1-client-protocol.h',
  input: files('protocol/wlr-layer-shell-unstable-v1.xml'),
  output: 'wlr-layer-shell-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
wlr_layer_shell_client_c = custom_target(
  'wlr-layer-shell-unstable-v1-protocol.c',
  input: files('protocol/wlr-layer-shell-unstable-v1.xml'),
  output: 'wlr-layer-shell-unstable-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
ext_session_lock_client_h = custom_target(
  'ext-session-lock-v1-client-protocol.h',
  input: wl_protocols_dir / 'staging/ext-session-lock/ext-session-lock-v1.xml',
  output: 'ext-session-lock-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
ext_session_lock_client_c = custom_target(
  'ext-session-lock-v1-protocol.c',
  input: wl_protocols_dir / 'staging/ext-session-lock/ext-session-lock-v1.xml',
  output: 'ext-session-lock-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
viewporter_client_h = custom_target(
  'viewporter-client-protocol.h',
  input: wl_protocols_dir / 'stable/viewporter/viewporter.xml',
  output: 'viewporter-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
viewporter_client_c = custom_target(
  'viewporter-protocol.c',
  input: wl_protocols_dir / 'stable/viewporter/viewporter.xml',
  output: 'viewporter-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
color_mgmt_client_h = custom_target(
  'color-management-v1-client-protocol.h',
  input: wl_protocols_dir / 'staging/color-management/color-management-v1.xml',
  output: 'color-management-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)

comp_test_client_exe = executable(
  'comp-test-client',
  files('tests/comp/comp_test_client.c'),
  xdg_shell_client_h, xdg_shell_client_c,
  xdg_dec_client_h, xdg_dec_client_c,
  spb_client_h, spb_client_c,
  wlr_layer_shell_client_h, wlr_layer_shell_client_c,
  ext_session_lock_client_h, ext_session_lock_client_c,
  viewporter_client_h, viewporter_client_c,
  vkbd_header, vkbd_code,
  im_header, im_code,
  c_args: comp_strict_args,
  dependencies: [dependency('wayland-client', include_type: 'system'), comp_xkb_dep],
  build_by_default: false,
)
test_comp_fx_scene_exe = executable(
  'test-comp-fx-scene',
  files('tests/test_comp_fx_scene.c', 'src/comp/comp_scene_snapshot.c'),
  comp_fx_sources,
  comp_fx_shader_headers,
  c_args: comp_strict_args + ['-DWLR_USE_UNSTABLE'],
  dependencies: [comp_core_dep, comp_wlroots_dep, comp_wl_server_dep, comp_talloc_dep, gio_dep],
  build_by_default: false,
)
test('comp-fx-scene', test_comp_fx_scene_exe)

test_comp_hdr_exe = executable(
  'test-comp-hdr',
  files('tests/test_comp_hdr.c', 'src/comp/comp_scene_snapshot.c'),
  color_mgmt_client_h,
  comp_fx_sources,
  comp_fx_shader_headers,
  c_args: comp_strict_args + ['-DWLR_USE_UNSTABLE'],
  dependencies: [
    comp_core_dep,
    comp_wlroots_dep,
    comp_wl_server_dep,
    dependency('wayland-client', include_type: 'system'),
    comp_talloc_dep,
    gio_dep,
  ],
  build_by_default: false,
)
test('comp-hdr', test_comp_hdr_exe)

test_comp_window_info_exe = executable(
  'test-comp-window-info',
  files(
    'tests/test_comp_window_info.c',
    'src/comp/comp_listen.c',
    'src/comp/comp_server.c',
    'src/comp/comp_output.c',
    'src/comp/comp_window.c',
    'src/comp/comp_window_chrome.c',
    'src/comp/comp_layer.c',
    'src/comp/comp_lock_idle.c',
    'src/comp/comp_protocols.c',
    'src/comp/comp_xwayland.c',
    'src/comp/comp_input.c',
    'src/comp/comp_drag.c',
    'src/comp/comp_ipc.c',
    'src/comp/comp_ipc_watch.c',
    'src/comp/comp_spawn.c',
    'src/comp/comp_text.c',
    'src/comp/comp_surface_mirror.c',
    'src/comp/comp_switcher.c',
    'src/comp/comp_overview.c',
    'src/comp/comp_scene_snapshot.c',
    'src/comp/comp_screenshot.c',
    'src/comp/comp_screenshot_ui.c',
  ),
  comp_fx_sources,
  comp_fx_shader_headers,
  wlr_layer_shell_server_h,
  wlr_output_power_server_h,
  c_args: comp_strict_args + ['-DWLR_USE_UNSTABLE'],
  dependencies: [comp_core_dep, comp_wlroots_dep, comp_wl_server_dep, comp_talloc_dep,
                 dependency('libinput', include_type: 'system'),
                 dependency('xkbcommon', include_type: 'system'),
                 dependency('cairo', include_type: 'system'),
                 dependency('pangocairo', include_type: 'system'),
                 dependency('libpng', include_type: 'system'),
                 gio_dep],
  build_by_default: false,
)
test('comp-window-info', test_comp_window_info_exe)

test_comp_ipc_exe = executable(
  'test-comp-ipc',
  files(
    'tests/test_comp_ipc.c',
    'src/comp/comp_listen.c',
    'src/comp/comp_server.c',
    'src/comp/comp_output.c',
    'src/comp/comp_window.c',
    'src/comp/comp_window_chrome.c',
    'src/comp/comp_layer.c',
    'src/comp/comp_lock_idle.c',
    'src/comp/comp_protocols.c',
    'src/comp/comp_xwayland.c',
    'src/comp/comp_input.c',
    'src/comp/comp_drag.c',
    'src/comp/comp_ipc.c',
    'src/comp/comp_ipc_watch.c',
    'src/comp/comp_spawn.c',
    'src/comp/comp_text.c',
    'src/comp/comp_surface_mirror.c',
    'src/comp/comp_switcher.c',
    'src/comp/comp_overview.c',
    'src/comp/comp_scene_snapshot.c',
    'src/comp/comp_screenshot.c',
    'src/comp/comp_screenshot_ui.c',
  ),
  comp_fx_sources,
  comp_fx_shader_headers,
  wlr_layer_shell_server_h,
  wlr_output_power_server_h,
  c_args: comp_strict_args + ['-DWLR_USE_UNSTABLE'],
  dependencies: [comp_core_dep, comp_wlroots_dep, comp_wl_server_dep, comp_talloc_dep,
                 dependency('libinput', include_type: 'system'),
                 dependency('xkbcommon', include_type: 'system'),
                 dependency('cairo', include_type: 'system'),
                 dependency('pangocairo', include_type: 'system'),
                 dependency('libpng', include_type: 'system'),
                 gio_dep],
  build_by_default: false,
)
test('comp-ipc', test_comp_ipc_exe)

test('comp-headless', find_program('tests/comp/comp_headless_smoke.sh'),
  args: [kajo_comp_exe, comp_test_client_exe],
  depends: [kajo_comp_exe, comp_test_client_exe],
  timeout: 180,
)

# GTK/Wayland unit tests run inside an isolated headless kajo-comp session
# with D-Bus/portals disabled so they neither touch the live desktop nor
# silently skip GTK paths when invoked without a session display.
headless_gtk_runner = find_program('tests/run_headless_gtk_test.sh')
test('screensaver-lifecycle', headless_gtk_runner,
  args: [kajo_comp_exe, test_screensaver_lifecycle_exe],
  depends: [kajo_comp_exe, test_screensaver_lifecycle_exe],
)
test('notification-daemon', headless_gtk_runner,
  args: [kajo_comp_exe, test_notification_daemon_exe],
  depends: [kajo_comp_exe, test_notification_daemon_exe],
)
test('greeter-lifecycle', headless_gtk_runner,
  args: [kajo_comp_exe, test_greeter_lifecycle_exe],
  depends: [kajo_comp_exe, test_greeter_lifecycle_exe],
)
test('widget-registry', headless_gtk_runner,
  args: [kajo_comp_exe, test_registry_exe],
  depends: [kajo_comp_exe, test_registry_exe],
)
test('icon-cache-and-widgets', headless_gtk_runner,
  args: [kajo_comp_exe, test_icon_cache_and_widgets_exe],
  depends: [kajo_comp_exe, test_icon_cache_and_widgets_exe],
)
test('cpu-mem', headless_gtk_runner,
  args: [kajo_comp_exe, test_cpu_mem_exe],
  depends: [kajo_comp_exe, test_cpu_mem_exe],
)
test('ide-buffer', headless_gtk_runner,
  args: [kajo_comp_exe, test_ide_buffer_exe],
  depends: [kajo_comp_exe, test_ide_buffer_exe],
  env: {'KAJO_SOURCE_ROOT': meson.project_source_root()},
)
test('ide-session', headless_gtk_runner,
  args: [kajo_comp_exe, test_ide_session_exe],
  depends: [kajo_comp_exe, test_ide_session_exe],
  env: {'KAJO_SOURCE_ROOT': meson.project_source_root()},
)
test('ide-ipc', headless_gtk_runner,
  args: [kajo_comp_exe, test_ide_ipc_exe],
  depends: [kajo_comp_exe, test_ide_ipc_exe],
  timeout: 60,
)
test('viewer-pdf', headless_gtk_runner,
  args: [kajo_comp_exe, test_viewer_pdf_exe],
  depends: [kajo_comp_exe, test_viewer_pdf_exe],
  timeout: 60,
)
test('window-lifecycle', headless_gtk_runner,
  args: [kajo_comp_exe, test_window_lifecycle_exe],
  depends: [kajo_comp_exe, test_window_lifecycle_exe],
  timeout: 60,
)
test('amiga-lifecycle', headless_gtk_runner,
  args: [kajo_comp_exe, test_amiga_lifecycle_exe],
  depends: [kajo_comp_exe, test_amiga_lifecycle_exe],
  timeout: 60,
)
test('kajo-chrome', headless_gtk_runner,
  args: [kajo_comp_exe, test_kajo_chrome_exe],
  depends: [kajo_comp_exe, test_kajo_chrome_exe],
  timeout: 60,
)
if comp_have_kfx == 'true'
  test('comp-fx-shadow', find_program('tests/comp/comp_fx_shadow_test.sh'),
    args: [kajo_comp_exe, comp_test_client_exe],
    depends: [kajo_comp_exe, comp_test_client_exe],
    timeout: 180,
  )
endif

test('comp-audit', find_program('scripts/audit.sh'), args: ['comp'],
  workdir: meson.project_source_root())

# Fuzz targets, built here as corpus drivers (smoke tests). Real fuzzing: DEVELOPMENT.md.
test_fuzz_comp_layout_exe = executable(
  'test-fuzz-comp-layout',
  files('tests/fuzz/fuzz_comp_layout.c'),
  c_args: comp_strict_args,
  dependencies: [comp_core_dep],
  build_by_default: false,
)
test('fuzz-comp-layout', test_fuzz_comp_layout_exe)

test_fuzz_comp_config_exe = executable(
  'test-fuzz-comp-config',
  files('tests/fuzz/fuzz_comp_config.c'),
  c_args: comp_strict_args,
  dependencies: [comp_core_dep],
  build_by_default: false,
)
test('fuzz-comp-config', test_fuzz_comp_config_exe)

test_fuzz_ipc_socket_exe = executable(
  'test-fuzz-ipc-socket',
  files(
    'tests/fuzz/fuzz_ipc_socket.c',
    'src/comp/comp_listen.c',
    'src/comp/comp_server.c',
    'src/comp/comp_output.c',
    'src/comp/comp_window.c',
    'src/comp/comp_window_chrome.c',
    'src/comp/comp_layer.c',
    'src/comp/comp_lock_idle.c',
    'src/comp/comp_protocols.c',
    'src/comp/comp_xwayland.c',
    'src/comp/comp_input.c',
    'src/comp/comp_drag.c',
    'src/comp/comp_ipc.c',
    'src/comp/comp_ipc_watch.c',
    'src/comp/comp_spawn.c',
    'src/comp/comp_text.c',
    'src/comp/comp_surface_mirror.c',
    'src/comp/comp_switcher.c',
    'src/comp/comp_overview.c',
    'src/comp/comp_scene_snapshot.c',
    'src/comp/comp_screenshot.c',
    'src/comp/comp_screenshot_ui.c',
  ),
  comp_fx_sources,
  comp_fx_shader_headers,
  wlr_layer_shell_server_h,
  wlr_output_power_server_h,
  c_args: comp_strict_args + ['-DWLR_USE_UNSTABLE'],
  dependencies: [comp_core_dep, comp_wlroots_dep, comp_wl_server_dep, comp_talloc_dep,
                 dependency('libinput', include_type: 'system'),
                 dependency('xkbcommon', include_type: 'system'),
                 dependency('cairo', include_type: 'system'),
                 dependency('pangocairo', include_type: 'system'),
                 dependency('libpng', include_type: 'system')],
  build_by_default: false,
)
test('fuzz-ipc-socket', test_fuzz_ipc_socket_exe)

gnome.post_install(
  update_desktop_database: true,
)

