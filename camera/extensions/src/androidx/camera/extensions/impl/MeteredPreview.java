// SPDX-License-Identifier: Apache-2.0

package androidx.camera.extensions.impl;

import android.content.Context;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CaptureResult;
import android.hardware.camera2.TotalCaptureResult;
import android.util.Size;
import android.view.Surface;

import java.util.concurrent.ConcurrentHashMap;

/** Read preview exposure metadata for HDR brackets and Auto's Night decision. */
abstract class MeteredPreview extends BasicExtender.Preview
        implements RequestUpdateProcessorImpl {
    // Android instantiates preview and still extenders separately. Share only
    // the meter for the open camera, never a frame, camera or client context.
    private static final ConcurrentHashMap<String, Meter> sMeters = new ConcurrentHashMap<>();
    private Meter mMeter = new Meter();

    MeteredPreview(Mode mode) {
        super(mode);
    }

    static final class Meter {
        // Use exposure time scaled to ISO 100. Enter around 1/30 s at ISO 800.
        // Require two stops more light to leave Night, and ignore transients.
        private static final long ENTER_NS = 1_000_000_000L * 8 / 30;
        private static final long EXIT_NS = ENTER_NS / 4;
        private static final int STABLE_FRAMES = 8;

        private volatile boolean mNight;
        private volatile Exposure mExposure;
        private int mPending;

        boolean update(long exposureNs, int iso) {
            if (exposureNs <= 0 || iso <= 0) return false;
            double scaled = exposureNs * (iso / 100.0);
            if (mNight ? scaled > EXIT_NS : scaled < ENTER_NS) {
                mPending = 0;
                return false;
            }
            if (++mPending < STABLE_FRAMES) return false;
            mPending = 0;
            mNight = !mNight;
            return true;
        }
    }

    @Override
    public void onInit(String cameraId, CameraCharacteristics c, Context context) {
        removeMeter();
        super.onInit(cameraId, c, context);
        mMeter = new Meter();
        if (characteristics() != null) sMeters.put(cameraId, mMeter);
    }

    @Override
    public void onDeInit() {
        removeMeter();
        super.onDeInit();
    }

    private void removeMeter() {
        String id = cameraId();
        if (id != null) sMeters.remove(id, mMeter);
    }

    static final class Exposure {
        final long timeNs;
        final int iso;

        Exposure(long timeNs, int iso) {
            this.timeNs = timeNs;
            this.iso = iso;
        }
    }

    static boolean useNight(String id) {
        Meter meter = sMeters.get(id);
        return meter != null && meter.mNight;
    }

    static Exposure exposure(String id) {
        Meter meter = sMeters.get(id);
        return meter == null ? null : meter.mExposure;
    }

    @Override
    public CaptureStageImpl getCaptureStage() {
        CameraCharacteristics c = characteristics();
        return c != null && mMeter.mNight ? new SceneStage(c, Mode.NIGHT.scene) : stage();
    }

    @Override
    public ProcessorType getProcessorType() {
        return ProcessorType.PROCESSOR_TYPE_REQUEST_UPDATE_ONLY;
    }

    @Override
    public ProcessorImpl getProcessor() { return this; }

    @Override
    public CaptureStageImpl process(TotalCaptureResult result) {
        if (result == null || characteristics() == null) return null;
        Long ns = result.get(CaptureResult.SENSOR_EXPOSURE_TIME);
        Integer iso = result.get(CaptureResult.SENSOR_SENSITIVITY);
        if (ns == null || iso == null || ns <= 0 || iso <= 0) return null;
        mMeter.mExposure = new Exposure(ns, iso);
        return mode() == Mode.AUTO && mMeter.update(ns, iso) ? getCaptureStage() : null;
    }

    // The request processor receives metadata only.
    @Override
    public void onOutputSurface(Surface surface, int format) {}

    @Override
    public void onImageFormatUpdate(int format) {}

    @Override
    public void onResolutionUpdate(Size size) {}
}
