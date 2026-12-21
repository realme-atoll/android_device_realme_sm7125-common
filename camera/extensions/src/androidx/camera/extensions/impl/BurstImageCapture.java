// SPDX-License-Identifier: Apache-2.0

package androidx.camera.extensions.impl;

import android.hardware.camera2.CameraCharacteristics;
import android.util.Range;

import java.util.Collections;
import java.util.List;

/** The last stage ID preserves the mode chosen at shutter time as preview metering changes. */
abstract class BurstImageCapture extends BasicExtender.ImageCapture {
    private final BurstProcessor mProcessor = new BurstProcessor(this);

    BurstImageCapture(Mode mode) {
        super(mode);
    }

    @Override
    public List<CaptureStageImpl> getCaptureStages() {
        CameraCharacteristics c = characteristics();
        String id = cameraId();
        if (c == null || id == null) return Collections.emptyList();
        boolean night = mode() == Mode.NIGHT || (mode() == Mode.AUTO && MeteredPreview.useNight(id));
        if (!night) {
            MeteredPreview.Exposure meter = MeteredPreview.exposure(id);
            if (meter != null) return bracket(c, meter);
        }

        // Night asks the HAL for three compensated exposures. At the exposure
        // limit they may be identical. HDR uses compensation only before the
        // first metering result is available for a manual bracket.
        int scene = night ? Mode.NIGHT.scene : Mode.HDR.scene;
        float step = c.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_STEP).floatValue();
        Range<Integer> range = c.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE);
        int high = range.clamp(Math.round(1f / step));
        int second = night ? high / 2 : range.clamp(Math.round(-2f / step));
        return List.of(new SceneStage(c, scene, 0, 0),
                new SceneStage(c, scene, 1, second),
                new SceneStage(c, scene,
                        night ? BurstProcessor.NIGHT_LAST : BurstProcessor.HDR_LAST, high));
    }

    private static List<CaptureStageImpl> bracket(CameraCharacteristics c,
            MeteredPreview.Exposure meter) {
        Range<Long> shutter = c.get(CameraCharacteristics.SENSOR_INFO_EXPOSURE_TIME_RANGE);
        Range<Integer> sensitivity = c.get(CameraCharacteristics.SENSOR_INFO_SENSITIVITY_RANGE);
        int iso = sensitivity.clamp(meter.iso);
        long base = shutter.clamp(meter.timeNs);
        // Preserve the reference frame's sensitivity and aperture. A two-stop
        // shorter exposure protects highlights and one extra stop lifts shadows.
        // At a hardware limit, vary ISO only as far as needed to preserve
        // the requested exposure ratio. The processor checks actual results.
        long shortTime = shutter.clamp(base / 4);
        long longTime = shutter.clamp(base * 2);
        int shortIso = sensitivity.clamp((int) Math.round(iso * (0.25 * base / shortTime)));
        int longIso = sensitivity.clamp((int) Math.round(iso * (2.0 * base / longTime)));
        return List.of(new SceneStage(c, 0, new MeteredPreview.Exposure(base, iso)),
                new SceneStage(c, 1, new MeteredPreview.Exposure(shortTime, shortIso)),
                new SceneStage(c, BurstProcessor.HDR_LAST,
                        new MeteredPreview.Exposure(longTime, longIso)));
    }

    @Override
    public int getMaxCaptureStage() { return BurstProcessor.FRAMES; }

    @Override
    public CaptureProcessorImpl getCaptureProcessor() { return mProcessor; }

    @Override
    public void onDeInit() {
        mProcessor.close();
        super.onDeInit();
    }
}
