/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RC_N3_TARGET_H
#define RC_N3_TARGET_H

#include "../src/shared/platform_guard.h"

#define N3_TARGET "48.00.07.47"

static inline bool n3_device(void) {
    char platform[48];
    if (!rc_detect_device_platform(platform, sizeof platform) || strcmp(platform, "zv300"))
        return false;
#if defined(RC_N3_CUSTOM) && defined(__ANDROID__)
    /* The SDK also lists other N3 releases. Restrict this experiment to
     * the exact device and build used for the stock restore test. */
    char device[PROP_VALUE_MAX], build[PROP_VALUE_MAX];
    return __system_property_get("ro.product.device", device) > 0 &&
           !strcmp(device, "e3t_zv300") &&
           __system_property_get("ro.build.version.incremental", build) > 0 &&
           !strcmp(build, "29024");
#else
    return true;
#endif
}
#endif
