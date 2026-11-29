#if defined(__cplusplus)
#error "probe_c_api.c MUST be compiled as pure C (/TC /std:c11), not C++"
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if !__has_include("aero/c_api.h")
#error "MISSING_M6_HEADER: include/aero/c_api.h not yet implemented"
#else
#include "aero/c_api.h"

static const char* find_case_arg(int argc, char** argv) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (strcmp(argv[i], "--case") == 0) {
            return argv[i + 1];
        }
    }
    return "";
}

int main(int argc, char** argv) {
    const char* case_id = find_case_arg(argc, argv);
    if (case_id[0] == '\0') {
        fprintf(stderr, "Missing --case <ID>\n");
        return 2;
    }

    if (strcmp(case_id, "T1-F20-01") == 0 || strcmp(case_id, "T2-F20-05") == 0) {
        printf("C99 header aero/c_api.h compiled cleanly with zero C++ STL dependencies\n");
        return 0;
    }

    if (strcmp(case_id, "T1-F20-02") == 0) {
        uint32_t ver = aero_c_api_version();
        if (ver == 0u) {
            fprintf(stderr, "aero_c_api_version() returned 0\n");
            return 1;
        }
        printf("aero_c_api_version=%u\n", (unsigned)ver);
        return 0;
    }

    if (strcmp(case_id, "T2-F20-01") == 0 || strcmp(case_id, "T2-F20-04") == 0) {
        aero_view_destroy(NULL);
        aero_device_destroy(NULL);
        aero_bus_destroy(NULL);
        printf("NULL handle destroy calls completed safely\n");
        return 0;
    }

    fprintf(stderr, "Case %s requires M6 aero_c_api runtime implementation\n", case_id);
    return 1;
}
#endif
