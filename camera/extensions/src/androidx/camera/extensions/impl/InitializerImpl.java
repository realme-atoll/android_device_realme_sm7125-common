// SPDX-License-Identifier: Apache-2.0

package androidx.camera.extensions.impl;

import android.content.Context;

import java.util.concurrent.Executor;

/** Stateless by design. Never retain a client context in the shared library. */
public final class InitializerImpl {
    public static final int ERROR_UNKNOWN = 0;
    public static final int ERROR_INITIALIZE_VERSION_INCOMPATIBLE = 1;

    public interface OnExtensionsInitializedCallback {
        void onSuccess();
        void onFailure(int error);
    }

    public interface OnExtensionsDeinitializedCallback {
        void onSuccess();
        void onFailure(int error);
    }

    private InitializerImpl() {}

    private static void dispatch(Executor executor, Runnable callback) {
        if (executor == null) {
            callback.run();
        } else {
            executor.execute(callback);
        }
    }

    public static void init(String version, Context context, OnExtensionsInitializedCallback callback,
            Executor executor) {
        dispatch(executor, () -> {
            if (version != null && version.startsWith("1.")) {
                callback.onSuccess();
            } else {
                callback.onFailure(ERROR_INITIALIZE_VERSION_INCOMPATIBLE);
            }
        });
    }

    public static void deinit(OnExtensionsDeinitializedCallback callback, Executor executor) {
        dispatch(executor, callback::onSuccess);
    }
}
