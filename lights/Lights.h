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

#pragma once

#include <aidl/android/hardware/light/BnLights.h>

#include <unordered_map>
#include <mutex>

namespace aidl::android::hardware::light {

class Lights : public BnLights {
  public:
    Lights();

    ndk::ScopedAStatus getLights(std::vector<HwLight>* _aidl_return) override;
    ndk::ScopedAStatus setLightState(int id, const HwLightState& state) override;

  private:
    void handleBacklight(const HwLightState& state);
    void handleNotification(const HwLightState& state, size_t index);

    std::mutex mLock;
    std::vector<HwLight> mLights;
    std::unordered_map<int, std::function<void(const HwLightState&)>> mLightHandlers;

    static constexpr int kDefaultMaxBrightness = 255;
    static constexpr int kRampSteps = 50;
    static constexpr int kRampMaxStepDurationMs = 5;

    std::array<HwLightState, 3> mLightStates;
};

}  // namespace aidl::android::hardware::light
