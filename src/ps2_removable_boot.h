#ifndef PS2_REMOVABLE_BOOT_H
#define PS2_REMOVABLE_BOOT_H

#include "ps2_boot_transport.h"
#include <ps2_filesystem_driver.h>
#include <ps2_irx_module.h>

EXTERN_PS2_IRX_MODULE(mx4sio_bd);

/* Limit the extra delay before falling back to MX4SIO on shared paths. */
enum { PS2_USB_PROBE_ATTEMPTS = 50 };
bool ps2_wait_for_path(const char *path, int attempts);

/* Remember which initialization paths ran, including dependencies that
 * may need cleanup even when a transport failed to start. */
static inline enum ps2_boot_transport ps2_boot_init_removable(enum BootDeviceIDs device, char *cwd)
{
    enum ps2_boot_transport transport = ps2_staged_transport(device);
    if (transport == PS2_BOOT_USB || transport == PS2_BOOT_MX4SIO) {
        if (transport == PS2_BOOT_USB)
            init_usb_driver(true);
        else
            init_mx4sio_driver(true);
        if (device == BOOT_DEVICE_MASS1) {
            /* Loading a single provider can move mass1: to mass0:. Keep
             * both checks in the normal mount budget, original path first. */
            for (int i = 0; i < PS2_MOUNT_ATTEMPTS; ++i) {
                if (ps2_wait_for_path(cwd, 1) || ps2_try_renumbered_boot(cwd))
                    break;
            }
        } else {
            waitUntilDeviceIsReady(cwd);
        }
        return transport;
    }

    bool mass = device == BOOT_DEVICE_MASS || device == BOOT_DEVICE_MASS0 ||
                device == BOOT_DEVICE_MASS1;
    enum USB_INIT_STATUS usb = init_usb_driver(true);

    /* BDM exposes both transports as massN:. Give USB time to mount before
     * starting MX4SIO: its periodic card detection can block PADMAN on SIO2
     * even when no adapter is present. Explicit mx4sio: paths still load it. */
    if (mass && usb >= 0 && ps2_wait_for_path(cwd, PS2_USB_PROBE_ATTEMPTS)) {
        ps2_irx_release(&ps2_irx_mx4sio_bd);
        return PS2_BOOT_USB;
    }

    init_mx4sio_driver(true);
    waitUntilDeviceIsReady(cwd);
    return PS2_BOOT_BOTH;
}

static inline void ps2_boot_deinit_removable(enum ps2_boot_transport transport)
{
    if (transport == PS2_BOOT_MX4SIO) {
        deinit_mx4sio_driver(true);
        return;
    }
    if (transport == PS2_BOOT_BOTH) {
        /* USB owns the shared BDM stack. Unload both clients first. */
        deinit_mx4sio_driver(false);
        deinit_sio2man_driver();
    }
    if (transport != PS2_BOOT_UNDETECTED)
        deinit_usb_driver(true);
}

#endif
