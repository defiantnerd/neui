#pragma once

// System dark / light tracking for the crossplatform host's Android platform
// layer (plans/android-host.md, decision 7). Mirror of web/theme_provider_web.h:
// the platform reads Configuration.uiMode's night bit in platform_init (before
// any frame paints, so the first frame already has the right palette) and again
// when a configuration change arrives; this writes the process palette and bumps
// its version. The caller then runs broadcast_theme_change() - on the neui
// thread, from the event loop: the UI thread only queues the change, because
// the palette is single-threaded and the broadcast reaches client callbacks.
//
// The palettes are neui's defaults. Android 12+ exposes the wallpaper-derived
// accent (android.R.color.system_accent1_*); reading it is left for later, so
// the accent is neui's own on every API level.

#include "../theme_palette.h"

#include <cstdint>

namespace neui_detail
{
  // Applies the night flag; true when the palette changed (the caller
  // broadcasts only then, so a configuration change that is not a night-mode
  // change - rotation, font scale - does not repaint every frame for nothing).
  inline bool theme_apply_android_night(bool night)
  {
    Palette& p = mutable_current_palette();
    if (p.is_dark == night) return false;   // nothing else on Android writes it
    const uint32_t prev_version = p.version;
    p = night ? default_dark_palette() : default_light_palette();
    p.version = prev_version + 1;   // caches / sessions notice the change
    return true;
  }
}
