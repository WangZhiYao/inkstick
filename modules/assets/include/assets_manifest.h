#pragma once

// Named frame layout for the two RLE blobs packed into the assets partition
// image (build/assets.bin, see assets_image.h). This mirrors the NAMES order in
// art-mockups/light-day/pack_ui.py and pack_frames.py; keep all frame index
// arithmetic here so assets.cpp and host tests share one source of truth.
//
// ui.rle (52 frames):
//   0..1    MENU landscape selected 0..1
//   2..3    MENU portrait selected 0..1
//   4..13   SETTINGS landscape: SOUND on 4..8, SOUND off 9..13
//   14..23  SETTINGS portrait:  SOUND on 14..18, SOUND off 19..23
//   24..27  POWER OFF?: landscape 0..1, portrait 0..1 (0=POWER OFF, 1=CANCEL)
//   28..29  ABOUT: landscape, portrait
//   30..41  POWER OFF page: day land 30..32, day port 33..35,
//           night land 36..38, night port 39..41
//   42..43  SLEEP page: landscape, portrait
//   44..49  POWER menu: landscape 0..2, portrait 0..2
//   50..51  DASHBOARD page static shell: landscape, portrait
//
// lightday.rle (52 frames):
//   0..23   landscape facts HOUR 00..23
//   24      landscape arrival
//   25      landscape locked arrival
//   26..49  portrait facts HOUR 00..23
//   50      portrait arrival
//   51      portrait locked arrival

namespace assets_manifest {

constexpr int kMenuFrames = 2;
constexpr int kSettingsFrames = 5;
constexpr int kSettingsStates = 2;
constexpr int kPowerOffFrames = 2;
constexpr int kPowerMenuFrames = 3;
constexpr int kPowerOffPageVariants = 3;

constexpr int kUiFrameCount = 52;
constexpr int kDeckCardCount = 25;  // HOUR 00..23 + HOUR 24 arrival
constexpr int kDeckFrameCount = 52;

constexpr int kMenuBase = 0;
constexpr int kSettingsBase = 4;
constexpr int kPowerOffBase = 24;
constexpr int kAboutBase = 28;
constexpr int kPowerOffPageBase = 30;
constexpr int kSleepBase = 42;
constexpr int kPowerMenuBase = 44;
constexpr int kDashboardBase = 50;

inline constexpr int menuIndex(int selected, bool portrait)
{
    return kMenuBase + (portrait ? kMenuFrames : 0) + selected;
}

inline constexpr int settingsIndex(int selected, bool portrait, bool sound_on)
{
    return kSettingsBase + (portrait ? kSettingsFrames * kSettingsStates : 0) +
           (sound_on ? 0 : kSettingsFrames) + selected;
}

inline constexpr int powerOffIndex(int selected, bool portrait)
{
    return kPowerOffBase + (portrait ? kPowerOffFrames : 0) + selected;
}

inline constexpr int aboutIndex(bool portrait)
{
    return kAboutBase + (portrait ? 1 : 0);
}

inline constexpr int powerOffPageIndex(bool day, int variant, bool portrait)
{
    return kPowerOffPageBase + (day ? 0 : 6) + (portrait ? 3 : 0) + variant;
}

inline constexpr int sleepPageIndex(bool portrait)
{
    return kSleepBase + (portrait ? 1 : 0);
}

inline constexpr int powerMenuIndex(int selected, bool portrait)
{
    return kPowerMenuBase + (portrait ? kPowerMenuFrames : 0) + selected;
}

inline constexpr int dashboardIndex(bool portrait)
{
    return kDashboardBase + (portrait ? 1 : 0);
}

inline constexpr int deckIndex(int page, bool portrait, bool arrival_locked)
{
    if (page == kDeckCardCount - 1 && arrival_locked) {
        return portrait ? 51 : 25;
    }
    return page + (portrait ? 26 : 0);
}

inline constexpr bool validUiCount(int count)
{
    return count == kUiFrameCount;
}

inline constexpr bool validDeckCount(int count)
{
    return count == kDeckFrameCount;
}

}  // namespace assets_manifest
