// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if defined(TITAN_WITH_AUTORIGGING) && TITAN_WITH_AUTORIGGING

#include <rigcalibration/NeutralFittingConfigurationData.h>

#include "RigCalibrationUtils.h"

#include <geo/EigenSerialization.h>

#include <carbon/io/Utils.h>


CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

const std::shared_ptr<NeutralPoseFittingParams<float>> NeutralFittingConfigurationData::Load(const RigCalibrationDatabaseDescription& pcaDatabaseModelHandler)
{
    auto rigCalibrationParams = std::make_shared<NeutralPoseFittingParams<float>>();

    if (!pcaDatabaseModelHandler.GetNeutralFittingConfigurationFile().empty())
    {
        auto currentConfig = rigCalibrationParams->ToConfiguration();
        LoadConfiguration(pcaDatabaseModelHandler.GetNeutralFittingConfigurationFile(), std::string {}, currentConfig);
        rigCalibrationParams->SetFromConfiguration(currentConfig);
    }

    return rigCalibrationParams;
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)

#endif // TITAN_WITH_AUTORIGGING
