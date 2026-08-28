#pragma once

#include "app/settings.hpp"
#include "oceanscribe/protocol/audio_spectrum.hpp"

namespace oceanscribe::ui {

struct AudioVisualizerParams {
    int width = 0;
    int height = 0;
    float time = 0.0F;
    float low_level = 0.0F;
    float mid_level = 0.0F;
    protocol::AudioSpectrum bands{};
    app::OverlayAppearance appearance = app::OverlayAppearance::Glass;
    app::ColorTheme theme = app::ColorTheme::Dark;
    bool cleanup = false;
};

} // namespace oceanscribe::ui
