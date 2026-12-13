/*
 * Copyright (C) 2026 The LineageOS Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

package org.aospextended.device.display;

import android.content.Context;
import org.aospextended.device.util.Utils;

public class DcDimmingSettings {

    public static final String NODE = "/sys/kernel/oppo_display/dimlayer_bl_en";
    public static final String KEY = "dc_dimming_enable";

    public static boolean isSupported() {
        return Utils.fileWritable(NODE);
    }

    public static boolean isEnabled(Context context) {
        return Utils.isSysfsEnabled(context, NODE, KEY, false);
    }

    public static void setEnabled(boolean enabled) {
        Utils.writeLine(NODE, enabled ? "1" : "0");
    }

    public static void setEnabled(Context context, boolean enabled) {
        setEnabled(enabled);
        Utils.getSharedPreferences(context).edit().putBoolean(KEY, enabled).apply();
        try {
            android.service.quicksettings.TileService.requestListeningState(
                    context, new android.content.ComponentName(context, DcDimmingTileService.class));
        } catch (Exception ignored) {}
    }

    public static void restore(Context context) {
        if (!isSupported()) {
            return;
        }
        if (Utils.getBooleanPref(context, KEY, false)) {
            setEnabled(true);
        }
    }
}
