#include <stddef.h>
#include <loadfile.h>
#include <irx_common_macros.h>
#include <ps2_fileXio_driver.h>
#include <ps2_mmce_driver.h>
#include <ps2_sio2man_driver.h>

#ifndef HAVE_MMCEMAN
#ifdef F_init_ps2_mmce_driver
enum MMCE_INIT_STATUS init_mmce_driver(bool init_dependencies)
{
    (void)init_dependencies;
    return MMCE_INIT_STATUS_IRX_NOT_SUPPORTED;
}
#endif

#ifdef F_deinit_ps2_mmce_driver
void deinit_mmce_driver(bool deinit_dependencies)
{
    (void)deinit_dependencies;
}
#endif
#else
EXTERN_PS2_IRX_MODULE(mmceman);

#ifdef F_internals_ps2_mmce_driver
DECL_IRX_VARS(mmceman);
#else
EXTERN_IRX_VARS(mmceman);
#endif

#ifdef F_init_ps2_mmce_driver
enum MMCE_INIT_STATUS init_mmce_driver(bool init_dependencies)
{
    if (init_dependencies && init_fileXio_driver() < 0)
        return MMCE_INIT_STATUS_DEPENDENCY_FILEXIO_ERROR;
    if (init_dependencies && init_sio2man_driver() < 0)
        return MMCE_INIT_STATUS_DEPENDENCY_SIO2MAN_ERROR;

    if (CHECK_IRX_LOAD(mmceman)) {
        __mmceman_id = ps2_irx_exec(&ps2_irx_mmceman, 0, NULL, &__mmceman_ret);
        if (CHECK_IRX_ERR(mmceman)) {
            RESET_IRX_VARS(mmceman);
            return MMCE_INIT_STATUS_IRX_ERROR;
        }
    }
    return MMCE_INIT_STATUS_OK;
}
#endif

#ifdef F_deinit_ps2_mmce_driver
void deinit_mmce_driver(bool deinit_dependencies)
{
    if (CHECK_IRX_UNLOAD(mmceman)) {
        /* Stop unregisters the filesystem and removes the SIO2MAN hooks. */
        int result;
        if (SifStopModule(__mmceman_id, 0, NULL, &result) < 0 ||
            SifUnloadModule(__mmceman_id) < 0)
            return;
        RESET_IRX_VARS(mmceman);
    }
    if (deinit_dependencies) {
        deinit_sio2man_driver();
        deinit_fileXio_driver();
    }
}
#endif
#endif /* HAVE_MMCEMAN */
