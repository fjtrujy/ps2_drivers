# ps2_drivers

A library for making it easier to use IO drivers (`.IRX` + `EE .a`) on PlayStation 2.

## MOTIVATION

This library will make it way easier to load/unload and initialize the process of Drivers that requires `IOP` (using an `IRX` file) and `EE` (static library `.a`).

As a side project, I was trying to port `SDL2` for `PlayStation 2`, and meanwhile, I was working on this since I found that it was difficult to implement `SDL_main` as was.

Without this, the current situation assumes:

- The developer needs to understand how IOP + EE works, making it a less attractive platform to newcomers.
- Makefiles are more complex. IRX files need to be either embedded with `bin2s` or `bin2o`.
- A lot of boilerplate is needed, for defining several extern libraries.
- It forces developers to copy & paste every time.
- Error handling is too messy.

With the solution that I propose within this library, the developer just needs to link the library and initiate the desired libraries.

## AVAILABLE DRIVERS

| Driver | Function | Description |
|--------|----------|-------------|
| Audio | `init_audio_driver()` | Sound output via audsrv |
| Camera | `init_camera_driver(bool)` | EyeToy camera support |
| CDFS | `init_cdfs_driver()` | CD/DVD filesystem |
| DEV9 | `init_dev9_driver()` | Expansion bay device (HDD/Network) |
| FileXio | `init_fileXio_driver()` | Extended file I/O |
| Filesystem | `init_ps2_filesystem_driver()` | Combined filesystem driver (all storage devices) |
| HDD | `init_hdd_driver(bool, bool)` | Internal HDD APA/PFS support |
| ATA/BDM | `init_ata_bdm_driver(bool)` | Internal HDD FAT/exFAT through the ATA BDM transport |
| Joystick | `init_joystick_driver(bool)` | Controller input with multitap support |
| Keyboard | `init_keyboard_driver(bool)` | USB keyboard support |
| Memory Card | `init_memcard_driver(bool)` | Memory card access |
| Mouse | `init_mouse_driver(bool)` | USB mouse support |
| MMCE | `init_mmce_driver(bool)` | MMCE filesystem via MMCEMAN |
| MX4SIO | `init_mx4sio_driver(bool)` | SD card via memory card slot adapter |
| Netman | `init_netman_driver()` | Network manager |
| Poweroff | `init_poweroff_driver()` | Power-off callback handling |
| SIO2MAN | `init_sio2man_driver()` | Serial I/O manager (dependency for many drivers) |
| SMAP | `init_smap_driver()` | Network adapter (Ethernet) |
| USB | `init_usb_driver(bool)` | USB mass storage support |
| USBD | `init_usbd_driver()` | USB host controller |

Most drivers accept a `bool` parameter to automatically initialize their dependencies.

## BUILDING

This library uses CMake as its build system. You need to have PS2DEV and PS2SDK properly set up before building, plus a native host C compiler (`cc`, `gcc`, or `clang`) for the IRX image tooling.

### Prerequisites

```bash
export PS2DEV=/path/to/ps2dev
export PS2SDK=$PS2DEV/ps2sdk
export PATH=$PATH:$PS2DEV/bin:$PS2DEV/ee/bin:$PS2DEV/iop/bin:$PS2DEV/dvp/bin:$PS2SDK/bin
```

CMake downloads a pinned, SHA-256 verified [MMCEMAN](https://github.com/ps2-mmce/mmceman)
source archive on first configuration and builds the IOP module. For an offline
build, configure with `-DMMCEMAN_IRX=/absolute/path/to/mmceman.irx`.
Include [the MMCEMAN license](licenses/MMCEMAN.txt) when distributing the module.

### Build and Install

```bash
# Create build directory
mkdir build
cd build

# Configure with CMake
cmake ..

# Build the library and samples
make -j$(nproc)

# Install to PS2SDK
make install
```

### Build Options

- `BUILD_SAMPLES` (default: ON) - Build sample projects

To disable building samples:

```bash
cmake .. -DBUILD_SAMPLES=OFF
```

### Build Output

The build process will generate:
- `libps2_drivers.a` - The main library combining all drivers and PS2SDK libraries
- `libps2_drivers_img.a` - External-image flavor with no embedded IRX payload arrays
- `ps2_drivers_irximg_bootstrap.elf` - Universal bootstrap for USB/MX4SIO/MMCE and internal HDD filesystems
- `ps2_drivers.irximg` - A deterministic, validated container with the canonical IRX set
- Sample executables in `build/samples/*/` directories (if BUILD_SAMPLES=ON)

The current `libps2_drivers.a` behavior is unchanged and still embeds the IRX payloads selected by the final application link. The optional `libps2_drivers_img.a` flavor keeps those payloads out of the ELF and loads them from `ps2_drivers.irximg` through temporary EE staging memory.

The image tooling can be checked explicitly with:

```bash
cmake --build . --target ps2_drivers_irximg_check
cmake --build . --target ps2_drivers_irximg_stage_check
cmake --build . --target ps2_drivers_irximg_inspect
cmake --build . --target ps2_drivers_img_payload_check
cmake --build . --target ps2_drivers_hdd_launch_check
```

After installation:

- both libraries are under `$PS2SDK/ports/lib/`;
- headers are under `$PS2SDK/ports/include/`;
- pkg-config metadata is available as `ps2_drivers` and `ps2_drivers-img`;
- the companion image and universal `ps2_drivers_irximg_bootstrap.elf` are
  installed under `$PS2SDK/ports/share/ps2_drivers/`.

### External IRX image flavor

The external flavor is useful when EE RAM is more valuable than keeping IRX source bytes permanently embedded in the application ELF.

The required order is:

1. link against `libps2_drivers_img.a`;
2. deploy `ps2_drivers.irximg` beside the ELF and run with that directory as the current working directory;
3. call one of the `ps2_drivers_img_stage_*()` helpers **before** resetting the IOP;
4. reset/sync the IOP and apply the usual SBV patches;
5. call the existing `init_*_driver()` APIs normally.

For example:

```c
#include <ps2_drivers_img.h>
#include <ps2_joystick_driver.h>

if (ps2_drivers_img_stage_default(
        PS2_DRIVER_REQ_JOYSTICK) != PS2_DRIVERS_IMG_OK) {
    /* handle error before resetting the IOP */
}

/* SifIopReset / SifIopSync / SifInitRpc / SBV patches */

if (init_joystick_driver(true) != JOYSTICK_INIT_STATUS_OK) {
    /* handle driver initialization error */
}
```

The staging API expands driver requirements into their transitive IRX dependencies and deduplicates them. Each module's temporary EE buffer is freed immediately after its `SifExecModuleBuffer()` call returns.

For applications that use `init_only_boot_ps2_filesystem_driver()`, there is no need to duplicate boot-device detection or filesystem dependency logic. Stage the current boot filesystem plus only the application's additional drivers:

```c
if (ps2_drivers_img_stage_default_for_current_boot(
        PS2_DRIVER_REQ_AUDIO |
        PS2_DRIVER_REQ_JOYSTICK) != PS2_DRIVERS_IMG_OK) {
    /* handle error before resetting the IOP */
}

/* reset/sync the IOP and apply SBV patches */

init_only_boot_ps2_filesystem_driver();
init_audio_driver();
init_joystick_driver(true);
```

For MMCE launches, the boot-only helpers preserve `mmce:`, `mmce0:`, `mmce1:`
and `mmce2:` and select MMCEMAN, SIO2MAN, iomanX and fileXio. MMCEMAN documents
`mmce0:` and `mmce1:` for the two physical slots. The pinned driver uses the
first port for an unnumbered path and for unit 2. Use the numbered native
paths when selecting a specific card. Rebuild and deploy the matching
`ps2_drivers.irximg` when upgrading an external-image application.

For `mass:`, `mass0:` and `mass1:`, current-boot image staging queries
`USBMASS_IOCTL_GET_DRIVERNAME` on the open IRX image before resetting the IOP.
When BDM identifies USB (`usb`) or MX4SIO (`sdc`), the boot-only helper starts
just that provider with the normal 500 mount attempts. This keeps periodic
MX4SIO probes off SIO2 during USB launches, including slow USB mounts.
If `mass1:` moves to `mass0:`, the default image's module table must match
before the library changes the working directory.

Embedded builds, unsupported launchers and ambiguous paths retain the
fallback. USB gets 50 initial checks on shared paths before MX4SIO starts.
A slow USB mount can still activate MX4SIO in this case. Explicit `mx4sio:`
paths skip this probe. Full filesystem initialization remains unchanged.

If the application uses `init_ps2_filesystem_driver()` instead, use `ps2_drivers_img_stage_default_for_all_filesystems(additional_requirements)`.

## Universal storage bootstrap

One `ps2_drivers_irximg_bootstrap.elf` is now used as `BOOT.ELF` on **USB,
MX4SIO, MMCE, APA/PFS HDD, and ATA/BDM FAT/exFAT HDD**. Copy it next to the real
application and `elf_path.ini` (first line = target ELF), for example:

```text
BOOT.ELF
MVS
elf_path.ini
ps2_drivers.irximg
```

For an APA/PFS launch, wLaunchELF must forward the partition-qualified path
(e.g. `hdd0:__common:pfs:/MVS/BOOT.ELF`). The bootstrap recovers malformed
HDD startup directories and forwards the partition context to the app.

`massN:` does not identify USB, MX4SIO or ATA. The universal bootstrap probes
one storage provider at a time across clean IOP resets, preserving the
original mass path; the successful transport is retained alone. ATA/BDM
gets the `--ps2-drivers-ata-bdm` argument for subsequent app resets. The
application must still use the documented HDD/ATA staging and restore APIs.

See [bootstrap integration](tools/irximg_bootstrap/README.md),
[APA/PFS integration](docs/HDD_PFS_BOOT.md), and
[ATA FAT/exFAT integration](docs/HDD_ATA_BDM_BOOT.md). The standalone
[HDD smoke test](docs/HDD_SMOKE_TEST.md) packages this exact universal
`BOOT.ELF` and a tiny diagnostics app.

The convenience API also provides:

- `ps2_drivers_img_stage_default()` for an explicit requirement set using the standard relative image name;
- `ps2_drivers_img_stage_for_boot_device()` and `ps2_drivers_img_stage_default_for_boot_device()` when the boot device is already known;
- `ps2_drivers_img_stage_for_path()` and `ps2_drivers_img_stage_default_for_path()` when a launch path is already known;
- `ps2_drivers_img_requirements_for_boot_device()`, `ps2_drivers_img_requirements_for_path()`, and `ps2_drivers_img_requirements_for_current_boot()` when an application only wants the resolved mask.
- `ps2_drivers_img_error_string()` for readable diagnostics without duplicating the error-code switch.

After a successful initial stage, the image flavor remembers only the image path. If a driver genuinely unloads its IOP modules and later needs to initialize them again, call:

```c
deinit_joystick_driver(true);

if (ps2_drivers_img_restage_last() != PS2_DRIVERS_IMG_OK) {
    /* the remembered image source must currently be accessible */
}

init_joystick_driver(true);
```

`ps2_drivers_img_restage_last()` repeats the last successful staging request. `ps2_drivers_img_restage(requirements)` remains available when a different set is needed. Neither retains IRX payloads between initializations. `ps2_drivers_img_discard_staged()` clears temporary buffers while preserving the remembered source path; call `ps2_drivers_img_forget_source()` when the path should also be released.

The API deliberately uses a relative filename rather than a concrete device prefix. The current convention is that `ps2_drivers.irximg` lives beside the ELF and that the ELF directory is the process working directory. An IOP reset may remove the filesystem/device stack that made that directory accessible, so initial staging must still happen before reset. A later explicit restage is only possible once the same relative path is accessible again.

## EXAMPLE

Let me put an example, where we compare `Before` vs `After`. I'm not going to put the error handling in the before version otherwise will be too long :)

### BEFORE

`CMakeLists.txt`

```cmake
# Complex setup required for IRX embedding
add_custom_command(OUTPUT sio2man_irx.c
    COMMAND ${BIN2C} ${PS2SDK}/iop/irx/sio2man.irx sio2man_irx.c sio2man_irx)
add_custom_command(OUTPUT mtapman_irx.c
    COMMAND ${BIN2C} ${PS2SDK}/iop/irx/mtapman.irx mtapman_irx.c mtapman_irx)
add_custom_command(OUTPUT padman_irx.c
    COMMAND ${BIN2C} ${PS2SDK}/iop/irx/padman.irx padman_irx.c padman_irx)

target_sources(your_target PRIVATE sio2man_irx.c mtapman_irx.c padman_irx.c)
target_link_libraries(your_target PRIVATE mtap padx)
```

`main.c`

```c
extern unsigned char sio2man_irx[] __attribute__((aligned(16)));
extern unsigned int size_sio2man_irx;

extern unsigned char mtapman_irx[] __attribute__((aligned(16)));
extern unsigned int size_mtapman_irx;

extern unsigned char padman_irx[] __attribute__((aligned(16)));
extern unsigned int size_padman_irx;

void load_modules(void) {
    SifExecModuleBuffer(&sio2man_irx, size_sio2man_irx, 0, NULL, NULL);
    SifExecModuleBuffer(&mtapman_irx, size_mtapman_irx, 0, NULL, NULL);
    SifExecModuleBuffer(&padman_irx, size_padman_irx, 0, NULL, NULL);
}

void start_libraries(void) {
    mtapInit();
    padInit(0);
}

int main(int argc, char **argv) {
    // ...
    load_modules();
    start_libraries();
}
```

### AFTER

`CMakeLists.txt`

```cmake
target_link_libraries(your_target PRIVATE ps2_drivers)
```

`main.c`

```c
#include <ps2_joystick_driver.h>

int main(int argc, char **argv) {
    // ...
    init_joystick_driver(true);  // true = auto-init dependencies
}
```

### ALL DRIVERS EXAMPLE

This example initializes the most common drivers:

- FileXio (extended file I/O)
- Memory Card
- USB Mass Storage
- CDFS (CD/DVD)
- Joystick (with multitap)
- Audio
- Poweroff
- HDD

`CMakeLists.txt`

```cmake
target_link_libraries(your_target PRIVATE ps2_drivers)
```

`main.c`

```c
#include <ps2_all_drivers.h>

static void init_drivers() {
    init_fileXio_driver();
    init_memcard_driver(true);
    init_usb_driver(true);
    init_cdfs_driver();
    init_joystick_driver(true);
    init_audio_driver();
    init_poweroff_driver();
    init_hdd_driver(true, true);
}

static void deinit_drivers() {
    deinit_poweroff_driver();
    deinit_audio_driver();
    deinit_joystick_driver(false);
    deinit_usb_driver(false);
    deinit_cdfs_driver();
    deinit_memcard_driver(true);
    deinit_hdd_driver(false);
    deinit_fileXio_driver();
}

int main(int argc, char **argv) {
    init_drivers();
    // Your code here
    deinit_drivers();
    return 0;
}
```

### FILESYSTEM DRIVER EXAMPLE

For a simpler approach, use the unified filesystem driver that handles all storage devices:

```c
#include <ps2_filesystem_driver.h>

int main(int argc, char **argv) {
    // Initialize all filesystem drivers (MC, USB, CDFS, HDD, MX4SIO, MMCE)
    init_ps2_filesystem_driver();

    // Wait for a specific device to be ready
    waitUntilDeviceIsReady("mass:");

    // Your code here

    deinit_ps2_filesystem_driver();
    return 0;
}
```

### CONCLUSION

I tried to follow the KISS concept while implementing this library.

## SAMPLES

The repository includes several sample projects to demonstrate driver usage:

| Sample | Description |
|--------|-------------|
| `alldrivers_sample` | Basic initialization of all common drivers |
| `alldrivers_verbose_sample` | Verbose output during driver initialization |
| `filesystem_sample` | Filesystem driver usage |
| `hdd_sample` | HDD partition mounting |
| `listdir_sample` | Directory listing example |
| `mtap_sample` | Multitap controller support |
| `poweroff_sample` | Power-off callback handling |
| `wav_sample` | Audio playback example |
| `basic_elf_loader` | ELF loader example |
| `showiopinfo_sample` | IOP module information |

Build samples with:

```bash
cmake .. -DBUILD_SAMPLES=ON
make
```

## LICENSE

Licensed under GNU Library General Public License version 2. See LICENSE file for details.

## THANKS
