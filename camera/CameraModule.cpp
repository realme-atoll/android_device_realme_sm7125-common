// SPDX-License-Identifier: Apache-2.0

#include "CaptureFeatures.h"

#include <android/log.h>
#include <cutils/properties.h>
#include <dlfcn.h>
#include <hardware/camera_common.h>
#include <system/camera_metadata.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

namespace {

camera_module_t* vendorModule;

// These are the ODM logicalCameraId values. The sensorId fields use a different order.
// RMX2061 exposes telephoto (3) and front ultrawide (5). Its portrait pairs
// combine main and ultrawide on the rear (6) and front (7).
// RMX2170 and RMX3081 have a private mono sensor (3). Their rear portrait pairs
// combine main with ultrawide (5) or mono (6). Macro (4) is independent.
// These pairs use vendor portrait streams. Switching a public lens opens a new session.
enum LensId {
    kMain = 0,
    kFront = 1,
    kUltrawide = 2,
    kTelephoto = 3,
    kMacro = 4,
    kFrontUltrawide = 5,
    kMainMonoPortrait = 6,
};

constexpr int32_t kFilmFps = 24;
constexpr int32_t kVideoFps = 60;
constexpr int32_t kHighSpeedFps = 120;
constexpr int32_t kVideoWidth = 1920;
constexpr int32_t kVideoHeight = 1080;
constexpr int64_t kVideoFrameNs = 1'000'000'000LL / kVideoFps;
constexpr size_t kModeFields = 5;

bool isPublicLens(const char* device, int id) {
    const bool sixPro = strcmp(device, "RMX2061") == 0;
    if (!sixPro && strcmp(device, "RMX2170") != 0 && strcmp(device, "RMX3081") != 0) {
        return false;
    }
    return id == kMain || id == kFront || id == kUltrawide || id == kMacro ||
           (sixPro && (id == kTelephoto || id == kFrontUltrawide));
}

struct MetadataDeleter {
    void operator()(camera_metadata_t* data) const { free_camera_metadata(data); }
};
using Metadata = std::unique_ptr<camera_metadata_t, MetadataDeleter>;

// Camera2 high-speed entries are (width, height, min FPS, max FPS, batch size).
// A variable preview range alone does not establish a fixed recording rate.
bool hasFastMode(const int32_t* data, size_t count, int64_t width, int64_t height, int32_t fps) {
    for (size_t i = 0; i < count; i += kModeFields) {
        const int32_t* mode = data + i;
        if (mode[0] == width && mode[1] == height && mode[2] == fps && mode[3] == fps &&
            mode[4] > 0) return true;
    }
    return false;
}

bool hasRecorderOutput(const camera_metadata_ro_entry_t& streams, int32_t width, int32_t height) {
    for (size_t i = 0; i < streams.count; i += 4) {
        const int32_t* row = streams.data.i32 + i;
        if (row[0] == HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED && row[1] == width &&
            row[2] == height && row[3] == ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT) {
            return true;
        }
    }
    return false;
}

// Apply the common AVC/HEVC encoder limits in media_codecs_c2.xml to every
// public lens. CamX advertises 1080p240 even though it exceeds the block budget.
std::vector<int32_t> recordingModes(const camera_metadata_t* source,
                                    const camera_metadata_ro_entry_t& modes) {
    constexpr int64_t kBlocksPerSecond = 979'200;
    constexpr int64_t kBlockSize = 16;
    constexpr int32_t kMaxEncoderFps = 240;
    camera_metadata_ro_entry_t streams;
    if (modes.type != TYPE_INT32 || modes.count % kModeFields ||
        find_camera_metadata_ro_entry(source, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
                                      &streams) ||
        streams.type != TYPE_INT32 || streams.count % 4) return {};

    std::vector<int32_t> supported;
    supported.reserve(modes.count);
    for (size_t i = 0; i < modes.count; i += kModeFields) {
        const int32_t* mode = modes.data.i32 + i;
        const int32_t width = mode[0], height = mode[1], fps = mode[3];
        if (width <= 0 || height <= 0 || mode[2] <= 0 || mode[2] > fps || mode[4] <= 0 ||
            fps > kMaxEncoderFps || fps < kHighSpeedFps) continue;
        const int64_t columns = (width + kBlockSize - 1) / kBlockSize;
        const int64_t rows = (height + kBlockSize - 1) / kBlockSize;
        if (columns * rows <= kBlocksPerSecond / fps &&
            hasRecorderOutput(streams, width, height) &&
            hasFastMode(modes.data.i32, modes.count, width, height, fps)) {
            supported.insert(supported.end(), mode, mode + kModeFields);
        }
    }
    return supported;
}

Metadata publicCharacteristics(const camera_metadata_t* source, int id) {
    camera_metadata_ro_entry_t entry;
    if (find_camera_metadata_ro_entry(source, ANDROID_REQUEST_AVAILABLE_CAPABILITIES, &entry) ||
        entry.type != TYPE_BYTE || !entry.count) {
        return nullptr;
    }
    std::vector<uint8_t> caps(entry.data.u8, entry.data.u8 + entry.count);
    auto has = [&](uint8_t cap) { return std::find(caps.begin(), caps.end(), cap) != caps.end(); };
    if (!has(ANDROID_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE) ||
        has(ANDROID_REQUEST_AVAILABLE_CAPABILITIES_SECURE_IMAGE_DATA)) {
        return nullptr;
    }
    if (id >= kUltrawide) {
        caps.erase(std::remove(caps.begin(), caps.end(),
                               ANDROID_REQUEST_AVAILABLE_CAPABILITIES_SYSTEM_CAMERA), caps.end());
    }

    constexpr uint8_t highSpeed = ANDROID_REQUEST_AVAILABLE_CAPABILITIES_CONSTRAINED_HIGH_SPEED_VIDEO;
    camera_metadata_ro_entry_t modes{};
    const bool hasModes = !find_camera_metadata_ro_entry(
            source, ANDROID_CONTROL_AVAILABLE_HIGH_SPEED_VIDEO_CONFIGURATIONS, &modes);
    std::vector<int32_t> supported;
    if (has(highSpeed) && hasModes) supported = recordingModes(source, modes);
    if (supported.empty()) {
        caps.erase(std::remove(caps.begin(), caps.end(), highSpeed), caps.end());
    }

    // CamX accepts regular 60 fps on the primary lenses at sizes with a
    // matching 120 fps path. Never derive this from an unrelated resolution.
    const bool fast = (id == kMain || id == kFront) &&
            hasFastMode(supported.data(), supported.size(), kVideoWidth, kVideoHeight, kHighSpeedFps);

    // Keep the original exposure ranges, including low-light preview.
    // Add fixed 24 fps only where an existing range includes it.
    camera_metadata_ro_entry_t ranges{};
    std::vector<int32_t> rates;
    bool changeRates = false;
    if (!find_camera_metadata_ro_entry(source, ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES,
                                        &ranges) &&
        ranges.type == TYPE_INT32 && ranges.count && ranges.count % 2 == 0) {
        bool fixedFilm = false, fixedVideo = false, supportsFilm = false;
        for (size_t i = 0; i < ranges.count; i += 2) {
            const int32_t min = ranges.data.i32[i];
            const int32_t max = ranges.data.i32[i + 1];
            supportsFilm |= min <= kFilmFps && max >= kFilmFps;
            fixedFilm |= min == kFilmFps && max == kFilmFps;
            fixedVideo |= min == kVideoFps && max == kVideoFps;
            rates.insert(rates.end(), {min, max});
        }
        if (supportsFilm && !fixedFilm) rates.insert(rates.end(), {kFilmFps, kFilmFps});
        if (fast && !fixedVideo) rates.insert(rates.end(), {kVideoFps, kVideoFps});
        changeRates = rates.size() != ranges.count;
    }
    const bool changeCaps = caps.size() != entry.count;

    // clone_camera_metadata leaves no room for additional FPS pairs.
    const size_t extra = rates.size() > ranges.count ?
            (rates.size() - ranges.count) * sizeof(int32_t) : 0;
    Metadata copy(allocate_camera_metadata(get_camera_metadata_entry_count(source),
                                           get_camera_metadata_data_count(source) + extra));
    if (!copy || append_camera_metadata(copy.get(), source) ||
        (hasModes && supported.size() != modes.count &&
         update_camera_metadata_entry(copy.get(), modes.index, supported.data(), supported.size(),
                                      nullptr)) ||
        (changeCaps && update_camera_metadata_entry(copy.get(), entry.index, caps.data(),
                                                    caps.size(), nullptr)) ||
        (changeRates && update_camera_metadata_entry(copy.get(), ranges.index, rates.data(),
                                                     rates.size(), nullptr))) {
        __android_log_print(ANDROID_LOG_ERROR, "RealmeCamera", "Cannot copy camera %d metadata", id);
        return nullptr;
    }

    // Camera2 reports (format, width, height, nanoseconds) for each stream.
    // Expose 60 fps for the private video stream at sizes that have a fixed
    // 120 fps high-speed mode. Preserve all other vendor durations.
    constexpr size_t kDurationFields = 4;
    camera_metadata_entry_t durations;
    if (fast && !find_camera_metadata_entry(copy.get(), ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS,
                                             &durations) &&
        durations.type == TYPE_INT64 && durations.count % kDurationFields == 0) {
        for (size_t i = 0; i < durations.count; i += kDurationFields) {
            int64_t* stream = durations.data.i64 + i;
            if (stream[0] == HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED &&
                stream[1] <= kVideoWidth && stream[2] <= kVideoHeight &&
                hasFastMode(supported.data(), supported.size(), stream[1], stream[2],
                            kHighSpeedFps) && stream[3] > kVideoFrameNs) {
                stream[3] = kVideoFrameNs;
            }
        }
    }

    return copy;
}

void getVendorTags(vendor_tag_ops_t* ops) {
    // CamX registers this pointer with libcamera_metadata. Always let the
    // provider supply the table and keep its original lifetime.
    vendorModule->get_vendor_tag_ops(ops);
    realme::readTags(*ops);
}

int getInfo(int id, camera_info_t* info, realme::CaptureFeatures* features) {
    if (!info || id < 0) return -EINVAL;
    int status = vendorModule->get_camera_info(id, info);
    if (status != 0 || !info->static_camera_characteristics) {
        return status;
    }

    // The framework holds this pointer for the lifetime of the module. CamX
    // retains its own unmodified metadata for session and stream configuration.
    struct CachedInfo {
        std::once_flag once;
        Metadata copy;
        realme::CaptureFeatures features;
    };
    static std::array<CachedInfo, kFrontUltrawide + 1> cache;
    if (id < 0 || static_cast<size_t>(id) >= cache.size()) return status;
    auto& cached = cache[id];
    std::call_once(cached.once, [&] {
        char device[PROPERTY_VALUE_MAX];
        property_get("ro.product.vendor.device", device, "");
        if (isPublicLens(device, id)) {
            cached.copy = publicCharacteristics(info->static_camera_characteristics, id);
            // Probe the main and selfie cameras for a matching full-size QCFA mode.
            const bool primary = id == kMain || id == kFront;
            // On RMX2170, AI Night extended exposure on main and ultrawide.
            // All products also require the vendor tag and an advertised Night scene.
            const bool night = id == kMain || id == kUltrawide;
            if (cached.copy && !cached.features.configure(cached.copy.get(), primary, night)) {
                __android_log_print(ANDROID_LOG_ERROR, "RealmeCamera", "Invalid camera %d streams", id);
                cached.copy.reset();
            }
        }
    });
    if (cached.copy) {
        info->static_camera_characteristics = cached.copy.get();
        if (features) *features = cached.features;
    }
    return status;
}

int getCameraInfo(int id, camera_info_t* info) {
    return getInfo(id, info, nullptr);
}

int openCamera(const hw_module_t*, const char* id, hw_device_t** device) {
    if (!id || !*id || !device) return -EINVAL;
    realme::CaptureFeatures features;
    if (id[0] >= '0' && id[0] <= '0' + kFrontUltrawide && !id[1]) {
        camera_info_t info{};
        getInfo(id[0] - '0', &info, &features);
    } else if (id[0] == '0' + kMainMonoPortrait && !id[1]) {
        // Guard only the main and mono pair. RMX2061 uses ID 6 for a different
        // pair. Keep the vendor characteristics and access restrictions intact.
        char deviceName[PROPERTY_VALUE_MAX];
        property_get("ro.product.vendor.device", deviceName, "");
        features.monoPortrait = !strcmp(deviceName, "RMX2170") || !strcmp(deviceName, "RMX3081");
    }
    int status = vendorModule->common.methods->open(&vendorModule->common, id, device);
    if (!status) features.install(*device);
    return status;
}

int openLegacy(const hw_module_t*, const char* id, uint32_t version, hw_device_t** device) {
    return vendorModule->open_legacy(&vendorModule->common, id, version, device);
}

camera_module_t loadModule() {
    // CHI also loads this exact path. Use the same instance and pass the
    // original module pointer to both open methods.
    void* handle = dlopen("/vendor/lib64/hw/camera.qcom.so", RTLD_NOW | RTLD_LOCAL);
    if (handle) {
        vendorModule = static_cast<camera_module_t*>(dlsym(handle, HAL_MODULE_INFO_SYM_AS_STR));
    }
    if (!vendorModule || !vendorModule->common.id ||
        strcmp(vendorModule->common.id, CAMERA_HARDWARE_MODULE_ID) != 0 ||
        !vendorModule->common.methods || !vendorModule->common.methods->open ||
        !vendorModule->get_camera_info) {
        const char* error = dlerror();
        __android_log_print(ANDROID_LOG_ERROR, "RealmeCamera", "Invalid camera HAL: %s",
                            error ? error : "invalid module");
        if (handle) dlclose(handle);
        camera_module_t invalid{};
        invalid.common.id = "";  // libhardware checks the ID with strcmp.
        return invalid;
    }
    vendorModule->common.dso = handle;
    camera_module_t module = *vendorModule;
    static hw_module_methods_t methods = {.open = openCamera};
    module.common.methods = &methods;
    if (module.open_legacy) module.open_legacy = openLegacy;
    module.get_camera_info = getCameraInfo;
    if (module.get_vendor_tag_ops) module.get_vendor_tag_ops = getVendorTags;
    return module;
}

}  // namespace

extern "C" {
__attribute__((visibility("default"))) camera_module_t HAL_MODULE_INFO_SYM = loadModule();
}
