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

package org.aospextended.device.otg;

import android.content.ComponentName;
import android.content.Context;
import android.content.SharedPreferences;
import android.hardware.usb.UsbManager;
import android.hardware.usb.UsbPort;
import android.hardware.usb.UsbPortStatus;
import android.os.SystemProperties;
import android.service.quicksettings.TileService;
import android.util.Log;

import org.aospextended.device.util.Utils;

import java.util.Map;

public class OtgSettings {

    private static final String TAG = "OtgSettings";

    public static final String KEY = "otg_mode";
    private static final String LEGACY_KEY = "usb_mode";

    public static final String NODE_OTG_SWITCH = "/sys/class/power_supply/usb/otg_switch";
    public static final String NODE_OTG_ONLINE = "/sys/class/power_supply/usb/otg_online";
    public static final String NODE_PD_ACTIVE = "/sys/class/power_supply/usb/pd_active";

    public static final String PROP_OTG = "persist.sys.oplus.otg_support";
    public static final String PROP_USB_AUDIO = "persist.vendor.usb.audio";

    // Legacy string constants kept for backwards compatibility
    public static final String MODE_AUTO = "auto";
    public static final String MODE_ON = "on";
    public static final String MODE_OFF = "off";

    public static boolean isSupported() {
        return Utils.fileWritable(NODE_OTG_SWITCH);
    }

    private static boolean getSavedPreference(Context context) {
        if (context == null) {
            return false;
        }
        SharedPreferences prefs = Utils.getSharedPreferences(context);
        // Older builds used a string mode or a different preference key.
        // A saved choice always wins over the current cable's power role.
        Map<String, ?> saved = prefs.getAll();
        Object value = saved.get(KEY);
        if (value instanceof Boolean) {
            return (Boolean) value;
        }
        if (value == null) {
            value = saved.get(LEGACY_KEY);
        }
        boolean enabled = value == null ? SystemProperties.getBoolean(PROP_OTG, false)
                : Boolean.TRUE.equals(value) || MODE_AUTO.equals(value) || MODE_ON.equals(value);
        prefs.edit().remove(LEGACY_KEY).putBoolean(KEY, enabled).apply();
        return enabled;
    }

    public static boolean isEnabled(Context context) {
        // The PMIC can defer changing its role until the current cable is
        // unplugged. The switch and tile show the user's persistent choice.
        return getSavedPreference(context);
    }

    public static boolean setEnabled(Context context, boolean enabled) {
        if (!apply(enabled)) {
            return false;
        }
        Utils.getSharedPreferences(context).edit().putBoolean(KEY, enabled).apply();
        preferSinkForConnectedHost(context, enabled);
        notifyTileUpdate(context);
        return true;
    }

    public static boolean isOtgOnline() {
        String val = Utils.readLine(NODE_OTG_ONLINE);
        return val != null && "1".equals(val.trim());
    }

    public static boolean isOtgSwitchEnabled() {
        String val = Utils.readLine(NODE_OTG_SWITCH);
        return val != null && "1".equals(val.trim());
    }

    private static boolean apply(boolean enabled) {
        if (!isSupported() || !Utils.writeLine(NODE_OTG_SWITCH, enabled ? "1" : "0")) {
            return false;
        }
        try {
            SystemProperties.set(PROP_OTG, enabled ? "1" : "0");
            if (enabled) {
                SystemProperties.set(PROP_USB_AUDIO, "1");
            }
        } catch (Exception ignored) {}

        return true;
    }

    public static void restore(Context context) {
        boolean enabled = getSavedPreference(context);
        if (apply(enabled)) {
            preferSinkForConnectedHost(context, enabled);
            notifyTileUpdate(context);
        }
    }

    private static boolean isPdActive() {
        String val = Utils.readLine(NODE_PD_ACTIVE);
        if (val == null) {
            return false;
        }
        try {
            return Integer.parseInt(val.trim()) > 0;
        } catch (NumberFormatException ignored) {
            return false;
        }
    }

    private static void preferSinkForConnectedHost(Context context, boolean otgEnabled) {
        UsbManager manager = context.getSystemService(UsbManager.class);
        if (manager == null) {
            return;
        }

        // Keep the data connection to a computer or active PD peer.
        // Non-PD sink accessories are detached immediately by the kernel
        // when otg_switch is cleared, so avoid a doomed PD PR_Swap request.
        try {
            for (UsbPort port : manager.getPorts()) {
                UsbPortStatus status = port.getStatus();
                if (status == null || status.getCurrentPowerRole() != UsbPortStatus.POWER_ROLE_SOURCE) {
                    continue;
                }
                int dataRole = status.getCurrentDataRole();
                if (dataRole == UsbPortStatus.DATA_ROLE_NONE
                        || (dataRole == UsbPortStatus.DATA_ROLE_HOST
                                && (otgEnabled || !isPdActive()))) {
                    continue;
                }
                if (status.isRoleCombinationSupported(UsbPortStatus.POWER_ROLE_SINK, dataRole)) {
                    port.setRoles(UsbPortStatus.POWER_ROLE_SINK, dataRole);
                }
            }
        } catch (SecurityException | IllegalArgumentException e) {
            Log.w(TAG, "Unable to switch USB power role", e);
        }
    }

    @Deprecated
    public static String getMode(Context context) {
        return isEnabled(context) ? MODE_ON : MODE_OFF;
    }

    @Deprecated
    public static void setMode(Context context, String mode) {
        setEnabled(context, !MODE_OFF.equals(mode));
    }

    public static void notifyTileUpdate(Context context) {
        try {
            TileService.requestListeningState(
                    context, new ComponentName(context, OtgTileService.class));
        } catch (Exception ignored) {}
    }
}
