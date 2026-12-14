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
import android.content.SharedPreferences;
import android.os.SystemProperties;
import android.provider.Settings;
import android.util.Log;
import android.view.CrossWindowBlurListeners;

import org.aospextended.device.util.Utils;

/**
 * Controls cross-window blur via {@link Settings.Global#DISABLE_WINDOW_BLURS}
 * so RealmeParts stays in sync with each ROM's native blur toggles while
 * defaulting blurs to off once after a clean flash.
 */
public class WindowBlurSettings {

    private static final String TAG = "WindowBlurSettings";

    public static final String KEY = "window_blur_enable";
    private static final String PREF_DEFAULT_APPLIED = "window_blur_default_applied";

    public static boolean isSupported() {
        return CrossWindowBlurListeners.CROSS_WINDOW_BLUR_SUPPORTED;
    }

    public static boolean isEnabled(Context context) {
        if (context == null || !isSupported()) {
            return false;
        }
        int defDisabled = SystemProperties.getBoolean("ro.custom.blur.enable", true) ? 0 : 1;
        return Settings.Global.getInt(context.getContentResolver(),
                Settings.Global.DISABLE_WINDOW_BLURS, defDisabled) == 0;
    }

    public static boolean setEnabled(Context context, boolean enabled) {
        if (context == null || !isSupported()) {
            return false;
        }
        try {
            return Settings.Global.putInt(context.getContentResolver(),
                    Settings.Global.DISABLE_WINDOW_BLURS, enabled ? 0 : 1);
        } catch (RuntimeException e) {
            Log.w(TAG, "Failed to update " + Settings.Global.DISABLE_WINDOW_BLURS, e);
            return false;
        }
    }

    public static void applyDefaultOnBoot(Context context) {
        if (context == null || !isSupported()) {
            return;
        }
        SharedPreferences prefs = Utils.getSharedPreferences(context);
        if (prefs.getBoolean(PREF_DEFAULT_APPLIED, false)) {
            return;
        }
        if (setEnabled(context, false)) {
            prefs.edit().putBoolean(PREF_DEFAULT_APPLIED, true).apply();
        }
    }
}
