#ifndef SHELL_HW_CAPS_PRIVATE_H
#define SHELL_HW_CAPS_PRIVATE_H

#include "hw_caps.h"

G_BEGIN_DECLS

typedef enum {
    SHELL_POWER_BACKEND_UNKNOWN = 0,
    SHELL_POWER_BACKEND_NONE,
    SHELL_POWER_BACKEND_RAPL,
    SHELL_POWER_BACKEND_HWMON,
    SHELL_POWER_BACKEND_BATTERY,
} ShellPowerBackendType;

/* Test hooks for deterministic sysfs root injection and cache inspection */
void                  shell_hw_caps_set_sysfs_root_for_test(const gchar *sysfs_root);
void                  shell_hw_caps_reset_rapl_cache_for_test(void);
ShellPowerBackendType shell_hw_caps_get_rapl_backend_for_test(void);
guint                 shell_hw_caps_get_rapl_probe_count_for_test(void);

G_END_DECLS

#endif /* SHELL_HW_CAPS_PRIVATE_H */
