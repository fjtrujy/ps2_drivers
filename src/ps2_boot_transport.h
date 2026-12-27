#ifndef PS2_BOOT_TRANSPORT_H
#define PS2_BOOT_TRANSPORT_H

#include <stdbool.h>
#include <ps2_boot_device.h>

enum ps2_boot_transport {
    PS2_BOOT_UNDETECTED,
    PS2_BOOT_USB,
    PS2_BOOT_MX4SIO,
    PS2_BOOT_BOTH
};

enum { PS2_MOUNT_ATTEMPTS = 500 };
bool ps2_try_renumbered_boot(const char *cwd);
enum ps2_boot_transport ps2_staged_transport(enum BootDeviceIDs device);

#endif
