// SPDX-License-Identifier: Apache-2.0

package androidx.camera.extensions.impl;

import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CaptureRequest;
import android.util.Pair;

import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

/** Use scene controls for preview and stills, or manual exposure for HDR brackets. */
final class SceneStage implements CaptureStageImpl {
    private final List<Pair<CaptureRequest.Key, Object>> mParameters;
    private final int mId;

    SceneStage(CameraCharacteristics c, int scene) {
        this(c, scene, 0, null);
    }

    SceneStage(CameraCharacteristics c, int scene, int id, Integer compensation) {
        mId = id;
        List<Pair<CaptureRequest.Key, Object>> parameters = new ArrayList<>();
        parameters.add(Pair.create(CaptureRequest.CONTROL_MODE,
                CaptureRequest.CONTROL_MODE_USE_SCENE_MODE));
        parameters.add(Pair.create(CaptureRequest.CONTROL_SCENE_MODE, scene));
        parameters.add(Pair.create(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_ON));
        if (compensation != null) {
            parameters.add(Pair.create(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION,
                    compensation));
        }
        mParameters = finish(c, parameters);
    }

    SceneStage(CameraCharacteristics c, int id, MeteredPreview.Exposure exposure) {
        mId = id;
        List<Pair<CaptureRequest.Key, Object>> parameters = new ArrayList<>();
        // Scene modes can force AE back on and discard the bracket. Keep
        // autofocus and white balance automatic, and take ownership only of AE.
        parameters.add(Pair.create(CaptureRequest.CONTROL_MODE, CaptureRequest.CONTROL_MODE_AUTO));
        parameters.add(Pair.create(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_OFF));
        parameters.add(Pair.create(CaptureRequest.SENSOR_EXPOSURE_TIME, exposure.timeNs));
        parameters.add(Pair.create(CaptureRequest.SENSOR_SENSITIVITY, exposure.iso));
        mParameters = finish(c, parameters);
    }

    private static List<Pair<CaptureRequest.Key, Object>> finish(CameraCharacteristics c,
            List<Pair<CaptureRequest.Key, Object>> parameters) {
        parameters.add(Pair.create(CaptureRequest.FLASH_MODE, CaptureRequest.FLASH_MODE_OFF));
        if (c.getAvailableCaptureRequestKeys().contains(CaptureRequest.CONTROL_ENABLE_ZSL)) {
            parameters.add(Pair.create(CaptureRequest.CONTROL_ENABLE_ZSL, false));
        }
        return Collections.unmodifiableList(parameters);
    }

    @Override
    public int getId() { return mId; }

    @Override
    public List<Pair<CaptureRequest.Key, Object>> getParameters() { return mParameters; }
}
