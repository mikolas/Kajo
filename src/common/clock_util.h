#ifndef KAJO_CLOCK_UTIL_H
#define KAJO_CLOCK_UTIL_H

#include <glib.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Compute milliseconds until the next local wall-clock minute boundary,
 * including a small 50ms cushion so that when the one-shot GLib timer fires,
 * g_date_time_new_now_local() is strictly inside the new minute.
 */
static inline guint
kajo_ms_until_next_minute(void)
{
    g_autoptr(GDateTime) now = g_date_time_new_now_local();
    if (!now)
        return 60000;

    gint sec  = g_date_time_get_second(now);
    gint usec = g_date_time_get_microsecond(now);

    gint64 rem_us = (gint64)(60 - sec) * G_USEC_PER_SEC - (gint64)usec;
    if (rem_us <= 0)
        rem_us = 60 * G_USEC_PER_SEC;

    return (guint)((rem_us + 999) / 1000) + 50;
}

#ifdef __cplusplus
}
#endif

#endif /* KAJO_CLOCK_UTIL_H */
