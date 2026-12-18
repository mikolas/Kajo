#include "hw_caps.h"
#include "hw_caps_private.h"
#include "../compositor/kajo_comp_ipc.h"
#include <gio/gio.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static ShellHwCaps     *cached_caps = NULL;
static GDBusConnection *cached_system_bus = NULL;
static gchar           *cached_session_path = NULL;

static GMutex                rapl_mutex;
static ShellPowerBackendType rapl_backend = SHELL_POWER_BACKEND_UNKNOWN;
static gchar                *rapl_cached_path = NULL;
static GPtrArray            *rapl_hwmon_paths = NULL;
static guint64               rapl_prev_energy = 0;
static gint64                rapl_prev_time = 0;
static gdouble               rapl_last_watts = 0.0;
static gchar                *rapl_sysfs_root = NULL;
static guint                 rapl_probe_count = 0;

static void
rapl_cache_reset_locked(void)
{
    rapl_backend = SHELL_POWER_BACKEND_UNKNOWN;
    g_clear_pointer(&rapl_cached_path, g_free);
    g_clear_pointer(&rapl_hwmon_paths, g_ptr_array_unref);
    rapl_prev_energy = 0;
    rapl_prev_time = 0;
    rapl_last_watts = 0.0;
}

static gchar *
read_trimmed_file(const gchar *path)
{
    gchar *contents = NULL;
    if (!g_file_get_contents(path, &contents, NULL, NULL))
        return NULL;
    g_strstrip(contents);
    return contents;
}

static gint
read_int_file(const gchar *path)
{
    g_autofree gchar *str = read_trimmed_file(path);
    if (!str || !*str)
        return -1;
    return atoi(str);
}

static void
probe_display_backlight(ShellHwCaps *caps)
{
    GDir *dir = g_dir_open("/sys/class/backlight", 0, NULL);
    if (!dir)
        return;

    const gchar *entry;
    while ((entry = g_dir_read_name(dir)) != NULL) {
        g_autofree gchar *dev_dir = g_build_filename("/sys/class/backlight", entry, NULL);
        g_autofree gchar *max_path = g_build_filename(dev_dir, "max_brightness", NULL);
        gint max_val = read_int_file(max_path);
        if (max_val > 0) {
            caps->has_display_backlight = TRUE;
            caps->display_backlight_dir = g_strdup(dev_dir);
            caps->display_max_brightness = max_val;
            break;
        }
    }
    g_dir_close(dir);
}

static void
probe_iio_sensors(ShellHwCaps *caps)
{
    GDir *dir = g_dir_open("/sys/bus/iio/devices", 0, NULL);
    if (!dir)
        return;

    const gchar *entry;
    while ((entry = g_dir_read_name(dir)) != NULL) {
        if (!g_str_has_prefix(entry, "iio:device"))
            continue;

        g_autofree gchar *dev_dir = g_build_filename("/sys/bus/iio/devices", entry, NULL);
        g_autofree gchar *name_path = g_build_filename(dev_dir, "name", NULL);
        g_autofree gchar *name = read_trimmed_file(name_path);
        if (!name)
            continue;

        if (g_strcmp0(name, "hinge") == 0) {
            g_autofree gchar *angl_path = g_build_filename(dev_dir, "in_angl0_raw", NULL);
            if (g_file_test(angl_path, G_FILE_TEST_EXISTS)) {
                caps->has_hinge_sensor = TRUE;
                g_free(caps->hinge_angle_path);
                caps->hinge_angle_path = g_strdup(angl_path);
            }
        } else if (g_strcmp0(name, "accel_3d") == 0) {
            caps->has_accel_sensor = TRUE;
            g_free(caps->accel_iio_dir);
            caps->accel_iio_dir = g_strdup(dev_dir);
        }
    }
    g_dir_close(dir);
}

static gboolean
uevent_has_direct_prop(const gchar *dev_dir)
{
    g_autofree gchar *uevent_path = g_build_filename(dev_dir, "uevent", NULL);
    g_autofree gchar *contents = NULL;
    if (!g_file_get_contents(uevent_path, &contents, NULL, NULL))
        return FALSE;

    g_auto(GStrv) lines = g_strsplit(contents, "\n", -1);
    for (int i = 0; lines && lines[i]; i++) {
        if (g_str_has_prefix(lines[i], "PROP=")) {
            guint64 prop = g_ascii_strtoull(lines[i] + 5, NULL, 16);
            /* INPUT_PROP_DIRECT is bit 1 (value 0x2) */
            if ((prop & 0x2) != 0 && (prop & 0x1) == 0)
                return TRUE;
        }
    }
    return FALSE;
}

static void
probe_input_devices(ShellHwCaps *caps)
{
    GDir *dir = g_dir_open("/sys/class/input", 0, NULL);
    if (!dir)
        return;

    const gchar *entry;
    while ((entry = g_dir_read_name(dir)) != NULL) {
        if (!g_str_has_prefix(entry, "input"))
            continue;

        g_autofree gchar *dev_dir = g_build_filename("/sys/class/input", entry, NULL);
        g_autofree gchar *inhibit_path = g_build_filename(dev_dir, "inhibited", NULL);
        if (!g_file_test(inhibit_path, G_FILE_TEST_EXISTS))
            continue;

        g_autofree gchar *name_path = g_build_filename(dev_dir, "name", NULL);
        g_autofree gchar *phys_path = g_build_filename(dev_dir, "phys", NULL);
        g_autofree gchar *name = read_trimmed_file(name_path);
        g_autofree gchar *phys = read_trimmed_file(phys_path);
        if (!name)
            continue;

        /* 1. Built-in AT / Matrix Keyboard */
        if (g_strcmp0(name, "AT Translated Set 2 keyboard") == 0 ||
            (phys && g_str_has_prefix(phys, "isa0060/serio0"))) {
            caps->has_internal_kbd = TRUE;
            g_ptr_array_add(caps->kbd_inhibit_paths, g_strdup(inhibit_path));
            continue;
        }

        /* 2. Built-in Touchpad */
        if (strstr(name, "Touchpad") != NULL || strstr(name, "touchpad") != NULL) {
            caps->has_touchpad = TRUE;
            g_ptr_array_add(caps->touchpad_inhibit_paths, g_strdup(inhibit_path));
            continue;
        }

        /* 3. Built-in Finger Touchscreen (INPUT_PROP_DIRECT, excluding Stylus/Keyboard/Mouse/UNKNOWN) */
        if (uevent_has_direct_prop(dev_dir) &&
            !g_str_has_suffix(name, "Stylus") &&
            !g_str_has_suffix(name, "Pen") &&
            !g_str_has_suffix(name, "Keyboard") &&
            !g_str_has_suffix(name, "Mouse") &&
            !g_str_has_suffix(name, "UNKNOWN")) {
            caps->has_touchscreen = TRUE;
            g_ptr_array_add(caps->touchscreen_inhibit_paths, g_strdup(inhibit_path));
        }
    }
    g_dir_close(dir);
}

static void
probe_kbd_backlight(ShellHwCaps *caps)
{
    /* 1. Standard Linux LED class kbd_backlight */
    GDir *dir = g_dir_open("/sys/class/leds", 0, NULL);
    if (dir) {
        const gchar *entry;
        while ((entry = g_dir_read_name(dir)) != NULL) {
            if (strstr(entry, "kbd_backlight") != NULL) {
                g_autofree gchar *led_dir = g_build_filename("/sys/class/leds", entry, NULL);
                g_autofree gchar *max_path = g_build_filename(led_dir, "max_brightness", NULL);
                if (read_int_file(max_path) > 0) {
                    caps->kbd_bl_backend = KBD_BL_SYSFS_LEDS;
                    caps->kbd_led_dir = g_strdup(led_dir);
                    caps->has_kbd_timeout = FALSE;
                    g_dir_close(dir);
                    return;
                }
            }
        }
        g_dir_close(dir);
    }

    /* 2. HP Embedded Controller (HKBL 0x97 / HKBT 0x96 via /sys/kernel/debug/ec/ec0/io) */
    g_autofree gchar *vendor = read_trimmed_file("/sys/class/dmi/id/sys_vendor");
    if (vendor && (g_strcmp0(vendor, "HP") == 0 || g_strcmp0(vendor, "Hewlett-Packard") == 0)) {
        if (g_file_test("/sys/kernel/debug/ec/ec0/io", G_FILE_TEST_EXISTS) ||
            g_file_test("/sys/module/ec_sys", G_FILE_TEST_IS_DIR)) {
            caps->kbd_bl_backend = KBD_BL_HP_EC;
            caps->has_kbd_timeout = TRUE;
            return;
        }
    }

    caps->kbd_bl_backend = KBD_BL_NONE;
    caps->has_kbd_timeout = FALSE;
}

static void
free_hw_caps(ShellHwCaps *caps)
{
    if (!caps)
        return;
    g_free(caps->display_backlight_dir);
    g_free(caps->hinge_angle_path);
    g_free(caps->accel_iio_dir);
    if (caps->kbd_inhibit_paths)
        g_ptr_array_free(caps->kbd_inhibit_paths, TRUE);
    if (caps->touchpad_inhibit_paths)
        g_ptr_array_free(caps->touchpad_inhibit_paths, TRUE);
    if (caps->touchscreen_inhibit_paths)
        g_ptr_array_free(caps->touchscreen_inhibit_paths, TRUE);
    g_free(caps->kbd_led_dir);
    g_free(caps);
}

const ShellHwCaps *
shell_hw_caps_get(gboolean refresh)
{
    if (cached_caps && !refresh)
        return cached_caps;

    if (cached_caps) {
        free_hw_caps(cached_caps);
        cached_caps = NULL;
    }

    ShellHwCaps *caps = g_new0(ShellHwCaps, 1);
    caps->kbd_inhibit_paths = g_ptr_array_new_with_free_func(g_free);
    caps->touchpad_inhibit_paths = g_ptr_array_new_with_free_func(g_free);
    caps->touchscreen_inhibit_paths = g_ptr_array_new_with_free_func(g_free);

    probe_display_backlight(caps);
    probe_iio_sensors(caps);
    probe_input_devices(caps);
    probe_kbd_backlight(caps);

    cached_caps = caps;
    return cached_caps;
}

void
shell_hw_caps_cleanup(void)
{
    if (cached_caps) {
        free_hw_caps(cached_caps);
        cached_caps = NULL;
    }
    g_clear_pointer(&cached_session_path, g_free);
    g_clear_object(&cached_system_bus);

    g_mutex_lock(&rapl_mutex);
    rapl_cache_reset_locked();
    g_clear_pointer(&rapl_sysfs_root, g_free);
    rapl_probe_count = 0;
    g_mutex_unlock(&rapl_mutex);
}

gboolean
shell_hw_caps_read_hinge_angle_deg(const ShellHwCaps *caps, gdouble *out_deg)
{
    if (!caps || !caps->has_hinge_sensor || !caps->hinge_angle_path)
        return FALSE;

    g_autofree gchar *raw_str = read_trimmed_file(caps->hinge_angle_path);
    if (!raw_str || !*raw_str)
        return FALSE;

    gdouble val = g_ascii_strtod(raw_str, NULL);
    if (out_deg)
        *out_deg = val;
    return TRUE;
}

static gint
hdr_brightness_to_pct(gdouble b)
{
    gdouble clamped = CLAMP(b, 0.05, 1.0);
    gint pct = (gint)llround(1.0 + 99.0 * (clamped - 0.05) / 0.95);
    return CLAMP(pct, 1, 100);
}

static gdouble
pct_to_hdr_brightness(gint pct)
{
    gint clamped = CLAMP(pct, 1, 100);
    return 0.05 + 0.95 * ((gdouble)(clamped - 1) / 99.0);
}

static gboolean g_hdr_probe_in_flight = FALSE;
static gint64   g_hdr_last_probe_us   = 0;

static void
hdr_probe_thread_func(GTask        *task,
                      gpointer      source_object G_GNUC_UNUSED,
                      gpointer      task_data G_GNUC_UNUSED,
                      GCancellable *cancellable G_GNUC_UNUSED)
{
    gboolean hdr_active = FALSE;
    gdouble hdr_br = 1.0;
    if (kajo_comp_ipc_get_primary_hdr_brightness(&hdr_active, &hdr_br)) {
        kajo_comp_ipc_update_cached_hdr_brightness(TRUE, hdr_active, hdr_br);
    }
    g_task_return_boolean(task, TRUE);
}

static void
on_hdr_probe_done(GObject *source G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data G_GNUC_UNUSED)
{
    (void)g_task_propagate_boolean(G_TASK(res), NULL);
    g_hdr_probe_in_flight = FALSE;
}

static void
trigger_hdr_probe_async_if_needed(void)
{
    if (g_hdr_probe_in_flight)
        return;
    gint64 now = g_get_monotonic_time();
    if (g_hdr_last_probe_us != 0 && (now - g_hdr_last_probe_us) < 2000000)
        return;

    g_hdr_last_probe_us = now;
    g_hdr_probe_in_flight = TRUE;
    GTask *task = g_task_new(NULL, NULL, on_hdr_probe_done, NULL);
    g_task_run_in_thread(task, hdr_probe_thread_func);
    g_object_unref(task);
}

gint
shell_hw_caps_get_display_brightness_pct(const ShellHwCaps *caps)
{
    if (kajo_comp_ipc_available()) {
        gboolean hdr_active = FALSE;
        gdouble hdr_br = 1.0;
        if (kajo_comp_ipc_get_cached_hdr_brightness(&hdr_active, &hdr_br)) {
            if (hdr_active)
                return hdr_brightness_to_pct(hdr_br);
        } else {
            /* Populate cache asynchronously so 1 Hz ticks never block the main loop */
            trigger_hdr_probe_async_if_needed();
        }
    }

    if (!caps || !caps->has_display_backlight ||
        !caps->display_backlight_dir || caps->display_max_brightness <= 0)
        return -1;

    g_autofree gchar *cur_path = g_build_filename(caps->display_backlight_dir, "brightness", NULL);
    gint val = read_int_file(cur_path);
    if (val < 0)
        return -1;

    return (val * 100) / caps->display_max_brightness;
}

static gboolean
hw_caps_is_valid_session_path(const gchar *path)
{
    return path &&
           g_str_has_prefix(path, "/org/freedesktop/login1/session/") &&
           g_strcmp0(path, "/org/freedesktop/login1/session/auto") != 0;
}

static gboolean g_brightness_resolve_in_flight = FALSE;
static gchar   *g_pending_brightness_device    = NULL;
static guint32  g_pending_brightness_val       = 0;
static gboolean g_has_pending_brightness       = FALSE;

static void
on_login1_set_brightness_done(GObject *source, GAsyncResult *res, gpointer user_data G_GNUC_UNUSED)
{
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    (void)reply;
    if (err && !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        g_debug("hw_caps: login1 SetBrightness failed: %s (clearing cached session path)", err->message);
        g_clear_pointer(&cached_session_path, g_free);
    }
}

static void
dispatch_pending_login1_brightness(void)
{
    if (!g_has_pending_brightness || !cached_system_bus || !g_pending_brightness_device)
        return;

    const gchar *target_path = hw_caps_is_valid_session_path(cached_session_path)
        ? cached_session_path
        : "/org/freedesktop/login1/session/auto";

    g_autofree gchar *device_name = g_steal_pointer(&g_pending_brightness_device);
    guint32 val = g_pending_brightness_val;
    g_has_pending_brightness = FALSE;

    g_dbus_connection_call(
        cached_system_bus,
        "org.freedesktop.login1",
        target_path,
        "org.freedesktop.login1.Session",
        "SetBrightness",
        g_variant_new("(ssu)", "backlight", device_name, val),
        NULL, G_DBUS_CALL_FLAGS_NONE, 3000, NULL, on_login1_set_brightness_done, NULL);
}

static void
on_hw_caps_session_by_pid_ready(GObject *source, GAsyncResult *res, gpointer user_data G_GNUC_UNUSED)
{
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    g_brightness_resolve_in_flight = FALSE;

    if (reply) {
        const gchar *obj_path = NULL;
        g_variant_get(reply, "(&o)", &obj_path);
        if (hw_caps_is_valid_session_path(obj_path)) {
            g_free(cached_session_path);
            cached_session_path = g_strdup(obj_path);
        }
    }

    dispatch_pending_login1_brightness();
}

static void
on_hw_caps_seat_active_ready(GObject *source, GAsyncResult *res, gpointer user_data G_GNUC_UNUSED)
{
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);

    if (reply) {
        g_autoptr(GVariant) inner = NULL;
        g_variant_get(reply, "(v)", &inner);
        if (inner && g_variant_is_of_type(inner, G_VARIANT_TYPE("(so)"))) {
            const gchar *sid = NULL;
            const gchar *obj_path = NULL;
            g_variant_get(inner, "(&s&o)", &sid, &obj_path);
            if (hw_caps_is_valid_session_path(obj_path)) {
                g_free(cached_session_path);
                cached_session_path = g_strdup(obj_path);
                g_brightness_resolve_in_flight = FALSE;
                dispatch_pending_login1_brightness();
                return;
            }
        }
    }

    /* Fallback to GetSessionByPID(getpid()) */
    if (cached_system_bus) {
        g_dbus_connection_call(
            cached_system_bus,
            "org.freedesktop.login1",
            "/org/freedesktop/login1",
            "org.freedesktop.login1.Manager",
            "GetSessionByPID",
            g_variant_new("(u)", (guint32)getpid()),
            G_VARIANT_TYPE("(o)"),
            G_DBUS_CALL_FLAGS_NONE,
            2000,
            NULL,
            on_hw_caps_session_by_pid_ready,
            NULL);
    } else {
        g_brightness_resolve_in_flight = FALSE;
        g_clear_pointer(&g_pending_brightness_device, g_free);
        g_has_pending_brightness = FALSE;
    }
}

static void
on_hw_caps_get_session_ready(GObject *source, GAsyncResult *res, gpointer user_data G_GNUC_UNUSED)
{
    g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);

    if (reply) {
        const gchar *obj_path = NULL;
        g_variant_get(reply, "(&o)", &obj_path);
        if (hw_caps_is_valid_session_path(obj_path)) {
            g_free(cached_session_path);
            cached_session_path = g_strdup(obj_path);
            g_brightness_resolve_in_flight = FALSE;
            dispatch_pending_login1_brightness();
            return;
        }
    }

    if (cached_system_bus) {
        g_dbus_connection_call(
            cached_system_bus,
            "org.freedesktop.login1",
            "/org/freedesktop/login1/seat/seat0",
            "org.freedesktop.DBus.Properties",
            "Get",
            g_variant_new("(ss)", "org.freedesktop.login1.Seat", "ActiveSession"),
            G_VARIANT_TYPE("(v)"),
            G_DBUS_CALL_FLAGS_NONE,
            2000,
            NULL,
            on_hw_caps_seat_active_ready,
            NULL);
    } else {
        g_brightness_resolve_in_flight = FALSE;
        g_clear_pointer(&g_pending_brightness_device, g_free);
        g_has_pending_brightness = FALSE;
    }
}

static void
start_async_login1_session_resolve(void)
{
    if (!cached_system_bus || g_brightness_resolve_in_flight)
        return;

    g_brightness_resolve_in_flight = TRUE;
    const gchar *xdg_sid = g_getenv("XDG_SESSION_ID");
    if (xdg_sid && *xdg_sid) {
        g_dbus_connection_call(
            cached_system_bus,
            "org.freedesktop.login1",
            "/org/freedesktop/login1",
            "org.freedesktop.login1.Manager",
            "GetSession",
            g_variant_new("(s)", xdg_sid),
            G_VARIANT_TYPE("(o)"),
            G_DBUS_CALL_FLAGS_NONE,
            2000,
            NULL,
            on_hw_caps_get_session_ready,
            NULL);
    } else {
        g_dbus_connection_call(
            cached_system_bus,
            "org.freedesktop.login1",
            "/org/freedesktop/login1/seat/seat0",
            "org.freedesktop.DBus.Properties",
            "Get",
            g_variant_new("(ss)", "org.freedesktop.login1.Seat", "ActiveSession"),
            G_VARIANT_TYPE("(v)"),
            G_DBUS_CALL_FLAGS_NONE,
            2000,
            NULL,
            on_hw_caps_seat_active_ready,
            NULL);
    }
}

static void
on_hw_caps_system_bus_ready(GObject *source G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data G_GNUC_UNUSED)
{
    g_autoptr(GError) err = NULL;
    GDBusConnection *bus = g_bus_get_finish(res, &err);
    g_brightness_resolve_in_flight = FALSE;
    if (!bus) {
        g_clear_pointer(&g_pending_brightness_device, g_free);
        g_has_pending_brightness = FALSE;
        return;
    }

    if (!cached_system_bus)
        cached_system_bus = bus;
    else
        g_object_unref(bus);

    if (hw_caps_is_valid_session_path(cached_session_path)) {
        dispatch_pending_login1_brightness();
    } else {
        start_async_login1_session_resolve();
    }
}

gboolean
shell_hw_caps_set_display_brightness_pct(const ShellHwCaps *caps, gint pct)
{
    gint clamped = CLAMP(pct, 1, 100);
    if (kajo_comp_ipc_available()) {
        gboolean hdr_active = FALSE;
        if (kajo_comp_ipc_get_cached_hdr_brightness(&hdr_active, NULL) && hdr_active) {
            kajo_comp_ipc_set_output_brightness_async(NULL, pct_to_hdr_brightness(clamped));
            return TRUE;
        }
        if (!kajo_comp_ipc_get_cached_hdr_brightness(NULL, NULL)) {
            trigger_hdr_probe_async_if_needed();
        }
    }

    if (!caps || !caps->has_display_backlight ||
        !caps->display_backlight_dir || caps->display_max_brightness <= 0)
        return FALSE;

    gint val = (clamped * caps->display_max_brightness) / 100;
    if (val < 1)
        val = 1;

    g_free(g_pending_brightness_device);
    g_pending_brightness_device = g_path_get_basename(caps->display_backlight_dir);
    g_pending_brightness_val = (guint32)val;
    g_has_pending_brightness = TRUE;

    if (!cached_system_bus) {
        if (!g_brightness_resolve_in_flight) {
            g_brightness_resolve_in_flight = TRUE;
            g_bus_get(G_BUS_TYPE_SYSTEM, NULL, on_hw_caps_system_bus_ready, NULL);
        }
        return TRUE;
    }

    if (!hw_caps_is_valid_session_path(cached_session_path)) {
        start_async_login1_session_resolve();
        return TRUE;
    }

    dispatch_pending_login1_brightness();
    return TRUE;
}

void
shell_hw_caps_set_sysfs_root_for_test(const gchar *sysfs_root)
{
    g_mutex_lock(&rapl_mutex);
    g_free(rapl_sysfs_root);
    rapl_sysfs_root = sysfs_root ? g_strdup(sysfs_root) : NULL;
    rapl_cache_reset_locked();
    rapl_probe_count = 0;
    g_mutex_unlock(&rapl_mutex);
}

void
shell_hw_caps_reset_rapl_cache_for_test(void)
{
    g_mutex_lock(&rapl_mutex);
    rapl_cache_reset_locked();
    rapl_probe_count = 0;
    g_mutex_unlock(&rapl_mutex);
}

ShellPowerBackendType
shell_hw_caps_get_rapl_backend_for_test(void)
{
    g_mutex_lock(&rapl_mutex);
    ShellPowerBackendType backend = rapl_backend;
    g_mutex_unlock(&rapl_mutex);
    return backend;
}

guint
shell_hw_caps_get_rapl_probe_count_for_test(void)
{
    g_mutex_lock(&rapl_mutex);
    guint count = rapl_probe_count;
    g_mutex_unlock(&rapl_mutex);
    return count;
}

static gdouble
rapl_read_energy_locked(const gchar *path, gboolean *out_read_ok)
{
    g_autofree gchar *contents = NULL;
    if (!g_file_get_contents(path, &contents, NULL, NULL)) {
        if (out_read_ok)
            *out_read_ok = FALSE;
        return 0.0;
    }

    if (out_read_ok)
        *out_read_ok = TRUE;

    guint64 cur_energy = g_ascii_strtoull(contents, NULL, 10);
    if (cur_energy == 0)
        return 0.0;

    gint64 now = g_get_monotonic_time();
    if (rapl_prev_energy > 0 && rapl_prev_time > 0 && cur_energy >= rapl_prev_energy) {
        gdouble dt_sec = (gdouble)(now - rapl_prev_time) / 1000000.0;
        if (dt_sec > 0.1) {
            rapl_last_watts  = ((gdouble)(cur_energy - rapl_prev_energy) / 1000000.0) / dt_sec;
            rapl_prev_energy = cur_energy;
            rapl_prev_time   = now;
            return rapl_last_watts;
        }
        return rapl_last_watts;
    }

    rapl_prev_energy = cur_energy;
    rapl_prev_time   = now;
    return 0.0;
}

static gdouble
rapl_read_hwmon_rails_locked(GPtrArray *paths, gboolean *out_read_ok)
{
    guint64 total_microwatts = 0;
    gboolean any_failed = FALSE;

    for (guint i = 0; i < paths->len; i++) {
        const gchar *path = g_ptr_array_index(paths, i);
        g_autofree gchar *contents = NULL;
        if (!g_file_get_contents(path, &contents, NULL, NULL)) {
            any_failed = TRUE;
            continue;
        }
        guint64 microwatts = g_ascii_strtoull(contents, NULL, 10);
        if (microwatts > 0)
            total_microwatts += microwatts;
    }

    if (out_read_ok)
        *out_read_ok = !any_failed;

    return total_microwatts > 0 ? (gdouble)total_microwatts / 1000000.0 : 0.0;
}

static gdouble
rapl_read_battery_locked(const gchar *path, gboolean *out_read_ok)
{
    g_autofree gchar *contents = NULL;
    if (!g_file_get_contents(path, &contents, NULL, NULL)) {
        if (out_read_ok)
            *out_read_ok = FALSE;
        return 0.0;
    }

    if (out_read_ok)
        *out_read_ok = TRUE;

    guint64 microwatts = g_ascii_strtoull(contents, NULL, 10);
    return microwatts > 0 ? (gdouble)microwatts / 1000000.0 : 0.0;
}

static gdouble
rapl_probe_and_read_locked(void)
{
    const gchar *sys_root = rapl_sysfs_root ? rapl_sysfs_root : "/sys";
    rapl_probe_count++;

    static const char *rapl_rel_paths[] = {
        "class/powercap/intel-rapl/intel-rapl:0/energy_uj",
        "class/powercap/intel-rapl:0/energy_uj",
        "class/powercap/amd_energy/energy1_input",
        "class/powercap/intel-rapl/intel-rapl:1/energy_uj",
        NULL
    };

    for (int i = 0; rapl_rel_paths[i] != NULL; i++) {
        g_autofree gchar *path = g_build_filename(sys_root, rapl_rel_paths[i], NULL);
        g_autofree gchar *contents = NULL;
        if (g_file_get_contents(path, &contents, NULL, NULL)) {
            guint64 cur_energy = g_ascii_strtoull(contents, NULL, 10);
            if (cur_energy > 0) {
                rapl_backend = SHELL_POWER_BACKEND_RAPL;
                rapl_cached_path = g_steal_pointer(&path);
                rapl_prev_energy = cur_energy;
                rapl_prev_time   = g_get_monotonic_time();
                rapl_last_watts  = 0.0;
                return 0.0;
            }
        }
    }

    /* Fallback 1: HWMON instant power inputs (skipping GPU/NVMe sensors) */
    for (int h = 0; h < 12; h++) {
        g_autofree gchar *name_path = g_strdup_printf("%s/class/hwmon/hwmon%d/name", sys_root, h);
        g_autofree gchar *sensor_name = NULL;
        if (g_file_get_contents(name_path, &sensor_name, NULL, NULL)) {
            g_strstrip(sensor_name);
            if (g_strcmp0(sensor_name, "amdgpu") == 0 ||
                g_strcmp0(sensor_name, "nvidia") == 0 ||
                g_strcmp0(sensor_name, "nouveau") == 0 ||
                g_strcmp0(sensor_name, "nvme") == 0) {
                continue;
            }
        }

        guint64 total_microwatts = 0;
        g_autoptr(GPtrArray) found_paths = g_ptr_array_new_with_free_func(g_free);

        for (int p = 1; p <= 4; p++) {
            g_autofree gchar *hwmon_path = g_strdup_printf("%s/class/hwmon/hwmon%d/power%d_input", sys_root, h, p);
            g_autofree gchar *contents = NULL;
            if (g_file_get_contents(hwmon_path, &contents, NULL, NULL)) {
                guint64 microwatts = g_ascii_strtoull(contents, NULL, 10);
                if (microwatts > 0) {
                    total_microwatts += microwatts;
                    g_ptr_array_add(found_paths, g_steal_pointer(&hwmon_path));
                }
            }
        }

        if (found_paths->len > 0 && total_microwatts > 0) {
            rapl_backend = SHELL_POWER_BACKEND_HWMON;
            rapl_hwmon_paths = g_steal_pointer(&found_paths);
            return (gdouble)total_microwatts / 1000000.0;
        }
    }

    /* Fallback 2: Laptop power supply battery power_now */
    static const char *bat_rel_paths[] = {
        "class/power_supply/BAT0/power_now",
        "class/power_supply/BAT1/power_now",
        NULL
    };
    g_autofree gchar *readable_bat_path = NULL;
    for (int b = 0; bat_rel_paths[b] != NULL; b++) {
        g_autofree gchar *path = g_build_filename(sys_root, bat_rel_paths[b], NULL);
        g_autofree gchar *contents = NULL;
        if (g_file_get_contents(path, &contents, NULL, NULL)) {
            guint64 microwatts = g_ascii_strtoull(contents, NULL, 10);
            if (microwatts > 0) {
                rapl_backend = SHELL_POWER_BACKEND_BATTERY;
                rapl_cached_path = g_steal_pointer(&path);
                return (gdouble)microwatts / 1000000.0;
            }
            if (!readable_bat_path)
                readable_bat_path = g_steal_pointer(&path);
        }
    }

    if (readable_bat_path) {
        rapl_backend = SHELL_POWER_BACKEND_BATTERY;
        rapl_cached_path = g_steal_pointer(&readable_bat_path);
        return 0.0;
    }

    rapl_backend = SHELL_POWER_BACKEND_NONE;
    return 0.0;
}

gdouble
shell_hw_caps_read_rapl_watts(void)
{
    g_mutex_lock(&rapl_mutex);

    gdouble watts = 0.0;
    gboolean read_ok = TRUE;

    switch (rapl_backend) {
    case SHELL_POWER_BACKEND_NONE:
        watts = 0.0;
        break;
    case SHELL_POWER_BACKEND_RAPL:
        watts = rapl_read_energy_locked(rapl_cached_path, &read_ok);
        if (!read_ok)
            rapl_cache_reset_locked();
        break;
    case SHELL_POWER_BACKEND_HWMON:
        watts = rapl_read_hwmon_rails_locked(rapl_hwmon_paths, &read_ok);
        if (!read_ok)
            rapl_cache_reset_locked();
        break;
    case SHELL_POWER_BACKEND_BATTERY:
        watts = rapl_read_battery_locked(rapl_cached_path, &read_ok);
        if (!read_ok)
            rapl_cache_reset_locked();
        break;
    case SHELL_POWER_BACKEND_UNKNOWN:
    default:
        watts = rapl_probe_and_read_locked();
        break;
    }

    g_mutex_unlock(&rapl_mutex);
    return watts;
}
