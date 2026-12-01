/*
 * Copyright (C) 2024 The LineageOS Project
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

#define LOG_TAG "android.hardware.lights-service.realme_sm7125"

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include "Lights.h"

using aidl::android::hardware::light::Lights;

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(0);

    std::shared_ptr<Lights> light = ndk::SharedRefBase::make<Lights>();
    const std::string instance = std::string() + Lights::descriptor + "/default";

    binder_status_t status = AServiceManager_addService(light->asBinder().get(), instance.c_str());
    if (status != STATUS_OK) {
        LOG(ERROR) << "Could not register " << instance << " (" << status << ")";
        return 1;
    }

    LOG(INFO) << "Lights AIDL HAL service is ready.";
    ABinderProcess_joinThreadPool();

    LOG(ERROR) << "Lights AIDL HAL service has exited.";
    return 1;
}
