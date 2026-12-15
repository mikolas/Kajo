#ifndef SHELL_CPU_MEM_PRIVATE_H
#define SHELL_CPU_MEM_PRIVATE_H

#include "widget.h"
#include <sys/types.h>

G_BEGIN_DECLS

#define CPU_MEM_TOP_PROCS 5

typedef struct {
    pid_t   pid;
    double  cpu_pct;
    guint64 mem_pages;
    gchar   name[64];
} CpuMemProcCandidate;

void      cpu_mem_top_procs_insert(CpuMemProcCandidate       *top,
                                   gint                      *top_count,
                                   gint                       max_count,
                                   const CpuMemProcCandidate *cand);

gboolean  cpu_mem_read_freq_cached(const gchar *sysfs_root,
                                   gboolean    *io_probed,
                                   GPtrArray  **io_paths,
                                   double      *out_max_ghz,
                                   double      *out_avg_ghz);

gboolean  cpu_mem_read_fan_rpm_cached(const gchar *sysfs_root,
                                      gboolean    *io_probed,
                                      gchar      **io_path,
                                      int         *out_rpm);

/* Test helpers for inspecting async lifecycle and coalescing */
gboolean   cpu_mem_widget_is_sample_in_flight(const ShellWidget *widget);
gboolean   cpu_mem_widget_is_sample_pending(const ShellWidget *widget);
gboolean   cpu_mem_widget_is_sample_pending_detailed(const ShellWidget *widget);
GtkWidget *cpu_mem_widget_get_panel_label(const ShellWidget *widget);
GtkWidget *cpu_mem_widget_get_popover(const ShellWidget *widget);
void       cpu_mem_widget_trigger_update(ShellWidget *widget, gboolean include_details);
void       cpu_mem_widget_set_worker_delay_us_for_test(guint delay_us);

G_END_DECLS

#endif /* SHELL_CPU_MEM_PRIVATE_H */
