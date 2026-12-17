// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/Common.h>
#include <rig/Rig.h>
#include <nls/serialization/QsaSerialization.h>

#include <map>
#include <string>
#include <vector>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

//! Import rig controls from qsa file @filename
template <class T>
bool ImportQsa(const std::string& filename, const Rig<T>& rig, std::map<int, Eigen::VectorX<T>>& results)
{
    results.clear();

    std::map<int, std::map<std::string, float>> controlValuesPerFrame;
    if (!LoadQsa<float>(filename, controlValuesPerFrame)) {
        LOG_ERROR("failed to read qsa file {}", filename);
        return false;
    }

    // map gui controls to indices
    std::map<std::string, int> controlToIdx;
    for (int idx = 0; idx < int(rig.GetGuiControlNames().size()); ++idx) {
        controlToIdx[rig.GetGuiControlNames()[idx]] = idx;
    }

    // remapping of center control to left and right eye control
    std::map<std::string, std::vector<std::string>> remapping;
    remapping["CTRL_C_eye.tx"] = { "CTRL_L_eye.tx", "CTRL_R_eye.tx"};
    remapping["CTRL_C_eye.ty"] = { "CTRL_L_eye.ty", "CTRL_R_eye.ty"};
    remapping["CTRL_C_neck_swallow.ty"] = {"CTRL_swallow.ty"};

    const Eigen::VectorX<T> defaultGuiControls = Eigen::VectorX<T>::Zero(rig.GetRigLogic()->NumGUIControls());
    for (const auto& [frameNumber, controlsAndValues] : controlValuesPerFrame) {
        Eigen::VectorX<T> guiControls = defaultGuiControls;
        for (const auto& [control, value] : controlsAndValues) {
            bool controlUsed = false;
            auto it = controlToIdx.find(control);
            if (it != controlToIdx.end()) {
                guiControls[it->second] = value;
                controlUsed = true;
            } else {
                auto it2 = remapping.find(control);
                if (it2 != remapping.end()) {
                    const std::vector<std::string>& names = it2->second;
                    for (size_t j = 0; j < names.size(); ++j) {
                        auto remapIt = controlToIdx.find(names[j]);
                        if (remapIt == controlToIdx.end()) {
                            LOG_ERROR("invalid remap target control {} (for {})", names[j], control);
                            return false;
                        }
                        guiControls[remapIt->second] = value;
                    }
                    controlUsed = true;
                }
            }
            if (!controlUsed) {
                LOG_ERROR("invalid control {}", control);
                return false;
            }
        }
        results[frameNumber] = guiControls;
    }

    return true;
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)

