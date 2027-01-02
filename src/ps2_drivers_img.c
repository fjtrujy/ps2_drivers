#include <limits.h>
#ifdef __PS2__
#include <malloc.h>
#include <errno.h>
#define NEWLIB_PORT_AWARE 1
#include <fileXio.h>
#include <ps2sdkapi.h>
#include <sifrpc.h>
#include <usbhdfsd-common.h>
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <ps2_drivers_img.h>
#include <ps2_irx_image_format.h>
#include <ps2_irx_module.h>

#include "ps2_drivers_img_internal.h"
#include "ps2_irx_ids.h"
#include "ps2_boot_transport.h"

#define PS2_DRIVER_REQ_KNOWN_MASK ((1u << 23) - 1u)

struct ps2_irx_image_entry {
    uint32_t id;
    uint32_t offset;
    uint32_t size;
    uint32_t crc32;
    uint32_t flags;
};

struct ps2_irx_staged_module {
    uint32_t id;
    void *data;
    uint32_t size;
};

static struct ps2_irx_staged_module *g_staged_modules;
static size_t g_staged_capacity;
static size_t g_staged_count;
static size_t g_staged_bytes;
static char *g_image_path;
static uint32_t g_last_requirements;
static enum BootDeviceIDs g_source_device = BOOT_DEVICE_UNKNOWN;
static enum BootDeviceIDs g_staged_device = BOOT_DEVICE_UNKNOWN;
static enum ps2_boot_transport g_transport;
static uint32_t g_entry_table_crc;
static uint32_t g_image_size;

enum ps2_boot_transport ps2_staged_transport(enum BootDeviceIDs device)
{
    return device == g_staged_device ? g_transport : PS2_BOOT_UNDETECTED;
}

#ifdef PS2_IRXIMG_STAGE_TEST
char *stage_test_getcwd(char *buf, size_t size);
#define boot_getcwd stage_test_getcwd
int image_driver_name(FILE *file, char *name, unsigned int size);
#else
#define boot_getcwd getcwd
static int image_driver_name(FILE *file, char *name, unsigned int size)
{
    int fd = fileno(file);
    if (fd < 0)
        return -1;

    int result = _ps2sdk_ioctl2(fd, USBMASS_IOCTL_GET_DRIVERNAME, NULL, 0, name, size);
    if (result != -ENOSYS)
        return result;

    /* A launcher may leave a fileXio server but libc still uses fio.
     * Check once before fileXioInit, which otherwise waits indefinitely. */
    SifRpcClientData_t client = {0};
    int iop_fd = ps2sdk_get_iop_fd(fd);
    if (iop_fd < 0 || sceSifBindRpc(&client, FILEXIO_IRX, 0) < 0 || !client.server)
        return -1;

    /* Request the packed name directly, without changing libc's file
     * backend or installing an RPC client across the upcoming IOP reset. */
    struct fxio_ioctl2_packet packet __attribute__((aligned(64))) = {0};
    int reply[16] __attribute__((aligned(64))) = {0};
    packet.fd = iop_fd;
    packet.cmd = USBMASS_IOCTL_GET_DRIVERNAME;
    if (sceSifCallRpc(&client, FILEXIO_IOCTL2, 0, &packet, sizeof(packet),
                      reply, sizeof(int), NULL, NULL) < 0)
        return -1;
    return reply[0];
}
#endif

static enum ps2_boot_transport detect_transport(FILE *file, enum BootDeviceIDs device)
{
    char name[16] = {0};
    if (device != BOOT_DEVICE_MASS && device != BOOT_DEVICE_MASS0 &&
        device != BOOT_DEVICE_MASS1)
        return PS2_BOOT_UNDETECTED;

    int result = image_driver_name(file, name, sizeof(name));
    if (result < 0)
        return PS2_BOOT_UNDETECTED;
    /* Older BDM versions only return the first four bytes as an integer. */
    if (!name[0])
        memcpy(name, &result, sizeof(result));
    name[sizeof(name) - 1] = 0;
    if (strcmp(name, "usb") == 0)
        return PS2_BOOT_USB;
    /* MX4SIO's block device name is sdc, its path alias is mx4sio. */
    if (strcmp(name, "sdc") == 0 || strcmp(name, "mx4sio") == 0)
        return PS2_BOOT_MX4SIO;
    return PS2_BOOT_UNDETECTED;
}

const char *ps2_drivers_img_error_string(int error)
{
    switch (error) {
        case PS2_DRIVERS_IMG_OK:
            return "success";
        case PS2_DRIVERS_IMG_ERR_ARGUMENT:
            return "invalid argument or driver requirement mask";
        case PS2_DRIVERS_IMG_ERR_ALREADY_STAGED:
            return "IRX modules are already staged";
        case PS2_DRIVERS_IMG_ERR_OPEN:
            return "failed to open IRX image";
        case PS2_DRIVERS_IMG_ERR_IO:
            return "IRX image I/O error";
        case PS2_DRIVERS_IMG_ERR_FORMAT:
            return "invalid IRX image format";
        case PS2_DRIVERS_IMG_ERR_MISSING_MODULE:
            return "required IRX module is missing from the image";
        case PS2_DRIVERS_IMG_ERR_CRC:
            return "IRX payload CRC mismatch";
        case PS2_DRIVERS_IMG_ERR_MEMORY:
            return "not enough memory to stage IRX modules";
        case PS2_DRIVERS_IMG_ERR_NO_SOURCE:
            return "no remembered IRX image source";
        case PS2_DRIVERS_IMG_ERR_CWD:
            return "failed to determine the current working directory";
        default:
            return "unknown ps2_drivers image error";
    }
}

uint32_t ps2_drivers_img_requirements_for_boot_device(enum BootDeviceIDs boot_device)
{
    uint32_t requirements = PS2_DRIVER_REQ_FILEXIO;

    switch (boot_device) {
        case BOOT_DEVICE_MMCE:
        case BOOT_DEVICE_MMCE0:
        case BOOT_DEVICE_MMCE1:
            requirements |= PS2_DRIVER_REQ_MMCE;
            break;
        case BOOT_DEVICE_MC0:
        case BOOT_DEVICE_MC1:
            requirements |= PS2_DRIVER_REQ_MEMCARD;
            break;
        case BOOT_DEVICE_CDROM:
        case BOOT_DEVICE_CDFS:
            requirements |= PS2_DRIVER_REQ_CDFS;
            break;
        case BOOT_DEVICE_MASS:
        case BOOT_DEVICE_MASS0:
        case BOOT_DEVICE_MASS1:
        case BOOT_DEVICE_MX4SIO:
        case BOOT_DEVICE_MX4SIO0:
        case BOOT_DEVICE_MX4SIO1:
            /* Path-only callers need both. Current-boot staging can refine
             * this set using the open image before IOP reset. */
            requirements |= PS2_DRIVER_REQ_USB | PS2_DRIVER_REQ_MX4SIO;
            break;
        case BOOT_DEVICE_HDD:
        case BOOT_DEVICE_HDD0:
            requirements |= PS2_DRIVER_REQ_POWEROFF | PS2_DRIVER_REQ_HDD;
            break;
        case BOOT_DEVICE_HOST:
        case BOOT_DEVICE_HOST0:
        case BOOT_DEVICE_HOST1:
        case BOOT_DEVICE_UNKNOWN:
        default:
            break;
    }

    return requirements;
}

uint32_t ps2_drivers_img_requirements_for_ata_bdm(uint32_t additional_requirements)
{
    return PS2_DRIVER_REQ_FILEXIO | PS2_DRIVER_REQ_POWEROFF |
           PS2_DRIVER_REQ_ATA_BDM | additional_requirements;
}

int ps2_drivers_img_requirements_for_path(
    const char *path,
    uint32_t additional_requirements,
    uint32_t *requirements)
{
    if (path == NULL ||
        requirements == NULL ||
        (additional_requirements & ~PS2_DRIVER_REQ_KNOWN_MASK) != 0u)
        return PS2_DRIVERS_IMG_ERR_ARGUMENT;

    *requirements =
        ps2_drivers_img_requirements_for_boot_device(getBootDeviceID(path)) |
        additional_requirements;
    return PS2_DRIVERS_IMG_OK;
}

int ps2_drivers_img_requirements_for_current_boot(
    uint32_t additional_requirements,
    uint32_t *requirements)
{
    char cwd[FILENAME_MAX];

    if (requirements == NULL ||
        (additional_requirements & ~PS2_DRIVER_REQ_KNOWN_MASK) != 0u)
        return PS2_DRIVERS_IMG_ERR_ARGUMENT;

    if (boot_getcwd(cwd, sizeof(cwd)) == NULL)
        return PS2_DRIVERS_IMG_ERR_CWD;

    return ps2_drivers_img_requirements_for_path(
        cwd,
        additional_requirements,
        requirements);
}

static uint32_t read_u32_le(const unsigned char *src)
{
    return ((uint32_t)src[0]) |
           ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) |
           ((uint32_t)src[3] << 24);
}

static uint32_t crc32_bytes(const unsigned char *data, size_t size)
{
    uint32_t crc = ~0u;
    size_t i;

    for (i = 0; i < size; ++i) {
        unsigned int bit;

        crc ^= data[i];
        for (bit = 0; bit < 8; ++bit) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xedb88320u & mask);
        }
    }

    return ~crc;
}

static void *alloc_aligned(size_t alignment, size_t size)
{
#ifdef __PS2__
    return memalign(alignment, size);
#else
    void *data = NULL;

    if (posix_memalign(&data, alignment, size) != 0)
        return NULL;

    return data;
#endif
}

static void mark_module(unsigned char requested[IRXIMG_MAX_ENTRIES + 1u], uint32_t id)
{
    if (id <= IRXIMG_MAX_ENTRIES)
        requested[id] = 1u;
}

static void expand_requirements(
    uint32_t requirements,
    unsigned char requested[IRXIMG_MAX_ENTRIES + 1u])
{
    if (requirements & PS2_DRIVER_REQ_SIO2MAN)
        mark_module(requested, PS2_IRX_ID_SIO2MAN);

    if (requirements & PS2_DRIVER_REQ_FILEXIO) {
        mark_module(requested, PS2_IRX_ID_IOMANX);
        mark_module(requested, PS2_IRX_ID_FILEXIO);
    }

#ifdef PS2_IRX_ID_MMCEMAN
    if (requirements & PS2_DRIVER_REQ_MMCE) {
        mark_module(requested, PS2_IRX_ID_IOMANX);
        mark_module(requested, PS2_IRX_ID_FILEXIO);
        mark_module(requested, PS2_IRX_ID_SIO2MAN);
        mark_module(requested, PS2_IRX_ID_MMCEMAN);
    }
#endif

    if (requirements & PS2_DRIVER_REQ_MEMCARD) {
        mark_module(requested, PS2_IRX_ID_SIO2MAN);
        mark_module(requested, PS2_IRX_ID_MCMAN);
        mark_module(requested, PS2_IRX_ID_MCSERV);
    }

    if (requirements & PS2_DRIVER_REQ_BDM) {
        mark_module(requested, PS2_IRX_ID_BDM);
        mark_module(requested, PS2_IRX_ID_BDMFS_FATFS);
    }

    if (requirements & PS2_DRIVER_REQ_USBD)
        mark_module(requested, PS2_IRX_ID_USBD);

    if (requirements & PS2_DRIVER_REQ_USB) {
        mark_module(requested, PS2_IRX_ID_BDM);
        mark_module(requested, PS2_IRX_ID_BDMFS_FATFS);
        mark_module(requested, PS2_IRX_ID_USBD);
        mark_module(requested, PS2_IRX_ID_USBMASS_BD);
    }

    if (requirements & PS2_DRIVER_REQ_MX4SIO) {
        mark_module(requested, PS2_IRX_ID_SIO2MAN);
        mark_module(requested, PS2_IRX_ID_BDM);
        mark_module(requested, PS2_IRX_ID_BDMFS_FATFS);
        mark_module(requested, PS2_IRX_ID_MX4SIO_BD);
    }

    if (requirements & PS2_DRIVER_REQ_CDFS)
        mark_module(requested, PS2_IRX_ID_CDFS);

    if (requirements & PS2_DRIVER_REQ_DEV9)
        mark_module(requested, PS2_IRX_ID_PS2DEV9);

    if (requirements & PS2_DRIVER_REQ_HDD) {
        mark_module(requested, PS2_IRX_ID_IOMANX);
        mark_module(requested, PS2_IRX_ID_FILEXIO);
        mark_module(requested, PS2_IRX_ID_PS2DEV9);
        mark_module(requested, PS2_IRX_ID_PS2ATAD);
        mark_module(requested, PS2_IRX_ID_PS2HDD);
        mark_module(requested, PS2_IRX_ID_PS2FS);
    }

    if (requirements & PS2_DRIVER_REQ_ATA_BDM) {
        mark_module(requested, PS2_IRX_ID_IOMANX);
        mark_module(requested, PS2_IRX_ID_FILEXIO);
        mark_module(requested, PS2_IRX_ID_PS2DEV9);
        mark_module(requested, PS2_IRX_ID_BDM);
        mark_module(requested, PS2_IRX_ID_BDMFS_FATFS);
        mark_module(requested, PS2_IRX_ID_ATA_BD);
    }

    if (requirements & PS2_DRIVER_REQ_JOYSTICK) {
        mark_module(requested, PS2_IRX_ID_SIO2MAN);
        mark_module(requested, PS2_IRX_ID_MTAPMAN);
        mark_module(requested, PS2_IRX_ID_PADMAN);
    }

    if (requirements & PS2_DRIVER_REQ_AUDIO) {
        mark_module(requested, PS2_IRX_ID_LIBSD);
        mark_module(requested, PS2_IRX_ID_AUDSRV);
    }

    if (requirements & PS2_DRIVER_REQ_POWEROFF)
        mark_module(requested, PS2_IRX_ID_POWEROFF);

    if (requirements & PS2_DRIVER_REQ_MOUSE) {
        mark_module(requested, PS2_IRX_ID_USBD);
        mark_module(requested, PS2_IRX_ID_PS2MOUSE);
    }

    if (requirements & PS2_DRIVER_REQ_KEYBOARD) {
        mark_module(requested, PS2_IRX_ID_USBD);
        mark_module(requested, PS2_IRX_ID_PS2KBD);
    }

    if (requirements & PS2_DRIVER_REQ_CAMERA) {
        mark_module(requested, PS2_IRX_ID_USBD);
        mark_module(requested, PS2_IRX_ID_PS2CAM);
    }

    if (requirements & PS2_DRIVER_REQ_NETMAN)
        mark_module(requested, PS2_IRX_ID_NETMAN);

    if (requirements & PS2_DRIVER_REQ_SMAP)
        mark_module(requested, PS2_IRX_ID_SMAP);

    if (requirements & PS2_DRIVER_REQ_EEIP) {
        mark_module(requested, PS2_IRX_ID_PS2DEV9);
        mark_module(requested, PS2_IRX_ID_NETMAN);
        mark_module(requested, PS2_IRX_ID_SMAP);
    }

    if (requirements & PS2_DRIVER_REQ_IOPIP) {
        mark_module(requested, PS2_IRX_ID_PS2DEV9);
        mark_module(requested, PS2_IRX_ID_NETMAN);
        mark_module(requested, PS2_IRX_ID_SMAP);
        mark_module(requested, PS2_IRX_ID_PS2IP_NM);
        mark_module(requested, PS2_IRX_ID_PS2IPS);
    }

    if (requirements & PS2_DRIVER_REQ_CACHEIO) {
        mark_module(requested, PS2_IRX_ID_IOMANX);
        mark_module(requested, PS2_IRX_ID_FILEXIO);
        mark_module(requested, PS2_IRX_ID_BDM);
        mark_module(requested, PS2_IRX_ID_BDMFS_FATFS);
        mark_module(requested, PS2_IRX_ID_CACHEIO);
    }
}

/* A skipped MX4SIO probe also leaves its SIO2MAN dependency staged.
 * Keep that module if another consumer (e.g. PADMAN) still needs it. */
void ps2_irx_release(const struct ps2_irx_module *module)
{
    if (module == NULL)
        return;

    ps2_drivers_img_release_staged(module->id);
    if (module->id == PS2_IRX_ID_MX4SIO_BD) {
        unsigned char needed[IRXIMG_MAX_ENTRIES + 1u] = {0};
        expand_requirements(g_last_requirements & ~PS2_DRIVER_REQ_MX4SIO, needed);
        if (!needed[PS2_IRX_ID_SIO2MAN])
            ps2_drivers_img_release_staged(PS2_IRX_ID_SIO2MAN);
    }
}

static int parse_image_entries(
    FILE *file,
    uint32_t file_size,
    struct ps2_irx_image_entry **entries_out,
    uint32_t *entry_count_out)
{
    unsigned char header[IRXIMG_HEADER_SIZE];
    unsigned char *table = NULL;
    struct ps2_irx_image_entry *entries = NULL;
    uint32_t version;
    uint32_t header_size;
    uint32_t entry_count;
    uint32_t entry_size;
    uint32_t entry_table_offset;
    uint32_t payload_offset;
    uint32_t declared_file_size;
    uint32_t flags;
    uint32_t i;

    if (fseek(file, 0, SEEK_SET) != 0 ||
        fread(header, 1, sizeof(header), file) != sizeof(header))
        return PS2_DRIVERS_IMG_ERR_IO;

    if (memcmp(header, IRXIMG_MAGIC, IRXIMG_MAGIC_SIZE) != 0)
        return PS2_DRIVERS_IMG_ERR_FORMAT;

    version = read_u32_le(header + 8u);
    header_size = read_u32_le(header + 12u);
    entry_count = read_u32_le(header + 16u);
    entry_size = read_u32_le(header + 20u);
    entry_table_offset = read_u32_le(header + 24u);
    payload_offset = read_u32_le(header + 28u);
    declared_file_size = read_u32_le(header + 32u);
    flags = read_u32_le(header + 36u);

    if (version != IRXIMG_VERSION ||
        header_size != IRXIMG_HEADER_SIZE ||
        entry_size != IRXIMG_ENTRY_SIZE ||
        entry_table_offset != IRXIMG_HEADER_SIZE ||
        entry_count == 0u ||
        entry_count > IRXIMG_MAX_ENTRIES ||
        flags != 0u ||
        declared_file_size != file_size)
        return PS2_DRIVERS_IMG_ERR_FORMAT;

    if (entry_count > (UINT32_MAX - entry_table_offset) / entry_size ||
        entry_table_offset + entry_count * entry_size > file_size ||
        payload_offset < entry_table_offset + entry_count * entry_size ||
        payload_offset > file_size ||
        (payload_offset & (IRXIMG_ALIGNMENT - 1u)) != 0u)
        return PS2_DRIVERS_IMG_ERR_FORMAT;

    table = (unsigned char *)malloc((size_t)entry_count * IRXIMG_ENTRY_SIZE);
    entries = (struct ps2_irx_image_entry *)calloc(entry_count, sizeof(*entries));
    if (table == NULL || entries == NULL) {
        free(table);
        free(entries);
        return PS2_DRIVERS_IMG_ERR_MEMORY;
    }

    if (fseek(file, (long)entry_table_offset, SEEK_SET) != 0 ||
        fread(table, IRXIMG_ENTRY_SIZE, entry_count, file) != entry_count) {
        free(table);
        free(entries);
        return PS2_DRIVERS_IMG_ERR_IO;
    }

    for (i = 0; i < entry_count; ++i) {
        const unsigned char *raw = table + i * IRXIMG_ENTRY_SIZE;
        uint32_t j;

        entries[i].id = read_u32_le(raw + 0u);
        entries[i].offset = read_u32_le(raw + 4u);
        entries[i].size = read_u32_le(raw + 8u);
        entries[i].crc32 = read_u32_le(raw + 12u);
        entries[i].flags = read_u32_le(raw + 16u);

        if (entries[i].id == 0u ||
            entries[i].size == 0u ||
            entries[i].flags != 0u ||
            entries[i].offset < payload_offset ||
            entries[i].offset > file_size ||
            (entries[i].offset & (IRXIMG_ALIGNMENT - 1u)) != 0u ||
            entries[i].size > file_size - entries[i].offset) {
            free(table);
            free(entries);
            return PS2_DRIVERS_IMG_ERR_FORMAT;
        }

        for (j = 0; j < i; ++j) {
            if (entries[j].id == entries[i].id) {
                free(table);
                free(entries);
                return PS2_DRIVERS_IMG_ERR_FORMAT;
            }
        }
    }

    free(table);
    *entries_out = entries;
    *entry_count_out = entry_count;
    return PS2_DRIVERS_IMG_OK;
}

/* A directory alone may exist on multiple volumes. Only follow a
 * renumbered default image with the same module table (including CRCs). */
bool ps2_try_renumbered_boot(const char *cwd)
{
    char path[FILENAME_MAX];
    if (ps2_staged_transport(BOOT_DEVICE_MASS1) == PS2_BOOT_UNDETECTED || !g_image_path ||
        strcmp(g_image_path, PS2_DRIVERS_IMG_DEFAULT_PATH) ||
        getBootDeviceID(cwd) != BOOT_DEVICE_MASS1)
        return false;

    size_t len = strlen(cwd);
    if (len + 1 + sizeof(PS2_DRIVERS_IMG_DEFAULT_PATH) > sizeof(path))
        return false;
    memcpy(path, cwd, len);
    path[4] = '0';
    if (path[len - 1] != '/')
        path[len++] = '/';
    strcpy(path + len, PS2_DRIVERS_IMG_DEFAULT_PATH);

    FILE *file = fopen(path, "rb");
    if (!file)
        return false;
    struct ps2_irx_image_entry *entries = NULL;
    uint32_t count = 0;
    int result = parse_image_entries(file, g_image_size, &entries, &count);
    fclose(file);
    bool match = result == PS2_DRIVERS_IMG_OK &&
        crc32_bytes((const unsigned char *)entries, count * sizeof(*entries)) == g_entry_table_crc;
    free(entries);
    path[len] = 0;
    return match && chdir(path) == 0;
}

static const struct ps2_irx_image_entry *find_entry(
    const struct ps2_irx_image_entry *entries,
    uint32_t entry_count,
    uint32_t id)
{
    uint32_t i;

    for (i = 0; i < entry_count; ++i) {
        if (entries[i].id == id)
            return &entries[i];
    }

    return NULL;
}

static void free_staged_array(
    struct ps2_irx_staged_module *modules,
    size_t capacity)
{
    size_t i;

    if (modules == NULL)
        return;

    for (i = 0; i < capacity; ++i)
        free(modules[i].data);

    free(modules);
}

static int stage_from_path(const char *image_path, uint32_t driver_requirements,
                           enum BootDeviceIDs device)
{
    unsigned char requested[IRXIMG_MAX_ENTRIES + 1u] = {0};
    struct ps2_irx_image_entry *entries = NULL;
    struct ps2_irx_staged_module *staged = NULL;
    uint32_t entry_count = 0u;
    uint32_t file_size;
    long file_size_long;
    size_t requested_count = 0u;
    size_t staged_index = 0u;
    size_t staged_bytes = 0u;
    uint32_t id;
    int result;
    FILE *file;

    if (image_path == NULL ||
        driver_requirements == 0u ||
        (driver_requirements & ~PS2_DRIVER_REQ_KNOWN_MASK) != 0u ||
        (driver_requirements & (PS2_DRIVER_REQ_HDD | PS2_DRIVER_REQ_ATA_BDM)) ==
            (PS2_DRIVER_REQ_HDD | PS2_DRIVER_REQ_ATA_BDM))
        return PS2_DRIVERS_IMG_ERR_ARGUMENT;

    if (g_staged_modules != NULL || g_staged_count != 0u)
        return PS2_DRIVERS_IMG_ERR_ALREADY_STAGED;

#ifndef PS2_IRX_ID_MMCEMAN
    /* All-filesystem callers request every available driver. */
    if ((driver_requirements & PS2_DRIVER_REQ_FILESYSTEM_ALL) == PS2_DRIVER_REQ_FILESYSTEM_ALL)
        driver_requirements &= ~PS2_DRIVER_REQ_MMCE;
    if (driver_requirements & PS2_DRIVER_REQ_MMCE)
        return PS2_DRIVERS_IMG_ERR_MISSING_MODULE;
#endif

    file = fopen(image_path, "rb");
    if (file == NULL)
        return PS2_DRIVERS_IMG_ERR_OPEN;

    enum ps2_boot_transport transport = detect_transport(file, device);
    if (transport == PS2_BOOT_USB)
        driver_requirements &= ~PS2_DRIVER_REQ_MX4SIO;
    else if (transport == PS2_BOOT_MX4SIO)
        driver_requirements &= ~PS2_DRIVER_REQ_USB;

    expand_requirements(driver_requirements, requested);
    for (id = 1u; id <= IRXIMG_MAX_ENTRIES; ++id) {
        if (requested[id])
            ++requested_count;
    }
    if (requested_count == 0u) {
        fclose(file);
        return PS2_DRIVERS_IMG_ERR_ARGUMENT;
    }

    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return PS2_DRIVERS_IMG_ERR_IO;
    }

    file_size_long = ftell(file);
    if (file_size_long < (long)IRXIMG_HEADER_SIZE ||
        (unsigned long)file_size_long > UINT32_MAX) {
        fclose(file);
        return PS2_DRIVERS_IMG_ERR_FORMAT;
    }
    file_size = (uint32_t)file_size_long;

    result = parse_image_entries(file, file_size, &entries, &entry_count);
    if (result != PS2_DRIVERS_IMG_OK) {
        fclose(file);
        return result;
    }

    staged = (struct ps2_irx_staged_module *)calloc(requested_count, sizeof(*staged));
    if (staged == NULL) {
        free(entries);
        fclose(file);
        return PS2_DRIVERS_IMG_ERR_MEMORY;
    }

    for (id = 1u; id <= IRXIMG_MAX_ENTRIES; ++id) {
        const struct ps2_irx_image_entry *entry;
        void *data;

        if (!requested[id])
            continue;

        entry = find_entry(entries, entry_count, id);
        if (entry == NULL) {
            result = PS2_DRIVERS_IMG_ERR_MISSING_MODULE;
            goto fail;
        }

        data = alloc_aligned(IRXIMG_ALIGNMENT, entry->size);
        if (data == NULL) {
            result = PS2_DRIVERS_IMG_ERR_MEMORY;
            goto fail;
        }

        if (fseek(file, (long)entry->offset, SEEK_SET) != 0 ||
            fread(data, 1, entry->size, file) != entry->size) {
            free(data);
            result = PS2_DRIVERS_IMG_ERR_IO;
            goto fail;
        }

        if (crc32_bytes((const unsigned char *)data, entry->size) != entry->crc32) {
            free(data);
            result = PS2_DRIVERS_IMG_ERR_CRC;
            goto fail;
        }

        staged[staged_index].id = id;
        staged[staged_index].data = data;
        staged[staged_index].size = entry->size;
        staged_bytes += entry->size;
        ++staged_index;
    }

    if (device == BOOT_DEVICE_MASS1)
        g_entry_table_crc = crc32_bytes((const unsigned char *)entries, entry_count * sizeof(*entries));
    g_image_size = file_size;
    free(entries);
    fclose(file);

    g_transport = transport;
    g_source_device = device;
    g_staged_device = device;
    g_staged_modules = staged;
    g_staged_capacity = requested_count;
    g_staged_count = requested_count;
    g_staged_bytes = staged_bytes;
    return PS2_DRIVERS_IMG_OK;

fail:
    free(entries);
    fclose(file);
    free_staged_array(staged, requested_count);
    return result;
}

static int stage_image(const char *image_path, uint32_t driver_requirements,
                       enum BootDeviceIDs device)
{
    char *image_path_copy;
    size_t image_path_size;
    int result;

    if (image_path == NULL ||
        driver_requirements == 0u ||
        (driver_requirements & ~PS2_DRIVER_REQ_KNOWN_MASK) != 0u)
        return PS2_DRIVERS_IMG_ERR_ARGUMENT;

    if (g_staged_modules != NULL || g_staged_count != 0u)
        return PS2_DRIVERS_IMG_ERR_ALREADY_STAGED;

    image_path_size = strlen(image_path) + 1u;
    image_path_copy = (char *)malloc(image_path_size);
    if (image_path_copy == NULL)
        return PS2_DRIVERS_IMG_ERR_MEMORY;

    memcpy(image_path_copy, image_path, image_path_size);

    result = stage_from_path(image_path, driver_requirements, device);
    if (result != PS2_DRIVERS_IMG_OK) {
        free(image_path_copy);
        return result;
    }

    free(g_image_path);
    g_image_path = image_path_copy;
    g_last_requirements = driver_requirements;
    return PS2_DRIVERS_IMG_OK;
}

int ps2_drivers_img_stage(const char *image_path, uint32_t driver_requirements)
{
    return stage_image(image_path, driver_requirements, BOOT_DEVICE_UNKNOWN);
}

int ps2_drivers_img_stage_default(uint32_t driver_requirements)
{
    return ps2_drivers_img_stage(
        PS2_DRIVERS_IMG_DEFAULT_PATH,
        driver_requirements);
}

int ps2_drivers_img_stage_for_boot_device(
    const char *image_path,
    enum BootDeviceIDs boot_device,
    uint32_t additional_requirements)
{
    uint32_t requirements;

    if ((additional_requirements & ~PS2_DRIVER_REQ_KNOWN_MASK) != 0u)
        return PS2_DRIVERS_IMG_ERR_ARGUMENT;

    requirements =
        ps2_drivers_img_requirements_for_boot_device(boot_device) |
        additional_requirements;
    return ps2_drivers_img_stage(image_path, requirements);
}

int ps2_drivers_img_stage_for_path(
    const char *image_path,
    const char *path,
    uint32_t additional_requirements)
{
    uint32_t requirements;
    int result;

    result = ps2_drivers_img_requirements_for_path(
        path,
        additional_requirements,
        &requirements);
    if (result != PS2_DRIVERS_IMG_OK)
        return result;

    return ps2_drivers_img_stage(image_path, requirements);
}

int ps2_drivers_img_stage_for_current_boot(
    const char *image_path,
    uint32_t additional_requirements)
{
    char cwd[FILENAME_MAX];
    if (!image_path || (additional_requirements & ~PS2_DRIVER_REQ_KNOWN_MASK))
        return PS2_DRIVERS_IMG_ERR_ARGUMENT;
    if (!boot_getcwd(cwd, sizeof(cwd)))
        return PS2_DRIVERS_IMG_ERR_CWD;

    enum BootDeviceIDs device = getBootDeviceID(cwd);
    uint32_t requirements = ps2_drivers_img_requirements_for_boot_device(device) |
                            additional_requirements;
    /* Only infer the boot volume from an image on that same volume. Never
     * prune an explicitly requested transport. */
    if ((strchr(image_path, ':') && getBootDeviceID(image_path) != device) ||
        (additional_requirements & (PS2_DRIVER_REQ_USB | PS2_DRIVER_REQ_MX4SIO)))
        device = BOOT_DEVICE_UNKNOWN;
    return stage_image(image_path, requirements, device);
}

int ps2_drivers_img_stage_for_all_filesystems(
    const char *image_path,
    uint32_t additional_requirements)
{
    if ((additional_requirements & ~PS2_DRIVER_REQ_KNOWN_MASK) != 0u)
        return PS2_DRIVERS_IMG_ERR_ARGUMENT;

    return ps2_drivers_img_stage(
        image_path,
        PS2_DRIVER_REQ_FILESYSTEM_ALL | additional_requirements);
}

int ps2_drivers_img_stage_default_for_boot_device(
    enum BootDeviceIDs boot_device,
    uint32_t additional_requirements)
{
    return ps2_drivers_img_stage_for_boot_device(
        PS2_DRIVERS_IMG_DEFAULT_PATH,
        boot_device,
        additional_requirements);
}

int ps2_drivers_img_stage_default_for_ata_bdm(uint32_t additional_requirements)
{
    return ps2_drivers_img_stage_for_ata_bdm(
        PS2_DRIVERS_IMG_DEFAULT_PATH, additional_requirements);
}

int ps2_drivers_img_stage_for_ata_bdm(
    const char *image_path, uint32_t additional_requirements)
{
    return ps2_drivers_img_stage(image_path,
        ps2_drivers_img_requirements_for_ata_bdm(additional_requirements));
}

int ps2_drivers_img_stage_default_for_path(
    const char *path,
    uint32_t additional_requirements)
{
    return ps2_drivers_img_stage_for_path(
        PS2_DRIVERS_IMG_DEFAULT_PATH,
        path,
        additional_requirements);
}

int ps2_drivers_img_stage_default_for_current_boot(uint32_t additional_requirements)
{
    return ps2_drivers_img_stage_for_current_boot(
        PS2_DRIVERS_IMG_DEFAULT_PATH,
        additional_requirements);
}

int ps2_drivers_img_stage_default_for_all_filesystems(uint32_t additional_requirements)
{
    return ps2_drivers_img_stage_for_all_filesystems(
        PS2_DRIVERS_IMG_DEFAULT_PATH,
        additional_requirements);
}

int ps2_drivers_img_restage(uint32_t driver_requirements)
{
    if (driver_requirements == 0u ||
        (driver_requirements & ~PS2_DRIVER_REQ_KNOWN_MASK) != 0u ||
        (driver_requirements & (PS2_DRIVER_REQ_HDD | PS2_DRIVER_REQ_ATA_BDM)) ==
            (PS2_DRIVER_REQ_HDD | PS2_DRIVER_REQ_ATA_BDM))
        return PS2_DRIVERS_IMG_ERR_ARGUMENT;

    if (g_image_path == NULL)
        return PS2_DRIVERS_IMG_ERR_NO_SOURCE;

    {
        int result = stage_from_path(g_image_path, driver_requirements,
            driver_requirements == g_last_requirements ? g_source_device : BOOT_DEVICE_UNKNOWN);

        if (result == PS2_DRIVERS_IMG_OK)
            g_last_requirements = driver_requirements;
        return result;
    }
}

int ps2_drivers_img_restage_last(void)
{
    if (g_image_path == NULL || g_last_requirements == 0u)
        return PS2_DRIVERS_IMG_ERR_NO_SOURCE;

    return ps2_drivers_img_restage(g_last_requirements);
}

void ps2_drivers_img_discard_staged(void)
{
    free_staged_array(g_staged_modules, g_staged_capacity);
    g_staged_modules = NULL;
    g_transport = PS2_BOOT_UNDETECTED;
    g_staged_capacity = 0u;
    g_staged_count = 0u;
    g_staged_bytes = 0u;
}

void ps2_drivers_img_forget_source(void)
{
    free(g_image_path);
    g_image_path = NULL;
    g_last_requirements = 0u;
    g_source_device = BOOT_DEVICE_UNKNOWN;
}

size_t ps2_drivers_img_staged_bytes(void)
{
    return g_staged_bytes;
}

size_t ps2_drivers_img_staged_modules(void)
{
    return g_staged_count;
}

int ps2_drivers_img_get_staged(uint32_t module_id, void **data, unsigned int *size)
{
    size_t i;

    if (data == NULL || size == NULL)
        return -1;

    for (i = 0; i < g_staged_capacity; ++i) {
        if (g_staged_modules[i].id == module_id && g_staged_modules[i].data != NULL) {
            *data = g_staged_modules[i].data;
            *size = g_staged_modules[i].size;
            return 0;
        }
    }

    return -1;
}

void ps2_drivers_img_release_staged(uint32_t module_id)
{
    size_t i;

    for (i = 0; i < g_staged_capacity; ++i) {
        if (g_staged_modules[i].id == module_id && g_staged_modules[i].data != NULL) {
            free(g_staged_modules[i].data);
            g_staged_modules[i].data = NULL;

            if (g_staged_bytes >= g_staged_modules[i].size)
                g_staged_bytes -= g_staged_modules[i].size;
            else
                g_staged_bytes = 0u;

            g_staged_modules[i].size = 0u;
            if (g_staged_count > 0u)
                --g_staged_count;
            break;
        }
    }

    if (g_staged_count == 0u && g_staged_modules != NULL) {
        free(g_staged_modules);
        g_staged_modules = NULL;
        g_staged_capacity = 0u;
        g_staged_bytes = 0u;
    }
}
