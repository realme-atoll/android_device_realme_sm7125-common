// SPDX-License-Identifier: Apache-2.0

package androidx.camera.extensions.impl;

import android.content.Context;
import android.graphics.ImageFormat;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraMetadata;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.CaptureResult;
import android.hardware.camera2.params.SessionConfiguration;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.util.Pair;
import android.util.Range;
import android.util.Rational;
import android.util.Size;

import java.util.ArrayList;
import java.util.Collections;
import java.util.HashSet;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

/**
 * Camera2 and CameraX can query all five Basic Extender pairs by class name.
 * Beauty and Bokeh report unavailable. The vendor portrait pairs require a
 * separate stream layout that this single-camera YUV processor cannot supply.
 */
abstract class BasicExtender implements ExtenderStateListener {
    enum Mode {
        UNSUPPORTED(CameraMetadata.CONTROL_SCENE_MODE_DISABLED),
        // Auto starts with the HDR scene. MeteredPreview can switch it to Night.
        AUTO(CameraMetadata.CONTROL_SCENE_MODE_HDR),
        HDR(CameraMetadata.CONTROL_SCENE_MODE_HDR),
        NIGHT(CameraMetadata.CONTROL_SCENE_MODE_NIGHT);

        final int scene;

        Mode(int scene) {
            this.scene = scene;
        }
    }

    private final Mode mMode;
    private final int mFormat;
    private List<Pair<Integer, Size[]>> mResolutions;
    private CaptureStageImpl mStage;
    private CameraCharacteristics mCharacteristics;
    private String mCameraId;

    BasicExtender(Mode mode, int format) {
        mMode = mode;
        mFormat = format;
    }

    private static boolean contains(int[] values, int target) {
        if (values == null) return false;
        for (int value : values) {
            if (value == target) return true;
        }
        return false;
    }

    private static void addSizes(Set<Size> sizes, Size[] entries) {
        if (entries != null) Collections.addAll(sizes, entries);
    }

    // The processor reads YUV and the framework encodes JPEG at the same size.
    // Their intersection excludes JPEG-only remosaic sizes on QCFA sensors.
    private static Size[] photoSizes(StreamConfigurationMap map) {
        Set<Size> jpeg = new LinkedHashSet<>();
        addSizes(jpeg, map.getOutputSizes(ImageFormat.JPEG));
        Set<Size> yuv = new HashSet<>();
        addSizes(yuv, map.getOutputSizes(ImageFormat.YUV_420_888));
        jpeg.retainAll(yuv);
        return jpeg.toArray(new Size[0]);
    }

    public final boolean isExtensionAvailable(String cameraId, CameraCharacteristics c) {
        if (mMode == Mode.UNSUPPORTED || c == null) return false;
        int[] caps = c.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES);
        if (!contains(caps, CameraMetadata.REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE)
                || contains(caps, CameraMetadata.REQUEST_AVAILABLE_CAPABILITIES_SYSTEM_CAMERA)
                || !contains(c.get(CameraCharacteristics.CONTROL_AVAILABLE_MODES),
                        CameraMetadata.CONTROL_MODE_USE_SCENE_MODE)
                || !contains(c.get(CameraCharacteristics.CONTROL_AVAILABLE_SCENE_MODES),
                        mMode.scene)
                || !contains(c.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_MODES),
                        CameraMetadata.CONTROL_AE_MODE_ON)) {
            return false;
        }
        StreamConfigurationMap map = c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
        if (map == null || !map.isOutputSupportedFor(ImageFormat.PRIVATE)) return false;
        if (!contains(caps, CameraMetadata.REQUEST_AVAILABLE_CAPABILITIES_BURST_CAPTURE)
                || photoSizes(map).length == 0) return false;

        if (mMode != Mode.NIGHT) {
            // Both HDR and Auto need metering results and manual sensor controls
            // to bracket the exposure measured on this lens.
            List<CaptureResult.Key<?>> results = c.getAvailableCaptureResultKeys();
            List<CaptureRequest.Key<?>> requests = c.getAvailableCaptureRequestKeys();
            if (!contains(caps, CameraMetadata.REQUEST_AVAILABLE_CAPABILITIES_MANUAL_SENSOR)
                    || !contains(c.get(CameraCharacteristics.CONTROL_AVAILABLE_MODES),
                            CameraMetadata.CONTROL_MODE_AUTO)
                    || !contains(c.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_MODES),
                            CameraMetadata.CONTROL_AE_MODE_OFF)
                    || c.get(CameraCharacteristics.SENSOR_INFO_EXPOSURE_TIME_RANGE) == null
                    || c.get(CameraCharacteristics.SENSOR_INFO_SENSITIVITY_RANGE) == null
                    || !results.contains(CaptureResult.SENSOR_EXPOSURE_TIME)
                    || !results.contains(CaptureResult.SENSOR_SENSITIVITY)
                    || !requests.contains(CaptureRequest.SENSOR_EXPOSURE_TIME)
                    || !requests.contains(CaptureRequest.SENSOR_SENSITIVITY)) return false;
        }
        // Distinct compensated requests are required for Night and for the
        // early HDR shutter fallback before preview metering is available.
        Range<Integer> range = c.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE);
        Rational step = c.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_STEP);
        return (mMode != Mode.AUTO || contains(
                        c.get(CameraCharacteristics.CONTROL_AVAILABLE_SCENE_MODES), Mode.NIGHT.scene))
                && c.getAvailableCaptureRequestKeys().contains(
                        CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION)
                && range != null && range.getUpper() >= 2
                && (mMode == Mode.NIGHT || range.getLower() < 0) && step != null
                && step.floatValue() > 0 && step.floatValue() <= 0.5f;
    }

    public final void init(String cameraId, CameraCharacteristics c) {
        if (!isExtensionAvailable(cameraId, c)) {
            onDeInit();
            return;
        }
        mCameraId = cameraId;
        mCharacteristics = c;
        StreamConfigurationMap map = c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
        Size[] sizes = mFormat == ImageFormat.PRIVATE
                ? map.getOutputSizes(mFormat) : photoSizes(map);
        mResolutions = Collections.singletonList(Pair.create(mFormat, sizes));
        mStage = new SceneStage(c, mMode.scene);
    }

    public final List<Pair<Integer, Size[]>> getSupportedResolutions() {
        return mResolutions;
    }

    final Mode mode() { return mMode; }

    final String cameraId() {
        return mCameraId;
    }

    final CameraCharacteristics characteristics() {
        return mCharacteristics;
    }

    final CaptureStageImpl stage() {
        return mStage;
    }

    @Override
    public void onInit(String cameraId, CameraCharacteristics c, Context context) {
        init(cameraId, c);
    }

    @Override
    public void onDeInit() {
        mCameraId = null;
        mCharacteristics = null;
        mStage = null;
        mResolutions = null;
    }

    @Override
    public final int onSessionType() {
        return SessionConfiguration.SESSION_REGULAR;
    }

    @Override
    public final CaptureStageImpl onPresetSession() { return null; }

    @Override
    public final CaptureStageImpl onEnableSession() { return null; }

    @Override
    public final CaptureStageImpl onDisableSession() { return null; }

    static class Preview extends BasicExtender implements PreviewExtenderImpl {
        Preview(Mode mode) {
            super(mode, ImageFormat.PRIVATE);
        }

        @Override
        public CaptureStageImpl getCaptureStage() { return stage(); }

        @Override
        public ProcessorType getProcessorType() { return ProcessorType.PROCESSOR_TYPE_NONE; }

        @Override
        public ProcessorImpl getProcessor() { return null; }
    }

    static class ImageCapture extends BasicExtender implements ImageCaptureExtenderImpl {
        ImageCapture(Mode mode) {
            super(mode, ImageFormat.YUV_420_888);
        }

        @Override
        public List<CaptureStageImpl> getCaptureStages() {
            CaptureStageImpl capture = stage();
            return capture == null ? Collections.emptyList() : Collections.singletonList(capture);
        }

        @Override
        public int getMaxCaptureStage() { return 1; }

        @Override
        public CaptureProcessorImpl getCaptureProcessor() { return null; }

        @Override
        public List<CaptureRequest.Key> getAvailableCaptureRequestKeys() {
            CameraCharacteristics c = characteristics();
            if (c == null) return Collections.emptyList();
            List<CaptureRequest.Key> keys = new ArrayList<>(List.of(
                    CaptureRequest.CONTROL_ZOOM_RATIO, CaptureRequest.SCALER_CROP_REGION,
                    CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_TRIGGER,
                    CaptureRequest.CONTROL_AF_REGIONS, CaptureRequest.CONTROL_AE_REGIONS,
                    CaptureRequest.JPEG_ORIENTATION, CaptureRequest.JPEG_QUALITY));
            // The burst owns AE compensation. Client overrides can collapse its stages.
            keys.retainAll(c.getAvailableCaptureRequestKeys());
            return keys;
        }

        @Override
        public List<CaptureResult.Key> getAvailableCaptureResultKeys() {
            CameraCharacteristics c = characteristics();
            if (c == null) return Collections.emptyList();
            List<CaptureResult.Key> keys = new ArrayList<>(List.of(
                    CaptureResult.CONTROL_ZOOM_RATIO, CaptureResult.SCALER_CROP_REGION,
                    CaptureResult.CONTROL_AF_MODE, CaptureResult.CONTROL_AF_STATE,
                    CaptureResult.CONTROL_AE_STATE, CaptureResult.CONTROL_AE_EXPOSURE_COMPENSATION,
                    CaptureResult.SENSOR_TIMESTAMP, CaptureResult.SENSOR_EXPOSURE_TIME,
                    CaptureResult.SENSOR_SENSITIVITY, CaptureResult.JPEG_ORIENTATION,
                    CaptureResult.JPEG_QUALITY));
            keys.retainAll(c.getAvailableCaptureResultKeys());
            return keys;
        }

        @Override
        public Range<Long> getEstimatedCaptureLatencyRange(Size size) { return null; }

        @Override
        public boolean isCaptureProcessProgressAvailable() { return false; }

        @Override
        public boolean isPostviewAvailable() { return false; }

        @Override
        public List<Pair<Integer, Size[]>> getSupportedPostviewResolutions(Size size) {
            return Collections.emptyList();
        }

        @Override
        public Pair<Long, Long> getRealtimeCaptureLatency() { return null; }
    }
}
