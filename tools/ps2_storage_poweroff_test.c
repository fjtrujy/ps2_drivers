/* Host test of the actual launch callbacks with a recording FileXio stub. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <ps2_hdd_launch.h>
#include <ps2_ata_bdm_launch.h>
#include <ps2_dev9_driver.h>
#include <ps2_poweroff_driver.h>
#include <ps2_fileXio_driver.h>
#include <ps2_hdd_driver.h>
#include <ps2_ata_bdm_driver.h>
#include <ps2_bdm_driver.h>
#include <hdd-ioctl.h>

extern enum DEV9_INIT_STATUS __dev9_init_status;
extern enum HDD_MOUNT_STATUS __mount_status;
extern char __mountString[10];
static void (*button)(void *);
static const char *expected;
static int off_result;

static void event(char code)
{
    assert(*expected == code);
    ++expected;
}

void poweroffSetCallback(void (*cb)(void *), void *data)
{
    assert(!data);
    button = cb;
}

void poweroffShutdown(void) { event('S'); }
int SifUnloadModule(int id) { (void)id; event('R'); return 0; }
int mock_chdir(const char *path) { (void)path; return 0; }
enum FILEXIO_INIT_STATUS init_fileXio_driver(void) { return FILEXIO_INIT_STATUS_OK; }
enum POWEROFF_INIT_STATUS init_poweroff_driver(void) { return POWEROFF_INIT_STATUS_OK; }
enum DEV9_INIT_STATUS init_dev9_driver(void) { return __dev9_init_status = DEV9_INIT_STATUS_OK; }
enum BDM_INIT_STATUS init_bdm_driver(void) { return BDM_INIT_STATUS_OK; }
enum ATA_BDM_INIT_STATUS init_ata_bdm_driver(bool deps) { assert(!deps); return ATA_BDM_INIT_STATUS_OK; }
enum HDD_INIT_STATUS init_hdd_driver(bool deps, bool boot)
{
    assert(!deps && !boot);
    return HDD_INIT_STATUS_IRX_OK;
}

enum HDD_MOUNT_STATUS mount_hdd_partition(const char *mount, const char *partition)
{
    assert(!strcmp(mount, "pfs0:") && !strcmp(partition, "hdd0:game"));
    strcpy(__mountString, mount);
    return __mount_status = HDD_MOUNT_STATUS_OK;
}

int fileXioUmount(const char *mount)
{
    assert(!strcmp(mount, "pfs0:"));
    event('U');
    return 0;
}

int fileXioDevctl(const char *dev, int cmd, void *a, int b, void *c, int d)
{
    assert(!a && !b && !c && !d);
    switch (cmd) {
    case PDIOC_CLOSEALL: assert(!strcmp(dev, "pfs0:")); event('C'); return 0;
    case HDIOC_FLUSH: assert(!strcmp(dev, "hdd0:")); event('F'); return 0;
    case DDIOC_OFF: assert(!strcmp(dev, "dev9x:")); event('O'); return off_result;
    default: assert(0); return -1;
    }
}

int main(void)
{
    ps2_hdd_launch_context_t hdd = {"hdd0:game", "pfs0:/apps"};
    ps2_ata_bdm_launch_context_t ata = {"mass0:/apps"};
    extern int __ps2dev9_id, __ps2dev9_ret;

    expected = "UFR";
    assert(ps2_hdd_launch_restore(&hdd) == 0);
    __ps2dev9_id = 1;
    __ps2dev9_ret = 2;
    umount_current_hdd_partition();
    deinit_dev9_driver();
    assert(poweroff_dev9_driver() < 0 && !*expected);

    expected = "CUFOS";
    assert(ps2_hdd_launch_restore(&hdd) == 0 && button);
    button(NULL);
    assert(!*expected);

    button = NULL;
    expected = "OS";
    off_result = -1; /* A failed DEV9 request must not loop or skip shutdown. */
    assert(ps2_ata_bdm_launch_restore(&ata) == 0 && button);
    button(NULL);
    assert(!*expected);
    puts("Storage exit and power button tests passed");
    return 0;
}
