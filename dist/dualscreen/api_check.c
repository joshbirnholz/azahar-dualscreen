/*
 * Copyright 2026 Azahar Emulator Project
 * Licensed under GPLv3 or any later version
 * Refer to the LICENSE.txt file included.
 *
 * CI's check that a built core gives Dualscreen what it looks for: loads it
 * as Dualscreen does, finds dualscreen_azahar_get_api() and the libretro entry
 * points by name, and calls what can be called without a game.
 */

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#include "dualscreen_azahar.h"

typedef const struct dualscreen_azahar_api* (*get_api_fn)(void);

static int fail(const char* why) {
    fprintf(stderr, "api-check: %s\n", why);
    return 1;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        return fail("usage: api-check <core>");
    }
    void* core = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!core) {
        return fail(dlerror());
    }
    if (!dlsym(core, "retro_run") || !dlsym(core, "retro_load_game")) {
        return fail("the libretro entry points are missing");
    }
    get_api_fn get_api = (get_api_fn)dlsym(core, "dualscreen_azahar_get_api");
    if (!get_api) {
        return fail("dualscreen_azahar_get_api is not exported");
    }
    const struct dualscreen_azahar_api* api = get_api();
    if (!api || api->version != DUALSCREEN_AZAHAR_API_VERSION ||
        api->size != sizeof(struct dualscreen_azahar_api)) {
        return fail("the API is not the one this header describes");
    }
    if (!api->amiibo_state || !api->load_amiibo || !api->remove_amiibo || !api->amiibo_writes ||
        !api->set_keyboard_callback || !api->answer_keyboard || !api->camera_wanted ||
        !api->set_camera_frame) {
        return fail("a call is missing");
    }
    if (api->amiibo_state() != DUALSCREEN_AZAHAR_AMIIBO_NOT_LOOKING) {
        return fail("with no game, nothing should be looking for an amiibo");
    }
    if (api->load_amiibo("/nonexistent.bin") != 0) {
        return fail("a missing file was taken for an amiibo");
    }
    if (api->answer_keyboard(1, "x", 0) == NULL) {
        return fail("a keyboard that was never up took an answer");
    }
    const unsigned char red[4 * 4] = {255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255};
    api->set_camera_frame(red, 2, 2, 8);
    api->set_camera_frame(NULL, 0, 0, 0);
    if (api->camera_wanted() != 0) {
        return fail("no camera should be capturing with no game");
    }
    printf("api-check: %s gives Dualscreen API version %u\n", argv[1], api->version);
    return 0;
}
