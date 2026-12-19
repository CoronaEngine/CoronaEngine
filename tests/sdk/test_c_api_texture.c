#include <CoronaEngineC.h>

#include <stdint.h>
#include <stdio.h>

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "texture path argument is required\n");
        return 2;
    }

    ce_engine_desc engine;
    ce_engine_desc_default(&engine, sizeof engine);
    engine.systems = CE_SYSTEMS_SCENE;
    if (ce_initialize(&engine) != CE_OK) {
        fprintf(stderr, "initialize failed: %s\n", ce_last_error());
        return 1;
    }

    uint64_t resource = 0;
    if (ce_texture_import(NULL, &resource) != CE_INVALID_ARGUMENT) {
        fprintf(stderr, "null texture path was accepted\n");
        return 1;
    }
    if (ce_texture_import("", &resource) != CE_INVALID_ARGUMENT) {
        fprintf(stderr, "empty texture path was accepted\n");
        return 1;
    }
    if (ce_texture_import(argv[1], NULL) != CE_INVALID_ARGUMENT) {
        fprintf(stderr, "null texture output was accepted\n");
        return 1;
    }

    const ce_status status = ce_texture_import(argv[1], &resource);
    if (status != CE_OK || resource == 0) {
        fprintf(stderr, "texture import failed: status=%d error=%s\n", status, ce_last_error());
        return 1;
    }

    if (ce_shutdown() != CE_OK) {
        fprintf(stderr, "shutdown failed: %s\n", ce_last_error());
        return 1;
    }
    printf("SdkCApiTextureTests: all checks passed\n");
    return 0;
}
