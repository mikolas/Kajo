/* auth_ui_helpers.h — Shared GTK4 auth UI & logind helpers for kajo lock screen
 * and kajo-greeter.
 */
#ifndef KAJO_LOCK_AUTH_UI_HELPERS_H
#define KAJO_LOCK_AUTH_UI_HELPERS_H

#include <gio/gio.h>
#include <gtk/gtk.h>

G_BEGIN_DECLS

gboolean kajo_auth_password_entry_has_focus(GtkWidget *window,
                                            GtkWidget *password_entry);

void kajo_auth_focus_password_entry(GtkWidget *window,
                                    GtkWidget *password_entry);

/* Resets GtkPasswordEntry peek toggle back to masked mode and optionally clears text. */
void kajo_auth_reset_password_entry(GtkWidget *password_entry,
                                    gboolean   clear_text);

/* Invokes org.freedesktop.login1.Manager.<method_name>(TRUE) asynchronously with reply logging. */
void kajo_auth_call_logind_power(GDBusConnection *system_bus,
                                 const char      *method_name);

/* Builds the centered Hero Clock + Date vertical box used by lock & greeter surfaces. */
GtkWidget *kajo_auth_build_hero_clock(int         margin_bottom,
                                      GtkWidget **out_clock_label,
                                      GtkWidget **out_date_label);

/* Builds the circular/Metro avatar ring badge with tb-user-symbolic icon. */
GtkWidget *kajo_auth_build_avatar_badge(void);

G_END_DECLS

#endif /* KAJO_LOCK_AUTH_UI_HELPERS_H */
