#pragma once

// Where the HIGHWAY menu's preview (content/preview_song.h) stands: its track
// and star power meter drawn on the poster, turning with the menus' camera
// as the screen comes and goes, and the menu's lit lanes drawn with it.

#include "addresses.h"
#include "render/frame.h"

#include <cstdint>
#include <string_view>
#include <vector>

class PS2Runtime;
struct R5900Context;

namespace gh2
{
    // The preview going up, or down with false: the menus' plane as it is
    // now taken for its rest, before its screen turns in.
    void startPreviewFrame(uint8_t *rdram, bool on);
    // Its track, Track::Draw's `track`, about to be drawn: its camera
    // framed from now on, the lit lanes put with it.
    void previewTrackDrawn(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t track);
    // The preview's track drawn `scale` as large about the screen's (x, y),
    // and none of it below `bottom` (all normalized, y down from the top),
    // so it stands on the poster's foot: {ghc_profile preview_frame scale x y
    // bottom}.
    void framePreviewTrack(float scale, float x, float y, float bottom);
    // The preview's star power meter, the HUD's own at its own place, drawn
    // `scale` as large about the screen's (x, y) and moved (dx, dy) on it, so
    // it sits on the poster as a song shows it: {ghc_profile preview_meter
    // scale x y dx dy}.
    void framePreviewMeter(float scale, float x, float y, float dx, float dy);
    // A camera as it is read, framed if it is the preview's track's.
    void framePreviewCamera(uint8_t *rdram, Camera &camera);
    // A pass of `mesh`, framed if it is a piece of the preview's meter.
    void framePreviewMeterDraw(std::string_view mesh, uint8_t *rdram, DrawCall &draw);
    // The menu's lit lanes, drawn with the preview's track: `meshes` put in
    // the track's group and `root`, a Mesh they hang from, under its place,
    // again whenever the track is made; none with 0 (all as Hmx::Objects):
    // {ghc_profile preview_lit root mesh ...}.
    void previewLitLanes(uint32_t root, std::vector<uint32_t> meshes);

    void installPreviewFrame(PS2Runtime &runtime, const Addresses &addresses);
}
