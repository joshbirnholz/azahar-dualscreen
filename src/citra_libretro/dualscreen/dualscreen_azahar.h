/*
 * Copyright 2026 Azahar Emulator Project
 * Licensed under GPLv3 or any later version
 * Refer to the LICENSE.txt file included.
 *
 * What this fork of Azahar adds for Dualscreen (github.com/joshbirnholz/dual-screen),
 * which loads this core as a libretro core and then asks it, by name, for
 * dualscreen_azahar_get_api(). libretro itself has no way to scan an amiibo,
 * answer a game's own keyboard or feed the 3DS camera, so these are the few
 * calls that do. A frontend that never asks gets stock Azahar.
 *
 * Plain C, so the frontend needs nothing of Azahar's to use it: a copy of this
 * header is all it includes. Everything here may be called from the thread
 * that calls retro_run(), between calls to it; what has to happen inside the
 * emulator happens at the start of the next retro_run().
 */

#ifndef DUALSCREEN_AZAHAR_H
#define DUALSCREEN_AZAHAR_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Raised whenever a call is added at the end of the struct; never otherwise. */
#define DUALSCREEN_AZAHAR_API_VERSION 1

/* What dualscreen_azahar_amiibo_state() says. */
#define DUALSCREEN_AZAHAR_AMIIBO_NOT_LOOKING 0 /* the game isn't reading NFC now */
#define DUALSCREEN_AZAHAR_AMIIBO_LOOKING 1     /* it is waiting for a figure */
#define DUALSCREEN_AZAHAR_AMIIBO_IN_USE 2      /* one is being read or written */

/* A game's software keyboard, put up. The strings live until the answer. */
struct dualscreen_azahar_keyboard {
    /* A new one for every keyboard, which its answer names. */
    uint32_t serial;
    /* The game's hint for the field ("Enter a name"), UTF-8, maybe empty. */
    const char* hint;
    /* The most characters the field takes, 0 when the game said none. */
    uint32_t max_length;
    /* Whether the field may have more than one line. */
    int multiline;
    /* Whether the game takes only digits (a number pad). */
    int digits_only;
    /* The buttons, left to right, as the game names them. Their index is the
     * button the answer gives back. At least one, at most three. */
    uint32_t button_count;
    const char* buttons[3];
    /* Which of them confirms what was typed: the right-most. */
    uint32_t confirm_button;
};

typedef void (*dualscreen_azahar_keyboard_callback)(const struct dualscreen_azahar_keyboard* keyboard,
                                                    void* user);

struct dualscreen_azahar_api {
    /* DUALSCREEN_AZAHAR_API_VERSION as built, and sizeof this struct. */
    uint32_t version;
    uint32_t size;

    /* --- amiibo --------------------------------------------------------- */

    /* What the game is doing with NFC, as of the last retro_run(). */
    int (*amiibo_state)(void);
    /* Holds the amiibo in this file (a 540-byte or longer dump) to the
     * console. The game reads it -- and writes its save data back into this
     * file, as a real figure would be written. It is held there from when
     * the game next looks for a figure until the game has been done with it
     * for ten seconds, as a figure is tapped rather than left on the console.
     * 0 when the file is not one; otherwise it waits for the game to look. */
    int (*load_amiibo)(const char* path);
    /* Takes it away again. */
    void (*remove_amiibo)(void);
    /* Counts each time the game finished writing to the amiibo held, so a
     * frontend can copy the file back to a real figure. */
    uint32_t (*amiibo_writes)(void);

    /* --- the game's keyboard ------------------------------------------- */

    /* Called, from inside retro_run(), when a game puts its keyboard up.
     * With no callback set, the keyboard is answered at once with the
     * console's user name, as stock Azahar does. */
    void (*set_keyboard_callback)(dualscreen_azahar_keyboard_callback callback, void* user);
    /* Answers keyboard `serial` with `text` (UTF-8) and the button pressed.
     * NULL when the game will take it; otherwise why not, in a sentence for
     * the player, and the keyboard is still up. */
    const char* (*answer_keyboard)(uint32_t serial, const char* text, uint32_t button);

    /* --- the cameras ----------------------------------------------------- */

    /* Which of the 3DS's cameras the game is capturing from now: bit 0 the
     * outer right, bit 1 the inner (facing the player), bit 2 the outer left. */
    uint32_t (*camera_wanted)(void);
    /* The picture every camera sees from now on: RGBA, 8 bits a channel,
     * `stride` bytes a row. The core keeps a copy. NULL, or 0 width or
     * height, goes back to black. */
    void (*set_camera_frame)(const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t stride);
};

#if defined(_WIN32)
#define DUALSCREEN_AZAHAR_EXPORT __declspec(dllexport)
#else
#define DUALSCREEN_AZAHAR_EXPORT __attribute__((visibility("default")))
#endif

/* The frontend looks this up by name, with dlsym() or GetProcAddress(). */
DUALSCREEN_AZAHAR_EXPORT const struct dualscreen_azahar_api* dualscreen_azahar_get_api(void);

#ifdef __cplusplus
}
#endif

#endif /* DUALSCREEN_AZAHAR_H */
