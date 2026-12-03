// Copyright 2026 Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

namespace Core {
class System;
}

// The libretro core's side of dualscreen_azahar.h.
namespace DualscreenAzahar {

// At retro_init(): the keyboard that asks the frontend, and the camera it feeds.
void RegisterFrontend(Core::System& system);
// Whenever settings are applied: every camera is the frontend's.
void ApplySettings();
// At the start of every retro_run(): answers and amiibo the frontend handed over.
void BeforeRun();
// When a game is unloaded.
void Reset();

} // namespace DualscreenAzahar
