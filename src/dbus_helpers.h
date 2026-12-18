#ifndef SHELL_DBUS_HELPERS_H
#define SHELL_DBUS_HELPERS_H

#include <gio/gio.h>

G_BEGIN_DECLS

typedef struct {
    char *name;
    char *path;
    char *icon;
    char *address;
    gboolean paired;
    gboolean connected;
} ShellBluetoothDevice;

void shell_bluetooth_device_free(ShellBluetoothDevice *dev);

/* Security class of a Wi-Fi access point, derived from NetworkManager's
 * Flags / WpaFlags / RsnFlags. */
typedef enum {
    SHELL_AP_SEC_OPEN = 0,
    SHELL_AP_SEC_PSK,          /* WPA/WPA2-Personal (also WPA2/WPA3 transitional) */
    SHELL_AP_SEC_SAE,          /* WPA3-Personal only */
    SHELL_AP_SEC_UNSUPPORTED   /* WEP or 802.1X enterprise: needs a profile made elsewhere */
} ShellApSecurity;

typedef struct {
    char *ssid;
    char *path;
    guint8 strength;
    gboolean active;
    ShellApSecurity security;
} ShellAccessPoint;

void shell_access_point_free(ShellAccessPoint *ap);

/* Result callback for shell_dbus_nm_connect_ap_async(). `error_message` is NULL on success. */
typedef void (*ShellNmConnectDone)(const char *error_message, gpointer user_data);

/* BlueZ Async Helpers (non-blocking) */
void shell_dbus_bluez_set_powered_async(gboolean powered);
void shell_dbus_bluez_get_powered_async(GCancellable *cancellable,
                                        GAsyncReadyCallback callback,
                                        gpointer user_data);
gboolean shell_dbus_bluez_get_powered_finish(GAsyncResult *res, GError **error);
void shell_dbus_bluez_device_action_async(const char *dev_path,
                                          const char *action,
                                          GCancellable *cancellable,
                                          GAsyncReadyCallback callback,
                                          gpointer user_data);
gboolean shell_dbus_bluez_device_action_finish(GAsyncResult *res, GError **error);

/* NetworkManager Async Helpers (non-blocking) */
void shell_dbus_nm_set_wireless_enabled_async(gboolean enabled);
void shell_dbus_nm_get_wireless_enabled_async(GCancellable *cancellable,
                                              GAsyncReadyCallback callback,
                                              gpointer user_data);
gboolean shell_dbus_nm_get_wireless_enabled_finish(GAsyncResult *res, GError **error);

void shell_dbus_nm_has_saved_connection_async(const char *ssid,
                                              GCancellable *cancellable,
                                              GAsyncReadyCallback callback,
                                              gpointer user_data);
gboolean shell_dbus_nm_has_saved_connection_finish(GAsyncResult *res, GError **error);

void shell_dbus_nm_get_access_points_async(GCancellable *cancellable,
                                           GAsyncReadyCallback callback,
                                           gpointer user_data);
GPtrArray *shell_dbus_nm_get_access_points_finish(GAsyncResult *res, GError **error);

/* Connects to an access point asynchronously: activates the saved profile for
 * `ssid` when one exists, otherwise creates one (open network, or WPA-PSK/SAE
 * with `passphrase`) via AddAndActivateConnection. `done` is always invoked
 * exactly once. */
void shell_dbus_nm_connect_ap_async(const char *ap_path,
                                    const char *ssid,
                                    ShellApSecurity security,
                                    const char *passphrase,
                                    ShellNmConnectDone done,
                                    gpointer user_data);
void shell_dbus_nm_connect_ap_cancellable_async(const char *ap_path,
                                                const char *ssid,
                                                ShellApSecurity security,
                                                const char *passphrase,
                                                GCancellable *cancellable,
                                                ShellNmConnectDone done,
                                                gpointer user_data);

G_END_DECLS

#endif /* SHELL_DBUS_HELPERS_H */
