// SPDX-License-Identifier: Apache-2.0

package androidx.camera.extensions.impl;

/** Version negotiation for the AndroidX Basic Extender interface. */
public final class ExtensionVersionImpl {
    public String checkApiVersion(String clientVersion) {
        if (clientVersion != null && clientVersion.startsWith("1.")) {
            for (int minor = 0; minor < 3; minor++) {
                if (clientVersion.startsWith("1." + minor + ".")) {
                    return "1." + minor + ".0";
                }
            }
        }
        return "1.3.0";
    }

    public boolean isAdvancedExtenderImplemented() {
        return false;
    }
}
