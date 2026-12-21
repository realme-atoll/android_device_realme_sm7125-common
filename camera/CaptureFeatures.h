// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <hardware/camera_common.h>
#include <system/camera_metadata.h>

namespace realme {

void readTags(const vendor_tag_ops_t& ops);

struct Size {
    int32_t width = 0;
    int32_t height = 0;

    bool valid() const { return width > 0 && height > 0; }
    bool matches(int64_t w, int64_t h) const { return width == w && height == h; }
};

// Keep the static stream map and the per-request controls in agreement.
struct CaptureFeatures {
    Size binned;
    Size full;
    uint32_t featureTag = 0;
    uint32_t autoHdrTag = 0;
    uint32_t nightTag = 0;
    bool monoPortrait = false;

    // A JPEG wider or taller than the ordinary readout needs remosaic
    // even when CamX crops or scales it below the maximum sensor size.
    bool needsRemosaic(int64_t width, int64_t height) const {
        return binned.valid() && full.valid() && width > 0 && height > 0 &&
               width <= full.width && height <= full.height &&
               (width > binned.width || height > binned.height);
    }

    bool configure(camera_metadata_t* metadata, bool checkQuadCfa, bool allowNight);
    void install(hw_device_t* device) const;
};

}  // namespace realme
