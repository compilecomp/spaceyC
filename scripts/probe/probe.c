#include "manifest.h"
#include "scstd/arena.h"
#include <stdio.h>

int main(void)
{
    SC_Arena a;
    TestManifest m;
    const char *message = NULL;
    ManifestStatus st = manifest_load("/tmp/mtprobe/full/basic.ctest", &m, &message, &a);
    printf("status=%d (%s)\n", (int)st, manifest_status_name(st));
    if (message) printf("message: %s\n", message);
    return 0;
}
