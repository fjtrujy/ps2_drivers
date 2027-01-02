#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif

#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>

#include <ps2_boot_device.h>
#include <ps2_drivers_img.h>
#include <ps2_irx_image_format.h>

#include "ps2_drivers_img_internal.h"
#include "ps2_irx_ids.h"
#include "ps2_removable_boot.h"

#ifdef PS2_IRX_ID_MMCEMAN
#define FILESYSTEM_MODULES 17u
#else
#define FILESYSTEM_MODULES 16u
#endif

struct stage_case {
    const char *name;
    uint32_t requirements;
    size_t expected_modules;
};

struct boot_case {
    const char *path;
    enum BootDeviceIDs device;
    uint32_t expected_requirements;
};

static void consume_all_staged_modules(void)
{
    uint32_t id;

    for (id = 1u; id <= IRXIMG_MAX_ENTRIES; ++id)
        ps2_drivers_img_release_staged(id);
}

static int staged_module_present(uint32_t id)
{
    void *data = NULL;
    unsigned int size = 0;

    return ps2_drivers_img_get_staged(id, &data, &size) == 0 &&
           data != NULL && size != 0u;
}

/* Run the boot policy with simulated transport readiness and real staged
 * modules. U = USB, M = MX4SIO, P = USB probe, W = full wait. Lowercase marks teardown (s = SIO2MAN). */
const struct ps2_irx_module ps2_irx_mx4sio_bd = {PS2_IRX_ID_MX4SIO_BD, NULL, NULL};
static char calls[16];
static unsigned call_count;
static int usb_ok, usb_ready;

enum USB_INIT_STATUS init_usb_driver(bool dependencies)
{
    calls[call_count++] = dependencies ? 'U' : '?';
    return usb_ok ? USB_INIT_STATUS_IRX_OK : USB_INIT_STATUS_USBMASS_BD_IRX_ERROR;
}

bool ps2_wait_for_path(const char *path, int attempts)
{
    (void)path;
    if (attempts == 1) {
        calls[call_count++] = 'W';
        return true;
    }
    calls[call_count++] = attempts == 50 ? 'P' : '?';
    return usb_ready;
}

bool waitUntilDeviceIsReady(char *path)
{
    (void)path;
    calls[call_count++] = 'W';
    return usb_ready || strchr(calls, 'M') != NULL;
}

enum MX4SIO_INIT_STATUS init_mx4sio_driver(bool dependencies)
{
    calls[call_count++] = dependencies ? 'M' : '?';
    return MX4SIO_INIT_STATUS_OK;
}

void deinit_mx4sio_driver(bool dependencies) { calls[call_count++] = dependencies ? 'X' : 'm'; }
void deinit_sio2man_driver(void) { calls[call_count++] = 's'; }
void deinit_usb_driver(bool dependencies) { calls[call_count++] = dependencies ? 'u' : '?'; }

static const char *test_cwd = "/";
static const char *driver_name;
static int packed_name;

char *stage_test_getcwd(char *buf, size_t size)
{
    if (strlen(test_cwd) >= size)
        return NULL;
    return strcpy(buf, test_cwd);
}

int image_driver_name(FILE *file, char *name, unsigned int size)
{
    if (!file || !driver_name)
        return -1;
    if (packed_name) {
        int result = 0;
        memcpy(&result, driver_name, sizeof(result));
        return result;
    }
    snprintf(name, size, "%s", driver_name);
    return 0;
}

/* Emulate a second mass volume becoming the first after the IOP reset.
 * A directory with an unrelated image must not change the working path. */
static int check_renumbered_boot(void)
{
    char dir[] = "renumber-XXXXXX";
    if (!mkdtemp(dir) || chdir(dir) || mkdir("mass0:", 0700))
        return 1;
    const char *image = "mass0:/" PS2_DRIVERS_IMG_DEFAULT_PATH;
    FILE *invalid = fopen(image, "wb");
    if (!invalid || fclose(invalid) || ps2_try_renumbered_boot("mass1:/") ||
        unlink(image) || symlink("../../" PS2_DRIVERS_IMG_DEFAULT_PATH, image) ||
        !ps2_try_renumbered_boot("mass1:/") || access(PS2_DRIVERS_IMG_DEFAULT_PATH, R_OK))
        return 1;
    if (chdir("..") || unlink(image) || rmdir("mass0:") || chdir("..") || rmdir(dir))
        return 1;
    puts("Renumbered mass1: image selection passed");
    return 0;
}

static int check_detected_boot(void)
{
    static const struct {
        char path[32];
        const char *driver;
        int packed;
        uint32_t extra;
        const char *calls;
    } cases[] = {
        {"mass:/app", "usb", 0, 0, "UWu"},
        {"mass0:/", "usb", 1, PS2_DRIVER_REQ_JOYSTICK, "UWu"},
        {"mass1:/app", "sdc", 0, 0, "MWX"},
        {"mass:/app", "sdc", 1, PS2_DRIVER_REQ_USBD, "MWX"},
        {"mass0:/", "mx4sio", 0, 0, "MWX"},
        {"mass:/", "unknown", 0, 0, "UPMWmsu"},
        {"mass:/", NULL, 0, 0, "UPMWmsu"},
        {"mass:/", "usb", 0, PS2_DRIVER_REQ_MX4SIO, "UPMWmsu"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        char path[32];
        test_cwd = strcpy(path, cases[i].path);
        driver_name = cases[i].driver;
        packed_name = cases[i].packed;
        usb_ok = 1;
        usb_ready = 0;
        call_count = 0;
        memset(calls, 0, sizeof(calls));
        if (ps2_drivers_img_stage_default_for_current_boot(cases[i].extra))
            return 1;
        bool usb = strchr(cases[i].calls, 'U') != NULL;
        bool mx = strchr(cases[i].calls, 'M') != NULL;
        enum BootDeviceIDs device = getBootDeviceID(path);
        enum ps2_boot_transport started = ps2_boot_init_removable(device, path);
        ps2_boot_deinit_removable(started);
        if (strcmp(calls, cases[i].calls) ||
            staged_module_present(PS2_IRX_ID_USBMASS_BD) != usb ||
            staged_module_present(PS2_IRX_ID_MX4SIO_BD) != mx ||
            staged_module_present(PS2_IRX_ID_USBD) != (usb || (cases[i].extra & PS2_DRIVER_REQ_USBD)) ||
            staged_module_present(PS2_IRX_ID_SIO2MAN) != (mx || (cases[i].extra & PS2_DRIVER_REQ_JOYSTICK))) {
            fprintf(stderr, "transport case %zu: got %s expected %s\n", i, calls, cases[i].calls);
            return 1;
        }
        if (device == BOOT_DEVICE_MASS1 && check_renumbered_boot())
            return 1;
        ps2_drivers_img_discard_staged();
        if (ps2_staged_transport(device) != PS2_BOOT_UNDETECTED)
            return 1;
        if (device == BOOT_DEVICE_MASS1) {
            driver_name = "usb";
            if (ps2_drivers_img_restage_last() ||
                ps2_staged_transport(device) != PS2_BOOT_USB ||
                staged_module_present(PS2_IRX_ID_MX4SIO_BD))
                return 1;
            ps2_drivers_img_discard_staged();
        }
    }
    ps2_drivers_img_forget_source();
    test_cwd = "/";
    driver_name = NULL;
    puts("Pre-reset USB/MX4SIO transport detection tests passed");
    return 0;
}

static int check_removable_boot(void)
{
    static const struct {
        char path[32];
        uint32_t extra;
        int usb_ok, usb_ready;
        const char *expected;
    } cases[] = {
        {"mass:/", 0, 1, 1, "UPu"},
        {"mass0:/app", PS2_DRIVER_REQ_JOYSTICK | PS2_DRIVER_REQ_AUDIO, 1, 1, "UPu"},
        {"mass1:/app", PS2_DRIVER_REQ_MEMCARD, 1, 1, "UPu"},
        {"mass:/", PS2_DRIVER_REQ_SIO2MAN, 1, 1, "UPu"},
        {"mass:/", PS2_DRIVER_REQ_AUDIO, 1, 1, "UPu"},
        {"mass:/app", 0, 1, 0, "UPMWmsu"},
        {"mass0:/app", 0, 0, 0, "UMWmsu"},
        {"mx4sio:/", 0, 1, 1, "UMWmsu"},
        {"mx4sio0:/", 0, 1, 1, "UMWmsu"},
        {"mx4sio1:/", 0, 1, 1, "UMWmsu"},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        char path[sizeof(cases[i].path)];
        strcpy(path, cases[i].path);
        call_count = 0;
        memset(calls, 0, sizeof(calls));
        usb_ok = cases[i].usb_ok;
        usb_ready = cases[i].usb_ready;
        if (ps2_drivers_img_stage_default_for_path(path, cases[i].extra) != PS2_DRIVERS_IMG_OK)
            return 1;

        bool shared_sio2 = (cases[i].extra & (PS2_DRIVER_REQ_JOYSTICK |
            PS2_DRIVER_REQ_SIO2MAN | PS2_DRIVER_REQ_MEMCARD)) != 0;
        enum ps2_boot_transport started = ps2_boot_init_removable(getBootDeviceID(path), path);
        ps2_boot_deinit_removable(started);
        bool mx = started == PS2_BOOT_BOTH;
        /* The mock init calls do not consume modules. Only the unused
         * fallback should have been released, including unshared SIO2MAN. */
        if (strcmp(calls, cases[i].expected) != 0 ||
            staged_module_present(PS2_IRX_ID_MX4SIO_BD) != mx ||
            staged_module_present(PS2_IRX_ID_SIO2MAN) != (mx || shared_sio2) ||
            !staged_module_present(PS2_IRX_ID_BDM)) {
            fprintf(stderr, "removable boot failed: %s calls=%s expected=%s\n",
                    path, calls, cases[i].expected);
            return 1;
        }
        ps2_drivers_img_discard_staged();
    }
    ps2_drivers_img_forget_source();
    puts("USB/MX4SIO boot and fallback tests passed");
    return 0;
}

static int check_storage_dependency_isolation(const char *name)
{
    int is_hdd = strcmp(name, "hdd") == 0 || strcmp(name, "hdd-app") == 0;
    int is_all = strcmp(name, "filesystem") == 0;
    int is_ata = strcmp(name, "ata-bdm") == 0 || strcmp(name, "ata-bdm-app") == 0;

#ifdef PS2_IRX_ID_MMCEMAN
    if (strcmp(name, "mmce") == 0 &&
        (!staged_module_present(PS2_IRX_ID_MMCEMAN) ||
         !staged_module_present(PS2_IRX_ID_SIO2MAN) ||
         !staged_module_present(PS2_IRX_ID_IOMANX) ||
         !staged_module_present(PS2_IRX_ID_FILEXIO))) {
        fprintf(stderr, "MMCE staging lost required modules\n");
        return 1;
    }
#endif

    if (is_hdd &&
        (staged_module_present(PS2_IRX_ID_BDM) ||
         staged_module_present(PS2_IRX_ID_BDMFS_FATFS) ||
         !staged_module_present(PS2_IRX_ID_PS2ATAD) ||
         !staged_module_present(PS2_IRX_ID_PS2HDD) ||
         !staged_module_present(PS2_IRX_ID_PS2FS))) {
        fprintf(stderr, "%s contains incorrect HDD/BDM IRX dependencies\n", name);
        return 1;
    }

    if (is_all &&
        (!staged_module_present(PS2_IRX_ID_BDM) ||
         !staged_module_present(PS2_IRX_ID_BDMFS_FATFS))) {
        fprintf(stderr, "all-filesystem staging lost removable-storage IRXs\n");
        return 1;
    }
    if (is_ata &&
        (!staged_module_present(PS2_IRX_ID_ATA_BD) ||
         !staged_module_present(PS2_IRX_ID_BDM) ||
         !staged_module_present(PS2_IRX_ID_BDMFS_FATFS) ||
         !staged_module_present(PS2_IRX_ID_PS2DEV9) ||
         staged_module_present(PS2_IRX_ID_PS2ATAD) ||
         staged_module_present(PS2_IRX_ID_PS2HDD))) {
        fprintf(stderr, "%s contains incorrect ATA/BDM dependencies\n", name);
        return 1;
    }
    return 0;
}

static int check_boot_helpers(void)
{
    static const struct boot_case cases[] = {
        {"mmce:/apps/test.elf", BOOT_DEVICE_MMCE,
         PS2_DRIVER_REQ_FILEXIO | PS2_DRIVER_REQ_MMCE},
        {"mmce0:/apps/test.elf", BOOT_DEVICE_MMCE0,
         PS2_DRIVER_REQ_FILEXIO | PS2_DRIVER_REQ_MMCE},
        {"mmce1:/apps/test.elf", BOOT_DEVICE_MMCE1,
         PS2_DRIVER_REQ_FILEXIO | PS2_DRIVER_REQ_MMCE},
        {"mmce2:/bad", BOOT_DEVICE_UNKNOWN, PS2_DRIVER_REQ_FILEXIO},
        {"mmce10:/bad", BOOT_DEVICE_UNKNOWN, PS2_DRIVER_REQ_FILEXIO},
        {"mc0:/apps/test.elf", BOOT_DEVICE_MC0,
         PS2_DRIVER_REQ_FILEXIO | PS2_DRIVER_REQ_MEMCARD},
        {"mc1:/apps/test.elf", BOOT_DEVICE_MC1,
         PS2_DRIVER_REQ_FILEXIO | PS2_DRIVER_REQ_MEMCARD},
        {"cdrom0:/TEST.ELF;1", BOOT_DEVICE_CDROM,
         PS2_DRIVER_REQ_FILEXIO | PS2_DRIVER_REQ_CDFS},
        {"cdfs:/TEST.ELF", BOOT_DEVICE_CDFS,
         PS2_DRIVER_REQ_FILEXIO | PS2_DRIVER_REQ_CDFS},
        {"mass:/apps/test.elf", BOOT_DEVICE_MASS,
         PS2_DRIVER_REQ_FILEXIO | PS2_DRIVER_REQ_USB | PS2_DRIVER_REQ_MX4SIO},
        {"mass0:/apps/test.elf", BOOT_DEVICE_MASS0,
         PS2_DRIVER_REQ_FILEXIO | PS2_DRIVER_REQ_USB | PS2_DRIVER_REQ_MX4SIO},
        {"mass1:/apps/test.elf", BOOT_DEVICE_MASS1,
         PS2_DRIVER_REQ_FILEXIO | PS2_DRIVER_REQ_USB | PS2_DRIVER_REQ_MX4SIO},
        {"mx4sio:/apps/test.elf", BOOT_DEVICE_MX4SIO,
         PS2_DRIVER_REQ_FILEXIO | PS2_DRIVER_REQ_USB | PS2_DRIVER_REQ_MX4SIO},
        {"mx4sio0:/apps/test.elf", BOOT_DEVICE_MX4SIO0,
         PS2_DRIVER_REQ_FILEXIO | PS2_DRIVER_REQ_USB | PS2_DRIVER_REQ_MX4SIO},
        {"mx4sio1:/apps/test.elf", BOOT_DEVICE_MX4SIO1,
         PS2_DRIVER_REQ_FILEXIO | PS2_DRIVER_REQ_USB | PS2_DRIVER_REQ_MX4SIO},
        {"hdd:/apps/test.elf", BOOT_DEVICE_HDD,
         PS2_DRIVER_REQ_FILEXIO | PS2_DRIVER_REQ_POWEROFF | PS2_DRIVER_REQ_HDD},
        {"hdd0:/apps/test.elf", BOOT_DEVICE_HDD0,
         PS2_DRIVER_REQ_FILEXIO | PS2_DRIVER_REQ_POWEROFF | PS2_DRIVER_REQ_HDD},
        {"host:/apps/test.elf", BOOT_DEVICE_HOST, PS2_DRIVER_REQ_FILEXIO},
        {"host0:/apps/test.elf", BOOT_DEVICE_HOST0, PS2_DRIVER_REQ_FILEXIO},
        {"host1:/apps/test.elf", BOOT_DEVICE_HOST1, PS2_DRIVER_REQ_FILEXIO},
        {"/native/host/path/test.elf", BOOT_DEVICE_UNKNOWN, PS2_DRIVER_REQ_FILEXIO},
    };
    size_t i;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        uint32_t requirements = 0u;
        enum BootDeviceIDs device = getBootDeviceID(cases[i].path);
        int result;

        if (device != cases[i].device) {
            fprintf(stderr,
                    "boot path mismatch for %s: got=%d expected=%d\n",
                    cases[i].path,
                    (int)device,
                    (int)cases[i].device);
            return 1;
        }

        if (ps2_drivers_img_requirements_for_boot_device(device) !=
            cases[i].expected_requirements) {
            fprintf(stderr, "boot requirement mismatch for %s\n", cases[i].path);
            return 2;
        }

        result = ps2_drivers_img_requirements_for_path(
            cases[i].path,
            PS2_DRIVER_REQ_AUDIO,
            &requirements);
        if (result != PS2_DRIVERS_IMG_OK ||
            requirements != (cases[i].expected_requirements | PS2_DRIVER_REQ_AUDIO)) {
            fprintf(stderr,
                    "path requirement mismatch for %s: result=%d requirements=0x%08x\n",
                    cases[i].path,
                    result,
                    (unsigned int)requirements);
            return 3;
        }

        if (device != BOOT_DEVICE_UNKNOWN) {
            const char *root = rootDevicePath(device);

            if (root == NULL || root[0] == '\0' || getBootDeviceID(root) != device) {
                fprintf(stderr, "root path round-trip failed for device %d\n", (int)device);
                return 4;
            }
        }
    }

    return 0;
}

static int check_convenience_staging(void)
{
    int result;

    result = ps2_drivers_img_stage_default_for_boot_device(
        BOOT_DEVICE_HOST,
        PS2_DRIVER_REQ_AUDIO | PS2_DRIVER_REQ_JOYSTICK);
    if (result != PS2_DRIVERS_IMG_OK ||
        ps2_drivers_img_staged_modules() != 7u) {
        fprintf(stderr,
                "default boot-device staging failed: result=%d modules=%zu\n",
                result,
                ps2_drivers_img_staged_modules());
        return 1;
    }

    consume_all_staged_modules();
    if (ps2_drivers_img_staged_modules() != 0u ||
        ps2_drivers_img_staged_bytes() != 0u) {
        fprintf(stderr, "default helper execution-style release did not return to zero\n");
        return 2;
    }

    result = ps2_drivers_img_restage_last();
    if (result != PS2_DRIVERS_IMG_OK ||
        ps2_drivers_img_staged_modules() != 7u) {
        fprintf(stderr,
                "restage-last failed: result=%d modules=%zu\n",
                result,
                ps2_drivers_img_staged_modules());
        return 3;
    }
    ps2_drivers_img_discard_staged();

    result = ps2_drivers_img_stage_default_for_ata_bdm(PS2_DRIVER_REQ_AUDIO);
    if (result != PS2_DRIVERS_IMG_OK ||
        ps2_drivers_img_staged_modules() != 9u ||
        !staged_module_present(PS2_IRX_ID_ATA_BD)) {
        fprintf(stderr, "explicit ATA/BDM convenience staging failed\n");
        return 8;
    }
    ps2_drivers_img_discard_staged();

    result = ps2_drivers_img_stage_for_ata_bdm(
        PS2_DRIVERS_IMG_DEFAULT_PATH, PS2_DRIVER_REQ_AUDIO);
    if (result != PS2_DRIVERS_IMG_OK ||
        ps2_drivers_img_staged_modules() != 9u ||
        !staged_module_present(PS2_IRX_ID_ATA_BD)) {
        fprintf(stderr, "custom-path ATA/BDM staging failed\n");
        return 9;
    }
    ps2_drivers_img_discard_staged();

    result = ps2_drivers_img_stage_default_for_path(
        "mc0:/apps/test.elf",
        PS2_DRIVER_REQ_JOYSTICK);
    if (result != PS2_DRIVERS_IMG_OK ||
        ps2_drivers_img_staged_modules() != 7u) {
        fprintf(stderr,
                "default path staging failed: result=%d modules=%zu\n",
                result,
                ps2_drivers_img_staged_modules());
        return 4;
    }
    ps2_drivers_img_discard_staged();

    result = ps2_drivers_img_stage_default_for_current_boot(
        PS2_DRIVER_REQ_JOYSTICK);
    if (result != PS2_DRIVERS_IMG_OK ||
        ps2_drivers_img_staged_modules() != 5u) {
        fprintf(stderr,
                "default current-boot staging failed: result=%d modules=%zu\n",
                result,
                ps2_drivers_img_staged_modules());
        return 5;
    }
    ps2_drivers_img_discard_staged();

    result = ps2_drivers_img_stage_default_for_all_filesystems(
        PS2_DRIVER_REQ_AUDIO);
    if (result != PS2_DRIVERS_IMG_OK ||
        ps2_drivers_img_staged_modules() != FILESYSTEM_MODULES + 2u) {
        fprintf(stderr,
                "default all-filesystems staging failed: result=%d modules=%zu\n",
                result,
                ps2_drivers_img_staged_modules());
        return 6;
    }
    ps2_drivers_img_discard_staged();

    ps2_drivers_img_forget_source();
    if (ps2_drivers_img_restage_last() != PS2_DRIVERS_IMG_ERR_NO_SOURCE) {
        fprintf(stderr, "restage-last unexpectedly succeeded after forgetting source\n");
        return 7;
    }

    return 0;
}

int main(int argc, char **argv)
{
    static const struct stage_case cases[] = {
        {"sio2man", PS2_DRIVER_REQ_SIO2MAN, 1u},
        {"filexio", PS2_DRIVER_REQ_FILEXIO, 2u},
        {"memcard", PS2_DRIVER_REQ_MEMCARD, 3u},
        {"bdm", PS2_DRIVER_REQ_BDM, 2u},
        {"usbd", PS2_DRIVER_REQ_USBD, 1u},
        {"usb", PS2_DRIVER_REQ_USB, 4u},
        {"mx4sio", PS2_DRIVER_REQ_MX4SIO, 4u},
        {"cdfs", PS2_DRIVER_REQ_CDFS, 1u},
        {"dev9", PS2_DRIVER_REQ_DEV9, 1u},
        {"hdd", PS2_DRIVER_REQ_HDD, 6u},
        {"hdd+bdm", PS2_DRIVER_REQ_HDD | PS2_DRIVER_REQ_BDM, 8u},
        {"ata-bdm", PS2_DRIVER_REQ_ATA_BDM, 6u},
        {"ata-bdm-app", PS2_DRIVER_REQ_ATA_BDM | PS2_DRIVER_REQ_AUDIO | PS2_DRIVER_REQ_JOYSTICK, 11u},
        {"hdd-app", PS2_DRIVER_REQ_FILEXIO | PS2_DRIVER_REQ_HDD |
         PS2_DRIVER_REQ_POWEROFF | PS2_DRIVER_REQ_AUDIO |
         PS2_DRIVER_REQ_JOYSTICK, 12u},
        {"joystick", PS2_DRIVER_REQ_JOYSTICK, 3u},
        {"audio", PS2_DRIVER_REQ_AUDIO, 2u},
        {"poweroff", PS2_DRIVER_REQ_POWEROFF, 1u},
        {"mouse", PS2_DRIVER_REQ_MOUSE, 2u},
        {"keyboard", PS2_DRIVER_REQ_KEYBOARD, 2u},
        {"camera", PS2_DRIVER_REQ_CAMERA, 2u},
        {"netman", PS2_DRIVER_REQ_NETMAN, 1u},
        {"smap", PS2_DRIVER_REQ_SMAP, 1u},
        {"eeip", PS2_DRIVER_REQ_EEIP, 3u},
        {"iopip", PS2_DRIVER_REQ_IOPIP, 5u},
        {"cacheio", PS2_DRIVER_REQ_CACHEIO, 5u},
#ifdef PS2_IRX_ID_MMCEMAN
        {"mmce", PS2_DRIVER_REQ_MMCE, 4u},
#endif
        {"filesystem", PS2_DRIVER_REQ_FILESYSTEM_ALL, FILESYSTEM_MODULES},
    };
    size_t i;

    if (argc != 2) {
        fprintf(stderr, "usage: %s <ps2_drivers.irximg>\n", argv[0]);
        return 2;
    }

    if (strcmp(ps2_drivers_img_error_string(PS2_DRIVERS_IMG_ERR_OPEN),
               "failed to open IRX image") != 0 ||
        ps2_drivers_img_error_string(-999) == NULL) {
        fprintf(stderr, "error-string helper returned an unexpected result\n");
        return 3;
    }

#ifndef PS2_IRX_ID_MMCEMAN
    if (ps2_drivers_img_stage_for_path(argv[1], "mmce0:/app.elf", 0) !=
        PS2_DRIVERS_IMG_ERR_MISSING_MODULE) {
        fprintf(stderr, "missing MMCEMAN was not reported\n");
        return 4;
    }
#endif

    if (check_boot_helpers() != 0 || check_removable_boot() != 0 || check_detected_boot() != 0)
        return 4;

    if (ps2_drivers_img_requirements_for_ata_bdm(PS2_DRIVER_REQ_AUDIO) !=
            (PS2_DRIVER_REQ_FILEXIO | PS2_DRIVER_REQ_POWEROFF |
             PS2_DRIVER_REQ_ATA_BDM | PS2_DRIVER_REQ_AUDIO) ||
        ps2_drivers_img_stage(argv[1], PS2_DRIVER_REQ_HDD | PS2_DRIVER_REQ_ATA_BDM) !=
            PS2_DRIVERS_IMG_ERR_ARGUMENT) {
        fprintf(stderr, "ATA/BDM and APA/PFS driver modes were not distinguished\n");
        return 6;
    }

    if (ps2_drivers_img_restage(PS2_DRIVER_REQ_JOYSTICK) !=
            PS2_DRIVERS_IMG_ERR_NO_SOURCE ||
        ps2_drivers_img_restage_last() != PS2_DRIVERS_IMG_ERR_NO_SOURCE) {
        fprintf(stderr, "restage unexpectedly succeeded without a remembered source\n");
        return 5;
    }

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        size_t staged_bytes;
        int result = ps2_drivers_img_stage(argv[1], cases[i].requirements);

        if (result != PS2_DRIVERS_IMG_OK) {
            fprintf(stderr, "%s staging failed: %d\n", cases[i].name, result);
            return 10 + (int)i;
        }

        staged_bytes = ps2_drivers_img_staged_bytes();
        if (ps2_drivers_img_staged_modules() != cases[i].expected_modules ||
            staged_bytes == 0u) {
            fprintf(stderr,
                    "%s mismatch: modules=%zu bytes=%zu\n",
                    cases[i].name,
                    ps2_drivers_img_staged_modules(),
                    staged_bytes);
            return 40 + (int)i;
        }

        if (check_storage_dependency_isolation(cases[i].name) != 0)
            return 60 + (int)i;

        if (ps2_drivers_img_stage(argv[1], cases[i].requirements) !=
                PS2_DRIVERS_IMG_ERR_ALREADY_STAGED ||
            ps2_drivers_img_restage(cases[i].requirements) !=
                PS2_DRIVERS_IMG_ERR_ALREADY_STAGED ||
            ps2_drivers_img_restage_last() !=
                PS2_DRIVERS_IMG_ERR_ALREADY_STAGED) {
            fprintf(stderr, "%s duplicate staging was not rejected\n", cases[i].name);
            return 70 + (int)i;
        }

        printf("%s: modules=%zu bytes=%zu\n",
               cases[i].name,
               ps2_drivers_img_staged_modules(),
               staged_bytes);

        consume_all_staged_modules();
        if (ps2_drivers_img_staged_modules() != 0u ||
            ps2_drivers_img_staged_bytes() != 0u) {
            fprintf(stderr, "%s execution-style release did not return to zero\n", cases[i].name);
            return 100 + (int)i;
        }

        result = ps2_drivers_img_restage(cases[i].requirements);
        if (result != PS2_DRIVERS_IMG_OK ||
            ps2_drivers_img_staged_modules() != cases[i].expected_modules ||
            ps2_drivers_img_staged_bytes() != staged_bytes) {
            fprintf(stderr,
                    "%s restage mismatch: result=%d modules=%zu bytes=%zu\n",
                    cases[i].name,
                    result,
                    ps2_drivers_img_staged_modules(),
                    ps2_drivers_img_staged_bytes());
            return 130 + (int)i;
        }

        ps2_drivers_img_discard_staged();
    }

    if (ps2_drivers_img_stage(
            "__ps2_drivers_missing_image__.irximg",
            PS2_DRIVER_REQ_JOYSTICK) != PS2_DRIVERS_IMG_ERR_OPEN) {
        fprintf(stderr, "missing replacement image did not fail as expected\n");
        return 190;
    }

    if (ps2_drivers_img_restage(PS2_DRIVER_REQ_JOYSTICK) != PS2_DRIVERS_IMG_OK ||
        ps2_drivers_img_staged_modules() != 3u) {
        fprintf(stderr, "failed stage attempt replaced the remembered source\n");
        return 191;
    }
    ps2_drivers_img_discard_staged();

    ps2_drivers_img_forget_source();
    if (ps2_drivers_img_restage(PS2_DRIVER_REQ_JOYSTICK) !=
            PS2_DRIVERS_IMG_ERR_NO_SOURCE ||
        ps2_drivers_img_restage_last() !=
            PS2_DRIVERS_IMG_ERR_NO_SOURCE) {
        fprintf(stderr, "restage unexpectedly succeeded after forgetting the source\n");
        return 200;
    }

    if (check_convenience_staging() != 0)
        return 201;

    return 0;
}
