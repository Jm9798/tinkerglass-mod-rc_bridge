// SPDX-License-Identifier: AGPL-3.0-or-later
/* Standalone read-only check. Deliberately excludes all transfer code. */
#include "version.h"

int main(void) {
    char version[24], detail[128];
    if (!n3_device() || init_duss()) return 1;
    bool ok = n3_version(version, detail);
    puts(detail);
    return ok ? 0 : 1;
}
