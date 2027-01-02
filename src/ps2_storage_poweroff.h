#ifndef PS2_STORAGE_POWEROFF_H
#define PS2_STORAGE_POWEROFF_H

#include <libpwroff.h>
#include <ps2_dev9_driver.h>

void ps2_hdd_prepare_poweroff(void);

/* Keep FileXio, DEV9 and ATA resident for the shutdown callbacks. */
static inline void ps2_storage_poweroff(void *arg)
{
    (void)arg;
    poweroff_dev9_driver();
    poweroffShutdown();
}

static inline void ps2_pfs_poweroff(void *arg)
{
    ps2_hdd_prepare_poweroff();
    ps2_storage_poweroff(arg);
}

#endif
