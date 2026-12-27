#ifndef PS2_REMOVABLE_BOOT_H
#define PS2_REMOVABLE_BOOT_H

#include <ps2_filesystem_driver.h>
#include <ps2_irx_module.h>

EXTERN_PS2_IRX_MODULE(mx4sio_bd);

/* Limit the extra delay before falling back to MX4SIO on shared paths. */
enum { PS2_USB_PROBE_ATTEMPTS = 50 };
bool ps2_wait_for_path(const char *path, int attempts);

/* Return whether the MX4SIO initialization path ran, including any
 * dependencies that need cleanup if the adapter itself failed to load. */
static inline bool ps2_boot_init_removable(enum BootDeviceIDs device, char *cwd)
{
    bool mass = device == BOOT_DEVICE_MASS || device == BOOT_DEVICE_MASS0 ||
                device == BOOT_DEVICE_MASS1;
    enum USB_INIT_STATUS usb = init_usb_driver(true);

    /* BDM exposes both transports as massN:. Give USB time to mount before
     * starting MX4SIO: its periodic card detection can block PADMAN on SIO2
     * even when no adapter is present. Explicit mx4sio: paths still load it. */
    if (mass && usb >= 0 && ps2_wait_for_path(cwd, PS2_USB_PROBE_ATTEMPTS)) {
        ps2_irx_release(&ps2_irx_mx4sio_bd);
        return false;
    }

    init_mx4sio_driver(true);
    waitUntilDeviceIsReady(cwd);
    return true;
}

static inline void ps2_boot_deinit_removable(bool mx4sio_started)
{
    if (mx4sio_started) {
        /* USB owns the shared BDM stack. Unload both clients first. */
        deinit_mx4sio_driver(false);
        deinit_sio2man_driver();
    }
    deinit_usb_driver(true);
}

#endif
