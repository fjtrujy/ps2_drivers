#ifndef PS2_MMCE_DRIVER_H
#define PS2_MMCE_DRIVER_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

enum MMCE_INIT_STATUS {
    MMCE_INIT_STATUS_IRX_NOT_SUPPORTED = -4,
    MMCE_INIT_STATUS_DEPENDENCY_FILEXIO_ERROR = -3,
    MMCE_INIT_STATUS_DEPENDENCY_SIO2MAN_ERROR = -2,
    MMCE_INIT_STATUS_IRX_ERROR = -1,
    MMCE_INIT_STATUS_OK = 0,
};

/* Pass false when the caller owns fileXio and SIO2MAN. */
enum MMCE_INIT_STATUS init_mmce_driver(bool init_dependencies);
void deinit_mmce_driver(bool deinit_dependencies);

#ifdef __cplusplus
}
#endif

#endif
