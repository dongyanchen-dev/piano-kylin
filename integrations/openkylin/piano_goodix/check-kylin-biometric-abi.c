// SPDX-License-Identifier: GPL-2.0-only
/* Match libbiometric.so.0 (0.9.63kord3~rc21.1) on the ARM64 Kylin tablet.
 * An ABI mismatch would dispatch the wrong operation in the system daemon.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <biometric_common.h>
#include <biometric_version.h>

_Static_assert(BIO_DRV_API_VERSION_MAJOR == 0 &&
               BIO_DRV_API_VERSION_MINOR == 10 &&
               BIO_DRV_API_VERSION_FUNC == 2, "unexpected driver API");
_Static_assert(BIO_APP_API_VERSION_MAJOR == 0 &&
               BIO_APP_API_VERSION_MINOR == 11 &&
               BIO_APP_API_VERSION_FUNC == 1, "unexpected app API");
_Static_assert(sizeof(bio_dev) == 1392, "bio_dev_new allocation size");
_Static_assert(offsetof(bio_dev, enable) == 36, "driver enable flag");
_Static_assert(offsetof(bio_dev, plugin_handle) == 1192, "plugin handle");
_Static_assert(offsetof(bio_dev, ops_free) == 1216, "driver cleanup");
_Static_assert(offsetof(bio_dev, ops_open) == 1232, "open callback");
_Static_assert(offsetof(bio_dev, ops_close) == 1240, "close callback");
_Static_assert(offsetof(bio_dev, ops_enroll) == 1256, "enroll callback");
_Static_assert(offsetof(bio_dev, ops_verify) == 1264, "verify callback");

