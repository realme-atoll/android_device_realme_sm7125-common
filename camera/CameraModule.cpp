// SPDX-License-Identifier: Apache-2.0

#include <android/log.h>
#include <cutils/properties.h>
#include <dlfcn.h>
#include <hardware/camera_common.h>
#include <system/camera_metadata.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

namespace {

camera_module_t* vendorModule;

// Logical IDs in the three ODM CameraHWConfiguration.config files. On the
// 7 Pro and 8 Pro ID 3 is a depth sensor and ID 5 is a portrait composite.
enum LensId {
    kMain = 0,
    kFront = 1,
    kUltrawide = 2,
    kTelephoto = 3,
    kMacro = 4,
    kFrontUltrawide = 5,
};

constexpr int32_t kFilmFps = 24;
constexpr int32_t kVideoFps = 60;
constexpr int32_t kHighSpeedFps = 120;
constexpr int64_t kVideoFrameNs = 1'000'000'000LL / kVideoFps;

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

// Camera2 high-speed entries contain width, height, min FPS, max FPS and
// batch size. Require a fixed sensor mode for the exact recording size.
bool hasFastMode(const camera_metadata_ro_entry_t& modes, int64_t width, int64_t height) {
    constexpr size_t kModeFields = 5;
    if (modes.type != TYPE_INT32 || modes.count % kModeFields != 0) return false;
    for (size_t i = 0; i < modes.count; i += kModeFields) {
        const int32_t* mode = modes.data.i32 + i;
        if (mode[0] == width && mode[1] == height && mode[2] == kHighSpeedFps &&
            mode[3] == kHighSpeedFps) {
            return true;
        }
    }
    return false;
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

    // CamX can select 60 fps in a regular video session on the main and
    // front sensors. Require a fixed 120 fps mode on this particular HAL.
    // Keep 120/240 fps in the constrained high-speed table only.
    camera_metadata_ro_entry_t modes{};
    const bool fast = (id == kMain || id == kFront) &&
            has(ANDROID_REQUEST_AVAILABLE_CAPABILITIES_CONSTRAINED_HIGH_SPEED_VIDEO) &&
            !find_camera_metadata_ro_entry(
                    source, ANDROID_CONTROL_AVAILABLE_HIGH_SPEED_VIDEO_CONFIGURATIONS, &modes) &&
            hasFastMode(modes, 1920, 1080);

    // Preserve the HAL's range table. Add a fixed 24 fps range when an existing
    // range spans 24 fps, and a fixed 60 fps range on sensors that support
    // 120 fps so CameraX/Aperture exposes normal 24/30/60 video recording.
    // Also expose fixed high-speed FPS as a normal AE range so any app can
    // request 120 fps video without app modification or constrained sessions.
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
        // Expose fixed high-speed FPS as a normal AE range so any Camera2/CameraX
        // app (including stock Aperture and Play Store apps) can request high FPS
        // video without using constrained high-speed sessions or modifying app code.
        if (fast) rates.insert(rates.end(), {kHighSpeedFps, kHighSpeedFps});
        changeRates = rates.size() != ranges.count;
    }
    const bool changeCaps = caps.size() != entry.count;

    // clone_camera_metadata leaves no room for additional FPS pairs.
    const size_t extra = rates.size() > ranges.count ?
            (rates.size() - ranges.count) * sizeof(int32_t) : 0;
    // HDR scene modes, dynamic-range profiles, stream sizes, and constrained
    // high-speed combinations remain exactly as reported by the vendor HAL.
    Metadata copy(allocate_camera_metadata(get_camera_metadata_entry_count(source),
                                           get_camera_metadata_data_count(source) + extra));
    if (!copy || append_camera_metadata(copy.get(), source) ||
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
                stream[1] <= 1920 && stream[2] <= 1080 &&
                hasFastMode(modes, stream[1], stream[2]) && stream[3] > kVideoFrameNs) {
                stream[3] = kVideoFrameNs;
            }
        }
    }

    return copy;
}

int getCameraInfo(int id, camera_info_t* info) {
    int status = vendorModule->get_camera_info(id, info);
    if (status != 0 || !info || !info->static_camera_characteristics) {
        return status;
    }

    // The framework holds this pointer for the lifetime of the module. CamX
    // retains its own unmodified metadata for session and stream configuration.
    struct CachedInfo {
        std::once_flag once;
        Metadata copy;
    };
    static std::array<CachedInfo, kFrontUltrawide + 1> cache;
    if (id < 0 || static_cast<size_t>(id) >= cache.size()) return status;
    auto& cached = cache[id];
    std::call_once(cached.once, [&] {
        char device[PROPERTY_VALUE_MAX];
        property_get("ro.product.vendor.device", device, "");
        if (isPublicLens(device, id)) {
            cached.copy = publicCharacteristics(info->static_camera_characteristics, id);
        }
    });
    if (cached.copy) info->static_camera_characteristics = cached.copy.get();
    return status;
}

int openCamera(const hw_module_t*, const char* id, hw_device_t** device) {
    return vendorModule->common.methods->open(&vendorModule->common, id, device);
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
    return module;
}

}  // namespace

extern "C" {
__attribute__((visibility("default"))) camera_module_t HAL_MODULE_INFO_SYM = loadModule();
}
