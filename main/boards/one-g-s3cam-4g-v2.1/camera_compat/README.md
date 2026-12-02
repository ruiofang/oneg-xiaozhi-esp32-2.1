# ONE-G V2.1 camera compatibility

This directory fixes the ESP-IDF **5.5.2** DVP DMA descriptor layout for the
ONE-G S3CAM V2.1 in both camera selection modes. The root `CMakeLists.txt` calls
`apply.cmake` after `project()`; it replaces exactly one source in the existing
`esp_driver_cam` target and limits the sensor driver target in fixed-model builds.
It does not change the installed SDK or managed
components. Other boards, chips and SDK versions retain their original driver.
An IDF upgrade should be reviewed against upstream before extending this guard.

The user confirmed successful GC2145 and OV5640 captures on 2026-09-23 with
this backport and the sensor-specific settings documented in the
[board README](../README.md). Preserve both the DMA fix and those clock,
sync and pixel-order settings when updating the camera stack.

## Why this is needed

The original driver creates 4092-byte DMA nodes even when ESP32-S3 PSRAM RX
requires 64-byte burst alignment. The second and following buffer addresses
are consequently unaligned. The backport uses the DMA channel's actual
alignment for descriptor allocation and each transfer. With 64-byte alignment,
nodes are at most **4032 bytes**: a 640×480 RGB565 frame uses 153 descriptors,
and an 800×600 frame uses 239. It validates input addresses, sizes and capacity,
and invalidates PSRAM cache before RX so old dirty cache lines cannot overwrite
new DMA data.

At the first controller initialization, the firmware logs:

```text
ONE-G DVP DMA alignment fix: node=4032 bytes, PSRAM alignment=64 bytes
```

## Provenance and license

`esp_cam_ctlr_dvp_gdma.c` starts from the local ESP-IDF v5.5.2 file at
`components/esp_driver_cam/dvp/src/esp_cam_ctlr_dvp_gdma.c`. It retains
Espressif's copyright and Apache-2.0 notice; the license is included as
`LICENSE`. The adapted changes follow Espressif's upstream source inspected
on 2026-09-23:

- [Original ESP-IDF v5.5.2 driver](https://github.com/espressif/esp-idf/blob/v5.5.2/components/esp_driver_cam/dvp/src/esp_cam_ctlr_dvp_gdma.c)
- [Aligned descriptor allocation and transfer setup](https://github.com/espressif/esp-idf/blob/master/components/esp_driver_cam/dvp/src/esp_cam_ctlr_dvp_gdma.c)
- [Cache invalidation before receiving a frame](https://github.com/espressif/esp-idf/blob/master/components/esp_driver_cam/dvp/src/esp_cam_ctlr_dvp_cam.c)

The v5.5.2 GDMA API is retained. The pre-RX cache operation is placed in this
DMA file to keep the compatibility replacement limited to one SDK source.

## Host regression check

From the repository root:

```sh
python3 main/boards/one-g-s3cam-4g-v2.1/camera_compat/test_dma_layout.py
```

To compare the unmodified SDK driver in the same run, append
`--original "$IDF_PATH/components/esp_driver_cam/dvp/src/esp_cam_ctlr_dvp_gdma.c"`.
The original must demonstrate unaligned node addresses at both frame sizes.

The test compiles the **shipping C source**, replacing only IDF headers and
hardware APIs with host stubs. AddressSanitizer and UndefinedBehaviorSanitizer
check 640×480 and 800×600 layouts, internal/PSRAM buffers and 4/16/32/64/128-byte
alignments. It verifies complete contiguous frame coverage, descriptor bounds,
DMA ownership, cache invalidation before start and rejection of misaligned or
oversized inputs. This verifies memory layout and API sequencing; actual image
quality still requires a camera capture on the board.

## GC2145 SVGA reference color profile

`apply_color.cmake`, also included after `project()`, replaces the GC2145 source
in the `esp_cam_sensor` target for this board on ESP32-S3 when the camera selection
is automatic or fixed to GC2145. It copies the unchanged 1.5.2 driver into the build directory with a
locally generated `gc2145_settings.h`; the driver's quoted include selects this
header. The installed SDK and managed component files remain untouched.

`color_profile/generate.py` validates the original driver and header SHA256
values, then replaces only the first AWB and CC blocks of the native SVGA
800×600 RGB565 table. The two checked-in reference fragments contain all 197 AWB
and 21 color-matrix writes from Espressif's `esp32-camera` calibration. Their
comments record the upstream revision and source hash. The original reset,
LSC, gamma, geometry, clocks, later SVGA overrides and all other mode tables
remain byte-for-byte intact. Updating the component requires reviewing the
new source and calibration before changing the expected hashes.

Replacement during the normal reset/init sequence matters: writing a second
AWB LUT over the initialized sensor can leave old entries not mentioned in the
reference table. There is no added runtime reset or warmup delay. The common
camera code verifies fixed AWB/CC registers after mode selection, restores
page zero, and retains the separate GC2145 clock and RGB565 byte-order fixes.

Run the generator and CMake-isolation host checks with:

```sh
python3 main/boards/one-g-s3cam-4g-v2.1/camera_compat/color_profile/test_profile.py
```

This verifies source isolation and calibration programming, not actual white
balance. The observed yellow cast still requires device captures to validate.
OV2640 receives a separate YUYV/automatic-white-balance register check in the
application; GC0308 and OV5640 are unchanged by this color profile.
