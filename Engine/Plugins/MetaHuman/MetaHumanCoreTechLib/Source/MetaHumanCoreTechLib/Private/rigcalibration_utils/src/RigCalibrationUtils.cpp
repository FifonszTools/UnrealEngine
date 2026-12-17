// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if defined(TITAN_WITH_AUTORIGGING) && TITAN_WITH_AUTORIGGING

#include <rigcalibration_utils/RigCalibrationUtils.h>

#include <carbon/io/Utils.h>
#include <geo/Configuration.h>
#include <nrr/VertexWeights.h>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

JsonElement WeightsToJson(const std::shared_ptr<const RegionBlendModel<float>>& model,
                                        const Eigen::VectorXf& weights,
                                        float influencesThresh) {
    JsonElement output(JsonElement::JsonType::Object);

    const auto numRegions = model->NumRegions();
    const auto numCharacters = model->NumCharacters();

    const auto& regionNames = model->RegionNames();
    const auto& characterNames = model->CharacterNames();

    std::vector<float> sumOfInfluencesPerRegion(numRegions, 0.0f);

    for (int charIt = 0; charIt < numCharacters; charIt++) {
        JsonElement charJsonElement(JsonElement::JsonType::Object);
        const auto& characterName = characterNames[charIt];

        for (int regionIt = 0; regionIt < numRegions; regionIt++) {
            const auto& regionName = regionNames[regionIt];
            const float weight = weights[charIt * numRegions + regionIt];

            sumOfInfluencesPerRegion[regionIt] += weight;
            charJsonElement.Insert(regionName, JsonElement(weight));
        }
        output.Insert(characterName, std::move(charJsonElement));
    }
    JsonElement perRegInflObject(JsonElement::JsonType::Object);
    JsonElement perRegFlagObject(JsonElement::JsonType::Object);
    for (int regionIt = 0; regionIt < numRegions; regionIt++) {
        const auto& regionName = regionNames[regionIt];
        const float sumOfInfluences = sumOfInfluencesPerRegion[regionIt];
        std::string sumFlag;
        if (sumOfInfluences > influencesThresh) {
            sumFlag = "bad";
        }
        else {
            sumFlag = "good";
        }

        perRegInflObject.Insert(regionName, JsonElement(sumOfInfluences));
        perRegFlagObject.Insert(regionName, JsonElement(sumFlag));
    }
    output.Insert("Per-region_sum_of_influences", std::move(perRegInflObject));
    output.Insert("Per-region_sum_of_influences_QC", std::move(perRegFlagObject));

    return output;
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)

#endif // TITAN_WITH_AUTORIGGING
