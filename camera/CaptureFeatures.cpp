// SPDX-License-Identifier: Apache-2.0

#include "CaptureFeatures.h"

#include <hardware/camera3.h>
#include <hardware/gralloc.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

namespace realme {
namespace {

// Tag numbers vary between CamX versions. Cache only the resolved IDs.
struct VendorTags {
    uint32_t quadCfa = 0;
    uint32_t dimension = 0;
    uint32_t sensorModes = 0;
    uint32_t feature = 0;
    uint32_t autoHdr = 0;
    uint32_t night = 0;

    explicit VendorTags(const vendor_tag_ops_t& ops) {
        if (!ops.get_tag_count || !ops.get_all_tags || !ops.get_section_name ||
            !ops.get_tag_name || !ops.get_tag_type) return;
        int count = ops.get_tag_count(&ops);
        if (count <= 0) return;
        std::vector<uint32_t> tags(count);
        ops.get_all_tags(&ops, tags.data());
        for (uint32_t tag : tags) {
            const char* section = ops.get_section_name(&ops, tag);
            const char* name = ops.get_tag_name(&ops, tag);
            if (!section || !name) continue;
            const int type = ops.get_tag_type(&ops, tag);
            if (!strcmp(section, "com.oplus")) {
                if (type == TYPE_INT32 && !strcmp(name, "aps.feature.type")) feature = tag;
                if (type == TYPE_INT32 && !strcmp(name, "auto.hdr.enable")) autoHdr = tag;
                if (type == TYPE_INT32 && !strcmp(name, "ainight.mode")) night = tag;
            } else if (!strcmp(section, "org.codeaurora.qcamera3.quadra_cfa")) {
                if (type == TYPE_BYTE && !strcmp(name, "is_qcfa_sensor")) quadCfa = tag;
                if (type == TYPE_INT32 && !strcmp(name, "qcfa_dimension")) dimension = tag;
            } else if (!strcmp(section, "org.quic.camera2.sensormode.info") &&
                       type == TYPE_INT32 && !strcmp(name, "SensorModeTable")) {
                sensorModes = tag;
            }
        }
    }
};

std::atomic<const VendorTags*> vendorTags{nullptr};

int byteValue(const camera_metadata_t* metadata, uint32_t tag) {
    camera_metadata_ro_entry_t entry;
    if (tag && !find_camera_metadata_ro_entry(metadata, tag, &entry) &&
        entry.type == TYPE_BYTE && entry.count == 1) {
        return entry.data.u8[0];
    }
    return -1;
}

Size readSize(const camera_metadata_t* metadata, uint32_t tag) {
    camera_metadata_ro_entry_t entry;
    if (tag && !find_camera_metadata_ro_entry(metadata, tag, &entry) &&
        entry.type == TYPE_INT32 && entry.count == 2) {
        return {entry.data.i32[0], entry.data.i32[1]};
    }
    return {};
}

// CamX reports [mode count, fields per mode, width, height, FPS, ...].
// Select the largest reported mode at most half the full width and height.
// This accommodates 3x3 HM2 binning and 2x2 modes with extra edge pixels.
bool readModes(const camera_metadata_t* metadata, uint32_t sensorModesTag, Size peak,
               Size* binned, int32_t* binnedFps) {
    camera_metadata_ro_entry_t entry;
    if (!sensorModesTag || find_camera_metadata_ro_entry(metadata, sensorModesTag, &entry) ||
        entry.type != TYPE_INT32 || entry.count < 5) return false;
    const int32_t* data = entry.data.i32;
    if (data[0] <= 0 || data[1] != 3 || entry.count != 2 + 3ULL * data[0]) return false;

    bool found = false;
    for (size_t i = 2; i < entry.count; i += 3) {
        int32_t w = data[i], h = data[i + 1];
        if (w <= 0 || h <= 0 || data[i + 2] <= 0) continue;
        found |= peak.matches(w, h);
        if (w <= peak.width / 2 && h <= peak.height / 2 &&
            w >= binned->width && h >= binned->height) {
            if (!binned->matches(w, h)) *binnedFps = 0;
            *binned = {w, h};
            *binnedFps = std::max(*binnedFps, data[i + 2]);
        }
    }
    return found;
}

// Each remosaic output needs a vendor JPEG stream with both duration entries.
// Never create a mode by adding a size to the public stream list.
bool hasJpeg(const camera_metadata_t* metadata, Size size, uint32_t tag) {
    camera_metadata_ro_entry_t entry;
    if (find_camera_metadata_ro_entry(metadata, tag, &entry) || entry.count % 4) return false;
    for (size_t i = 0; i < entry.count; i += 4) {
        if (entry.type == TYPE_INT32) {
            const auto* row = entry.data.i32 + i;
            if (row[0] == HAL_PIXEL_FORMAT_BLOB && size.matches(row[1], row[2]) &&
                row[3] == ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT) return true;
        } else if (entry.type == TYPE_INT64) {
            const auto* row = entry.data.i64 + i;
            if (row[0] == HAL_PIXEL_FORMAT_BLOB && size.matches(row[1], row[2]) && row[3] > 0) {
                return true;
            }
        }
    }
    return false;
}

bool hasTimedJpeg(const camera_metadata_t* metadata, Size size) {
    return hasJpeg(metadata, size, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS) &&
           hasJpeg(metadata, size, ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS) &&
           hasJpeg(metadata, size, ANDROID_SCALER_AVAILABLE_STALL_DURATIONS);
}

// DngCreator accepts a RAW_SENSOR buffer only at the pixel array or the
// pre-correction size. CamX reports the remosaic dimensions for both even
// when RAW is exclusively binned. Keep crop/AF in the HAL's active coordinate
// space and describe the pre-correction buffer in its own sample units.
void fixRawGeometry(camera_metadata_t* metadata, Size normal, Size peak) {
    camera_metadata_entry_t rect;
    if (find_camera_metadata_entry(metadata, ANDROID_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE,
                                   &rect) || rect.type != TYPE_INT32 || rect.count != 4 ||
        rect.data.i32[0] || rect.data.i32[1] ||
        !peak.matches(rect.data.i32[2], rect.data.i32[3])) return;

    camera_metadata_ro_entry_t streams;
    if (find_camera_metadata_ro_entry(metadata, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
                                      &streams) || streams.type != TYPE_INT32 ||
        streams.count % 4) return;
    bool binnedRaw = false;
    for (size_t i = 0; i < streams.count; i += 4) {
        const auto* row = streams.data.i32 + i;
        if (row[0] != HAL_PIXEL_FORMAT_RAW16 ||
            row[3] != ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT) continue;
        if (!normal.matches(row[1], row[2])) return;
        binnedRaw = true;
    }
    if (binnedRaw) {
        rect.data.i32[2] = normal.width;
        rect.data.i32[3] = normal.height;
    }
}

// CamX can assign its 15 fps large-still limit to binned streams as well.
// Require both the sensor mode and the corresponding RAW stream to reach
// 30 fps. Paired YUV/JPEG outputs then use a conservative 24 fps readout
// (26-30 fps measured on IMX682). JPEG stall and video timings are separate.
void fixBinnedDurations(camera_metadata_t* metadata, Size binned, int32_t binnedFps) {
    constexpr int32_t kReadoutFps = 30;
    constexpr int64_t kSecondNs = 1'000'000'000LL;
    constexpr int64_t kLargeStillNs = kSecondNs / 15;
    constexpr int64_t kBinnedNs = kSecondNs / 24;
    camera_metadata_entry_t durations;
    if (binnedFps < kReadoutFps ||
        find_camera_metadata_entry(metadata, ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS,
                                   &durations) || durations.type != TYPE_INT64 ||
        durations.count % 4) return;

    auto* rows = durations.data.i64;
    bool fastRaw = false;
    for (size_t i = 0; i < durations.count; i += 4) {
        if (rows[i] == HAL_PIXEL_FORMAT_RAW16 && binned.matches(rows[i + 1], rows[i + 2]) &&
            rows[i + 3] > 0 && rows[i + 3] <= kSecondNs / kReadoutFps) {
            fastRaw = true;
            break;
        }
    }
    if (!fastRaw) return;

    for (size_t i = 0; i < durations.count; i += 4) {
        auto* yuv = rows + i;
        if (yuv[0] != HAL_PIXEL_FORMAT_YCbCr_420_888 || yuv[3] != kLargeStillNs ||
            yuv[1] <= 0 || yuv[2] <= 0 || yuv[1] > binned.width || yuv[2] > binned.height) {
            continue;
        }
        for (size_t j = 0; j < durations.count; j += 4) {
            auto* jpeg = rows + j;
            if (jpeg[0] == HAL_PIXEL_FORMAT_BLOB && jpeg[1] == yuv[1] && jpeg[2] == yuv[2] &&
                jpeg[3] == kLargeStillNs) {
                yuv[3] = jpeg[3] = kBinnedNs;
                break;
            }
        }
    }
}

// The stream map and both timing tables use four fields per entry. Keep the
// ordinary binned size as the reprocessing limit, even when CamX moves the input
// stream to the full sensor size. Only still JPEG has a remosaic path.
template <typename T>
bool filterTable(camera_metadata_t* metadata, uint32_t tag, const CaptureFeatures& features) {
    const Size normal = features.binned;
    camera_metadata_entry_t entry;
    if (find_camera_metadata_entry(metadata, tag, &entry) || entry.count % 4 != 0) return false;
    T* data;
    if constexpr (std::is_same_v<T, int32_t>) {
        if (entry.type != TYPE_INT32) return false;
        data = entry.data.i32;
    } else {
        if (entry.type != TYPE_INT64) return false;
        data = entry.data.i64;
    }

    std::vector<T> kept;
    kept.reserve(entry.count);
    for (size_t i = 0; i < entry.count; i += 4) {
        const T format = data[i], width = data[i + 1], height = data[i + 2], value = data[i + 3];
        if (width <= normal.width && height <= normal.height) {
            kept.insert(kept.end(), data + i, data + i + 4);
        } else if (tag == ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS &&
                   value == ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_INPUT) {
            // Reprocessing requires a matching output of the same format.
            bool output = false;
            bool input = false;
            for (size_t j = 0; j < entry.count; j += 4) {
                if (data[j] != format || !normal.matches(data[j + 1], data[j + 2])) continue;
                output |= data[j + 3] == ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT;
                input |= data[j + 3] == ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_INPUT;
            }
            if (output && !input) {
                kept.insert(kept.end(), {format, normal.width, normal.height, value});
            }
        } else if (format == HAL_PIXEL_FORMAT_BLOB && features.needsRemosaic(width, height) &&
                   hasTimedJpeg(metadata, {static_cast<int32_t>(width), static_cast<int32_t>(height)})) {
            kept.insert(kept.end(), data + i, data + i + 4);
        }
    }
    return !kept.empty() &&
           update_camera_metadata_entry(metadata, entry.index, kept.data(), kept.size(), nullptr) == 0;
}

using Metadata = std::unique_ptr<camera_metadata_t, decltype(&free_camera_metadata)>;

// Select a scene only for live photo requests with automatic exposure and flash off.
// processRequest checks whether the client already set the vendor controls.
uint32_t sceneControl(const camera_metadata_t* settings, const CaptureFeatures& features) {
    const int intent = byteValue(settings, ANDROID_CONTROL_CAPTURE_INTENT);
    if ((intent != ANDROID_CONTROL_CAPTURE_INTENT_PREVIEW &&
         intent != ANDROID_CONTROL_CAPTURE_INTENT_STILL_CAPTURE &&
         intent != ANDROID_CONTROL_CAPTURE_INTENT_ZERO_SHUTTER_LAG) ||
        byteValue(settings, ANDROID_CONTROL_MODE) != ANDROID_CONTROL_MODE_USE_SCENE_MODE ||
        byteValue(settings, ANDROID_CONTROL_AE_MODE) != ANDROID_CONTROL_AE_MODE_ON ||
        byteValue(settings, ANDROID_FLASH_MODE) != ANDROID_FLASH_MODE_OFF) {
        return 0;
    }

    switch (byteValue(settings, ANDROID_CONTROL_SCENE_MODE)) {
        case ANDROID_CONTROL_SCENE_MODE_HDR:
            return features.autoHdrTag;
        case ANDROID_CONTROL_SCENE_MODE_NIGHT:
            return features.nightTag;
        default:
            return 0;
    }
}

bool hasControl(const camera_metadata_t* settings, uint32_t tag) {
    camera_metadata_ro_entry_t entry;
    return tag && !find_camera_metadata_ro_entry(settings, tag, &entry);
}

int setControl(camera_metadata_t* settings, uint32_t tag, int32_t value) {
    camera_metadata_entry_t entry;
    if (!find_camera_metadata_entry(settings, tag, &entry)) {
        return update_camera_metadata_entry(settings, entry.index, &value, 1, nullptr);
    }
    return add_camera_metadata_entry(settings, tag, &value, 1);
}

// The vendor device and callback pointers stay intact. Each open gets a
// private operations table and its own state for repeating HAL3 requests.
struct CaptureOps : camera3_device_ops_t {
    camera3_device_ops_t* original;
    decltype(hw_device_t::close) originalClose;
    CaptureFeatures features;
    bool remosaicSession = false;
    bool reprocessSession = false;
    bool previousRemosaic = false;
    bool previousInput = false;
    uint32_t activeSceneTag = 0;
    Metadata previous{nullptr, free_camera_metadata};

    CaptureOps(camera3_device_t* camera, CaptureFeatures options)
        : camera3_device_ops_t(*camera->ops), original(camera->ops),
          originalClose(camera->common.close), features(options) {
        configure_streams = features.monoPortrait ? configurePortrait : configure;
        if (!features.monoPortrait) process_capture_request = process;
        camera->ops = this;
        camera->common.close = closeDevice;
    }

    static int closeDevice(hw_device_t* device) {
        auto* camera = reinterpret_cast<camera3_device_t*>(device);
        auto* ops = static_cast<CaptureOps*>(camera->ops);
        camera->ops = ops->original;
        device->close = ops->originalClose;
        delete ops;
        return device->close(device);
    }

    bool isRemosaicJpeg(const camera3_stream_t* stream) const {
        return stream && stream->format == HAL_PIXEL_FORMAT_BLOB &&
               features.needsRemosaic(stream->width, stream->height);
    }

    static int configurePortrait(const camera3_device_t* camera,
                                 camera3_stream_configuration_t* config) {
        // RMX2170 CHI crashes in UsecaseMultiCamera::Initialize with one PRIVATE
        // preview and two YUV still outputs in Oplus portrait mode. A working
        // paired session supplies both previews. Reject only the known bad layout.
        constexpr uint32_t kOplusPortrait = 0x8011;
        if (!config || !config->streams || !config->num_streams) return -EINVAL;
        if (config->operation_mode == kOplusPortrait && config->num_streams == 3) {
            unsigned previews = 0, stills = 0;
            for (uint32_t i = 0; i < config->num_streams; ++i) {
                const auto* stream = config->streams[i];
                if (!stream) return -EINVAL;
                if (stream->stream_type != CAMERA3_STREAM_OUTPUT) continue;
                const bool texture = stream->usage & GRALLOC_USAGE_HW_TEXTURE;
                previews += texture && stream->format == HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED;
                stills += !texture && stream->format == HAL_PIXEL_FORMAT_YCbCr_420_888;
            }
            if (previews == 1 && stills == 2) return -EINVAL;
        }
        auto* ops = static_cast<CaptureOps*>(camera->ops);
        return ops->original->configure_streams(camera, config);
    }

    static int configure(const camera3_device_t* camera, camera3_stream_configuration_t* config) {
        auto* ops = static_cast<CaptureOps*>(camera->ops);
        if (!config || !config->streams || !config->num_streams) return -EINVAL;
        bool remosaicSession = false;
        bool reprocessSession = false;
        for (uint32_t i = 0; i < config->num_streams; ++i) {
            const auto* stream = config->streams[i];
            if (!stream) return -EINVAL;
            remosaicSession |= ops->isRemosaicJpeg(stream);
            reprocessSession |= stream->stream_type != CAMERA3_STREAM_OUTPUT;
        }
        int status = ops->original->configure_streams(camera, config);
        if (!status) {
            ops->remosaicSession = remosaicSession;
            ops->reprocessSession = reprocessSession;
            ops->previousRemosaic = false;
            ops->previousInput = false;
            ops->previous.reset();
        }
        return status;
    }

    static int process(const camera3_device_t* camera, camera3_capture_request_t* request) {
        auto* ops = static_cast<CaptureOps*>(camera->ops);
        return ops->processRequest(camera, request);
    }

    int processRequest(const camera3_device_t* camera, camera3_capture_request_t* request) {
        if (!request || !request->output_buffers || !request->num_output_buffers) return -EINVAL;
        auto submit = original->process_capture_request;
        bool largeJpeg = false;
        if (remosaicSession) {
            for (uint32_t i = 0; i < request->num_output_buffers; ++i) {
                largeJpeg |= isRemosaicJpeg(request->output_buffers[i].stream);
            }
            // A previously binned ZSL frame cannot recover full sensor detail.
            if (largeJpeg && request->input_buffer) return -EINVAL;
        }

        // Null settings reuse the previous metadata, but the stream list may change.
        // Rebuild from the original settings when switching reprocessing or remosaic.
        const bool input = request->input_buffer != nullptr;
        const bool trackSettings = remosaicSession || reprocessSession;
        if (!request->settings && largeJpeg == previousRemosaic && input == previousInput) {
            return submit(camera, request);
        }
        const auto* source = request->settings ? request->settings : previous.get();
        if (!source) return -EINVAL;
        Metadata saved(nullptr, free_camera_metadata);
        if (trackSettings && request->settings) {
            saved.reset(clone_camera_metadata(source));
            if (!saved) return -ENOMEM;
        }

        // Both controls persist in CamX. Disable only the one we enabled,
        // including when switching directly between Night and HDR. The full
        // sensor remosaic path and reprocessing both bypass scene selection.
        uint32_t sceneTag = largeJpeg || input ? 0 : sceneControl(source, features);
        if (sceneTag && (hasControl(source, features.autoHdrTag) ||
                         hasControl(source, features.nightTag))) {
            sceneTag = 0;
        }
        const bool clearScene = activeSceneTag && activeSceneTag != sceneTag &&
                !hasControl(source, activeSceneTag);
        Metadata settings(nullptr, free_camera_metadata);
        // A client driving APS directly owns its feature selection.
        const bool remosaic = largeJpeg && !hasControl(source, features.featureTag);
        if (remosaic || sceneTag || clearScene) {
            // A single INT32 fits inline in each added metadata entry.
            settings.reset(allocate_camera_metadata(get_camera_metadata_entry_count(source) + 2,
                                                     get_camera_metadata_data_count(source)));
            if (!settings || append_camera_metadata(settings.get(), source)) return -ENOMEM;
            // APS feature 5 requests the full sensor readout before cropping or scaling.
            // A large output buffer alone can still contain an upscaled frame.
            constexpr int32_t kRemosaic = 5;
            if ((remosaic && setControl(settings.get(), features.featureTag, kRemosaic)) ||
                (clearScene && setControl(settings.get(), activeSceneTag, 0)) ||
                (sceneTag && setControl(settings.get(), sceneTag, 1))) {
                return -EINVAL;
            }
        }
        // Preserve the original request on the ordinary preview/video path.
        if (!settings && !trackSettings && !activeSceneTag) return submit(camera, request);
        camera3_capture_request_t copy = *request;
        copy.settings = settings ? settings.get() : source;
        int status = submit(camera, &copy);
        if (!status) {
            activeSceneTag = sceneTag;
            previousRemosaic = largeJpeg;
            previousInput = input;
            if (saved) previous = std::move(saved);
        }
        return status;
    }
};

}  // namespace

void readTags(const vendor_tag_ops_t& ops) {
    static const VendorTags tags(ops);
    vendorTags.store(&tags);
}

bool CaptureFeatures::configure(camera_metadata_t* metadata, bool checkQuadCfa, bool allowNight) {
    const auto* tags = vendorTags.load();
    if (!tags) return true;
    camera_metadata_ro_entry_t scenes;
    if (!find_camera_metadata_ro_entry(metadata, ANDROID_CONTROL_AVAILABLE_SCENE_MODES, &scenes) &&
        scenes.type == TYPE_BYTE && scenes.count) {
        if (std::memchr(scenes.data.u8, ANDROID_CONTROL_SCENE_MODE_HDR, scenes.count)) {
            autoHdrTag = tags->autoHdr;
        }
        if (allowNight && std::memchr(scenes.data.u8, ANDROID_CONTROL_SCENE_MODE_NIGHT,
                                     scenes.count)) {
            nightTag = tags->night;
        }
    }

    if (!checkQuadCfa || byteValue(metadata, tags->quadCfa) != 1) return true;
    const Size peak = readSize(metadata, tags->dimension);
    const Size pixels = readSize(metadata, ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE);
    Size normal;
    int32_t binnedFps = 0;
    const bool hasPeak = peak.valid() &&
            readModes(metadata, tags->sensorModes, peak, &normal, &binnedFps);
    if (!normal.valid()) {
        // On older CamX builds only the binned RAW output may be available.
        camera_metadata_ro_entry_t streams;
        if (find_camera_metadata_ro_entry(metadata, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
                                          &streams) || streams.type != TYPE_INT32 ||
            streams.count % 4) return false;
        for (size_t i = 0; i < streams.count; i += 4) {
            const auto* row = streams.data.i32 + i;
            if (row[0] == HAL_PIXEL_FORMAT_RAW16 && row[1] > normal.width &&
                row[2] > normal.height && !peak.matches(row[1], row[2]) &&
                row[3] == ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT) {
                normal = {row[1], row[2]};
            }
        }
    }
    if (!normal.valid()) return false;
    binned = normal;
    if (tags->feature && hasPeak && pixels.matches(peak.width, peak.height) &&
        hasTimedJpeg(metadata, peak)) {
        full = peak;
        featureTag = tags->feature;
    }

    // Some CamX configurations report a binned active area but use the full
    // coordinate system for crop results, pre-correction and lens calibration.
    // CameraX uses this ratio to calculate the field of view of each lens.
    camera_metadata_entry_t active;
    camera_metadata_ro_entry_t before;
    if (peak.valid() && pixels.matches(peak.width, peak.height) &&
        !find_camera_metadata_entry(metadata, ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, &active) &&
        !find_camera_metadata_ro_entry(metadata, ANDROID_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE,
                                       &before) &&
        active.count == 4 && before.count == 4 && active.type == TYPE_INT32 &&
        before.type == TYPE_INT32 && normal.matches(active.data.i32[2], active.data.i32[3]) &&
        peak.matches(before.data.i32[2], before.data.i32[3])) {
        std::copy_n(before.data.i32, 4, active.data.i32);
    }

    if (full.valid()) fixBinnedDurations(metadata, normal, binnedFps);
    if (!filterTable<int32_t>(metadata, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, *this) ||
        !filterTable<int64_t>(metadata, ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, *this) ||
        !filterTable<int64_t>(metadata, ANDROID_SCALER_AVAILABLE_STALL_DURATIONS, *this)) {
        return false;
    }
    if (hasPeak && pixels.matches(peak.width, peak.height)) fixRawGeometry(metadata, normal, peak);
    return true;
}

void CaptureFeatures::install(hw_device_t* device) const {
    if (!device || (!monoPortrait && !autoHdrTag && !nightTag && !full.valid()) ||
        device->version < CAMERA_DEVICE_API_VERSION_3_2) return;
    auto* camera = reinterpret_cast<camera3_device_t*>(device);
    if (camera->ops && camera->ops->configure_streams &&
        camera->ops->process_capture_request && device->close) {
        new CaptureOps(camera, *this);
    }
}

}  // namespace realme
