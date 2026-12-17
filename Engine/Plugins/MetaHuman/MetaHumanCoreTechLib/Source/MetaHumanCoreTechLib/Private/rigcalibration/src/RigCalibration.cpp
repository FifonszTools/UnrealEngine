// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if defined(TITAN_WITH_AUTORIGGING) && TITAN_WITH_AUTORIGGING

#include <rigcalibration/RigCalibration.h>
#include <nrr/VertexWeights.h>
#include <carbon/common/Log.h>
#include <carbon/utils/TaskThreadPoolUtils.h>
#include <geo/ConfigurationParameter.h>

#include "RigCalibrationUtils.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>
#include <numeric>
#include <filesystem>
#include <iostream>
#include <fstream>
#include <set>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)


std::map<std::string, Eigen::VectorXf> RigCalibration::CalibrateExpressionsAndSkinning(const std::shared_ptr<ModelData> &data,
                                                                                       const std::map<std::string, Eigen::VectorXf> &currentParams,
                                                                                       const RigCalibrationParams &rigCalibParams,
                                                                                       bool linearize)
{
    return RigCalibrationCore::CalibrateExpressionsAndSkinning(data, currentParams, rigCalibParams, linearize);
}

std::map<std::string, Eigen::VectorXf> RigCalibration::CalibrateExpressionsAndSkinning(const std::shared_ptr<ModelData> &data,
                                                                                       const std::map<std::string, Eigen::VectorXf> &currentParams,
                                                                                       const float rigCalibRegularization,
                                                                                       bool linearize)
{
    RigCalibrationParams parmas;
    parmas.regularization = rigCalibRegularization;

    return CalibrateExpressionsAndSkinning(data, currentParams, parmas, linearize);
}

std::map<std::string, Eigen::VectorXf> RigCalibration::CalibrateExpressionsParamsWithNeutral(const std::shared_ptr<ModelData> &data,
                                                                                             std::map<std::string, Eigen::VectorXf> fittedParameters,
                                                                                             float rigCalibRegularization)
{
    std::map<std::string, Eigen::VectorXf> neutralParameters;
    neutralParameters[data->GetNeutralName()] = fittedParameters[data->GetNeutralName()];

    return RigCalibration::CalibrateExpressionsAndSkinning(data,
                                                           neutralParameters,
                                                           rigCalibRegularization,
                                                           /*linearize =*/false);
}

/**
 * @brief Converts the blendshape deltas (vector of matrices) into a vector of DiffData
 *
 * @param[in] input - blendshape delta matrices to be converted
 *
 * @return Vector of DiffDataMatrix that were initialized around the blendshape matrices
 */
std::pair<std::vector<int>, std::vector<DiffDataMatrix<float, 3, -1>>> RigCalibration::BlendshapeDeltasToDiffDataMat(
    const std::map<std::string, Eigen::Matrix<float, 3, -1>> input,
    const std::shared_ptr<RigGeometry<float>> &rigGeometry)
{
    std::pair<std::vector<int>, std::vector<DiffDataMatrix<float, 3, -1>>> output;

    for (const auto &[name, deltas] : input)
    {
        output.second.push_back(DiffDataMatrix<float, 3, -1>(deltas));
        output.first.push_back(rigGeometry->GetMeshIndex(name));
    }

    return output;
}

Eigen::VectorXf ApplyScaleToJoints(const Eigen::VectorXf &input,
                                   int numJoints,
                                   const Eigen::VectorXf &jointTranslationScale)
{
    const int dofWithScale = 9;
    if (numJoints * dofWithScale != (int)input.size())
    {
        CARBON_CRITICAL("Joint parameters size mismatch");
    }

    Eigen::VectorXf newJointDeltas = input;
    for (int i = 0; i < numJoints; ++i)
    {
        newJointDeltas[dofWithScale * i + 0] = jointTranslationScale[i] * input[dofWithScale * i + 0];
        newJointDeltas[dofWithScale * i + 1] = jointTranslationScale[i] * input[dofWithScale * i + 1];
        newJointDeltas[dofWithScale * i + 2] = jointTranslationScale[i] * input[dofWithScale * i + 2];
    }

    return newJointDeltas;
}

Eigen::VectorXf RigCalibration::ConvertJointDeltasToRigCalib2Input(const Eigen::VectorXf &input,
                                                                   int numJoints)
{
    const int dofWithScale = 9;
    constexpr float degToRad = float(CARBON_PI / 180.0);
    if (numJoints * dofWithScale != (int)input.size())
    {
        CARBON_CRITICAL("Joint parameters size mismatch");
    }

    Eigen::VectorXf newJointDeltas = input;
    for (int i = 0; i < numJoints; ++i)
    {
        newJointDeltas[dofWithScale * i + 0] = input[dofWithScale * i + 0];
        newJointDeltas[dofWithScale * i + 1] = input[dofWithScale * i + 1];
        newJointDeltas[dofWithScale * i + 2] = input[dofWithScale * i + 2];
        newJointDeltas[dofWithScale * i + 3] = (1.0f / degToRad) * input[dofWithScale * i + 3];
        newJointDeltas[dofWithScale * i + 4] = (1.0f / degToRad) * input[dofWithScale * i + 4];
        newJointDeltas[dofWithScale * i + 5] = (1.0f / degToRad) * input[dofWithScale * i + 5];
    }

    return newJointDeltas;
}

std::map<std::string, std::pair<int, int>> RigCalibration::ExpressionNameToRdfIndexMap(const std::vector<std::string> &expressionNames,
                                                                                       dnac2::RigDefinitionBinaryStreamReader *rdfReader)
{
    auto rdfExpressionCount = rdfReader->getExpressionCount();
    std::map<std::string, std::pair<int, int>> output;
    const int phaseStringCount = 8;
    std::string phaseString = "_phase_";
    int phaseNumber = 0;

    std::map<std::string, int> rdfNameAndIndex;

    for (uint16_t i = 0; i < rdfExpressionCount; ++i)
    {
        const std::string rdfExprName = std::string(rdfReader->getExpressionName(i));

        rdfNameAndIndex[rdfExprName] = i;
    }

    for (int j = 0; j < (int)expressionNames.size(); ++j)
    {
        auto pcaExpressionName = expressionNames[j];
        if (pcaExpressionName.find(phaseString) != std::string::npos)
        {
            phaseNumber = pcaExpressionName.back() - '0';
            pcaExpressionName = pcaExpressionName.erase(pcaExpressionName.size() - phaseStringCount);
        }

        if (rdfNameAndIndex.find(pcaExpressionName) != rdfNameAndIndex.end())
        {
            output[expressionNames[j]] = std::pair<int, int>(rdfNameAndIndex[pcaExpressionName], phaseNumber);
        }

        phaseNumber = 0;
    }

    if ((int)output.size() != (int)expressionNames.size())
    {
        for (int i = 0; i < (int)expressionNames.size(); ++i)
        {
            auto it = output.find(expressionNames[i]);
            if (it == output.end())
            {
                LOG_WARNING("expression {} is not contained in rig definition", expressionNames[i]);
            }
        }
    }

    return output;
}

std::pair<std::string, int> RigCalibration::TargetExpressionNameAndIndexFromComplex(const std::string &cmxExprName,
                                                                                    dnac2::RigDefinitionBinaryStreamReader *rdfReader)
{
    for (uint16_t i = 0; i < rdfReader->getPSDDefinitionCount(); i++)
    {
        auto complexPoseIndex = rdfReader->getPSDDefinitionComplexExpressionIndex(i);
        auto complexPoseName = rdfReader->getExpressionName(complexPoseIndex);
        if (complexPoseName == cmxExprName)
        {
            auto targetPoseIndex = rdfReader->getPSDDefinitionTargetExpressionIndex(i);
            auto targetPoseName = rdfReader->getExpressionName(targetPoseIndex);

            return std::make_pair(std::string(targetPoseName), int(targetPoseIndex));
        }
    }
    return {};
}

std::pair<std::string, int> RigCalibration::TargetExpressionNameAndIndexFromComplex(const int cmxExprIndex,
                                                                                    dnac2::RigDefinitionBinaryStreamReader *rdfReader)
{
    for (uint16_t i = 0; i < rdfReader->getPSDDefinitionCount(); i++)
    {
        auto complexPoseIndex = rdfReader->getPSDDefinitionComplexExpressionIndex(i);
        if ((int)complexPoseIndex == (int)cmxExprIndex)
        {
            auto targetPoseIndex = rdfReader->getPSDDefinitionTargetExpressionIndex(i);
            auto targetPoseName = rdfReader->getExpressionName(targetPoseIndex);

            return std::make_pair(std::string(targetPoseName), int(targetPoseIndex));
        }
    }
    return {};
}

void RigCalibration::SaveDependentExpressionsToJson(const std::string &filePath,
                                                    const std::vector<std::string> &parentExpressions,
                                                    const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
                                                    dnac2::RigDefinitionBinaryStreamReader *rdfReader)
{
    std::map<std::string, std::vector<std::string>> perParentDependents;

    for (const auto &parent : parentExpressions)
    {
        perParentDependents[parent] = CollectDependentExpressions({ parent }, dnaCalibRig, rdfReader);
    }

    std::ofstream jsonFile(filePath);
    jsonFile << WriteJson(JsonElement(perParentDependents));
    jsonFile.close();

    // Example call from within a method in RigState:
    /*RigCalibration::SaveDependentExpressionsToJson("C:/Users/vladimir.ostojic/Desktop/rig_calibration_predefined_dependenties.json",
                                                   m_rigCalibrationData->GetExpressionNames(),
                                                   m_dnaCalibRig,
                                                   m_rdfReader.get());*/
}

std::vector<std::string> RigCalibration::CollectDependentExpressions(const std::vector<std::string> &parentExpressions,
                                                                     dna::Reader *dnaResource,
                                                                     dnac2::RigDefinitionBinaryStreamReader *rdfReader)
{
    pma::ScopedPtr<dnac2::Rig> dnaCalibRig = pma::makeScoped<dnac2::Rig>(rdfReader, dnaResource);

    return CollectDependentExpressions(parentExpressions, dnaCalibRig, rdfReader);
}

std::vector<std::string> RigCalibration::CollectDependentExpressions(const std::vector<std::string> &parentExpressions,
                                                                     const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
                                                                     dnac2::RigDefinitionBinaryStreamReader *rdfReader)
{
    const auto nameToRdfIndex = ExpressionNameToRdfIndexMap(parentExpressions, rdfReader);

    std::vector<std::string> dependentExpressionNames;
    for (const auto &[name, indexAndPhase] : nameToRdfIndex)
    {
        auto dependentExpressions = dnaCalibRig->getDependentExpressionIndices((uint16_t)indexAndPhase.first);
        for (auto depExprDnaCalibId : dependentExpressions)
        {
            std::string eName = std::string(rdfReader->getExpressionName(depExprDnaCalibId));
            if ((rdfReader->getExpressionType(depExprDnaCalibId) == rdf::ExpressionType::Complex))
            {
                const auto [tgtName, tgtIndex] = TargetExpressionNameAndIndexFromComplex(eName, rdfReader);
                dependentExpressionNames.push_back(tgtName);
            }
            if ((rdfReader->getExpressionType(depExprDnaCalibId) == rdf::ExpressionType::Main))
            {
                // Skip derived (Split/Phase) Main expressions. dnacalib recomputes these from
                // their source expression in calculateExpressions() (forward Split/Phase function
                // evaluation), so they must not be calibrated/propagated independently — doing so
                // is at best redundant (the recompute overwrites it) and, in the corrective DB,
                // these have no model at all (e.g. mouth_lipsSticky_{L,R}_ph{1-3}, neck_swallow_ph{1-4}),
                // which would otherwise crash PropagateDependents' model-keyed lookup. This mirrors
                // how Split-/Corrective-typed derived expressions are already excluded above.
                const auto fnType = rdfReader->getExpressionFunctionType(depExprDnaCalibId);
                const bool isDerived = (fnType == rdf::ExpressionFunctionType::Phase
                                        || fnType == rdf::ExpressionFunctionType::Split);
                if (!isDerived)
                {
                    dependentExpressionNames.push_back(eName);
                }
            }
        }
    }

    return dependentExpressionNames;
};

std::vector<std::string> RigCalibration::CollectUpstreamExpressions(const std::vector<std::string> &parentExpressions,
                                                                    const std::vector<std::string> &allExpressions,
                                                                    dna::Reader *dnaResource,
                                                                    dnac2::RigDefinitionBinaryStreamReader *rdfReader)
{
    auto dnaCalibRig = pma::makeScoped<dnac2::Rig>(rdfReader, dnaResource);

    return CollectUpstreamExpressions(parentExpressions, allExpressions, dnaCalibRig, rdfReader);
}

std::vector<std::string> RigCalibration::CollectUpstreamExpressions(const std::vector<std::string> &parentExpressions,
                                                                    const std::vector<std::string> &allExpressions,
                                                                    const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
                                                                    dnac2::RigDefinitionBinaryStreamReader *rdfReader)
{
    std::vector<char> isUpstreamExpression(allExpressions.size(), 0); // not vector<bool>: written per index from several threads

    auto findUpstream = [&](int start, int end)
    {
        for (int i = start; i < end; ++i)
        {
            const auto &expr = allExpressions[i];
            auto dependentExprVector = CollectDependentExpressions({ expr }, dnaCalibRig, rdfReader);

            for (const auto &parentExpr : parentExpressions)
            {
                if (std::find(dependentExprVector.begin(), dependentExprVector.end(), parentExpr) != dependentExprVector.end())
                {
                    isUpstreamExpression[i] = true;
                    break;
                }
            }
        }
    };

    TITAN_NAMESPACE::TaskThreadPoolUtils::RunTaskRangeAndWait((int)allExpressions.size(), findUpstream);

    std::vector<std::string> allUpstreamExpressions;
    allUpstreamExpressions.reserve(allExpressions.size());

    for (int i = 0; i < (int)isUpstreamExpression.size(); ++i)
    {
        if (isUpstreamExpression[i] != 0)
        {
            allUpstreamExpressions.push_back(allExpressions[i]);
        }
    }

    return allUpstreamExpressions;
}

// The artist upstream map is partial by contract (§23.6): artists key only the expressions whose
// upstream behaviour they want to change. So a key that is PRESENT is an instruction — including an
// empty list, which means "nothing may move" — while a key that is ABSENT is silence, and silence
// means the structural default.
//
// §26.18: this three-valued rule is the original design and the only one now. The
// `useOnlyPredefinedAsUpstreams` parameter used to force "artist or nothing" for a missing key; it
// existed solely to keep unscoped dependents away from PropagateDependents' Cell 4, and Cell 4 no
// longer exists (§17.13.10 collapsed it into Cell 3, §24.5 removed the remnant). Keeping it meant the
// fit and the write set answered the same question differently — the defect in §26.6.
//
// DELIBERATE DEVIATION FROM THE SOURCE COMMIT (deviation D24, port section 15.8.4b).
//
// `useOnlyPredefinedAsUpstreams` is restored, defaulting to `false` so that §26.18's rule above is
// what every caller gets. Exactly one caller passes `true`: `DetermineExpressionsForUpdate`, for a
// NON-corrective database. The reason is measurement, not preference — the main branch hard-coded `true` at
// that one call site for as long as this code has existed, and `cab41581a` removing it moved four of
// 62 non-corrective scenarios (§15.8.4), which is the one outcome this port promises to avoid. The
// moved set was confirmed to be exactly the newly-collected upstreams and their downstream closure,
// with a p95 of 76 degrees on the worst combination shapes, so it is a real behaviour change rather
// than numerical drift, and old databases in the field would see it (§15.8.4a).
//
// The branch below is therefore split by DATABASE TYPE at the call site, deliberately and not by
// mode or by data availability, so that "which database am I calibrating?" is the only question that
// selects between the two rules. Corrective databases take the fork's three-valued rule; the
// inconsistency §26.6 describes is accepted for non-corrective, because it is what shipped.
std::map<std::string, std::list<std::string>> RigCalibration::CollectPredefinedUpstreamExpressionsRemoveParents(
    const std::vector<std::string> &parentExpressions,
    std::map<std::string, std::vector<std::string>> predefinedInfluencedExpressionsUpstream,
    const std::vector<std::string> &allExpressions,
    const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
    dnac2::RigDefinitionBinaryStreamReader *rdfReader,
    bool useOnlyPredefinedAsUpstreams)
{
    std::map<std::string, std::list<std::string>> perParentUpstreamExpressions;

    for (const auto &parent : parentExpressions)
    {
        std::vector<std::string> upstreamVec;

        const bool hasArtistKey =
            predefinedInfluencedExpressionsUpstream.find(parent) != predefinedInfluencedExpressionsUpstream.end();

        if (hasArtistKey)
        {
            upstreamVec = predefinedInfluencedExpressionsUpstream[parent];
        }
        else if (useOnlyPredefinedAsUpstreams)
        {
            // D24, the main branch's rule: absence means "no upstreams", so nothing is collected and nothing
            // downstream of this parent receives a transferred sculpt delta.
            upstreamVec = {};
        }
        else
        {
            upstreamVec = CollectUpstreamExpressions({ parent }, allExpressions, dnaCalibRig, rdfReader);
        }

        perParentUpstreamExpressions[parent] = std::list<std::string>(upstreamVec.begin(), upstreamVec.end());
    }

    for (auto it = perParentUpstreamExpressions.begin(); it != perParentUpstreamExpressions.end(); ++it)
    {
        const auto &parentName = it->first;
        const auto &upstreams = it->second;

        for (auto it2 = perParentUpstreamExpressions.begin(); it2 != perParentUpstreamExpressions.end(); ++it2)
        {
            if (it == it2)
            {
                continue;
            }

            auto &dependent = it2->second;

            if (std::find(dependent.begin(), dependent.end(), parentName) != dependent.end())
            {
                // remove parent
                dependent.remove(parentName);

                // remove children
                for (auto cIt = upstreams.begin(); cIt != upstreams.end(); ++cIt)
                {
                    dependent.remove(*cIt);
                }
            }
        }
    }

    return perParentUpstreamExpressions;
}

// Same three-valued rule as the upstream collector above: a present key is an instruction (including
// an empty list), an absent key is silence and takes the structural default. §26.18 removed the
// `predefinedOnlyDependents` parameter that used to force "artist or nothing" on a missing key — see
// that entry for why (Cell 4, the branch it protected, no longer exists).
//
// Worth knowing when reasoning about the footprint: the two artist maps are very different in
// character. The upstream map has ~10 keys, a handful of curated exceptions; the downstream map has
// ~290 and is essentially comprehensive, so this fallback fires rarely.
std::map<std::string, std::list<std::string>> RigCalibration::CollectPredefinedDependentExpressionsRemoveParents(
    const std::vector<std::string> &parentExpressions,
    std::map<std::string, std::vector<std::string>> predefinedInfluencedExpressionsDownstream,
    const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
    dnac2::RigDefinitionBinaryStreamReader *rdfReader)
{
    if (parentExpressions.empty() == true)
    {
        return {};
    }

    // get dependent expression per fitted expression, and later remove dependent if there is a fitted one down the chain
    std::map<std::string, std::list<std::string>> dependentExpressionsPerParent;

    for (int i = 0; i < (int)parentExpressions.size(); ++i)
    {
        std::vector<std::string> dependentExprVector;
        if (predefinedInfluencedExpressionsDownstream.find(parentExpressions[i]) == predefinedInfluencedExpressionsDownstream.end())
        {
            dependentExprVector = CollectDependentExpressions({ parentExpressions[i] }, dnaCalibRig, rdfReader);
        }
        else
        {
            dependentExprVector = predefinedInfluencedExpressionsDownstream[parentExpressions[i]];
        }

        // Drop derived (Phase/Split) dependents regardless of source. dnacalib regenerates these
        // from their source expression during calculateExpressions(); in the corrective DB they
        // have no model (mouth_lipsSticky_{L,R}_ph{1-3}, neck_swallow_ph{1-4}) and would crash
        // PropagateDependents' model-keyed lookup. CollectDependentExpressions already filters
        // them, but the predefined-influence (artist JSON) branch above does not — this covers
        // both branches. See design §17.12.
        if (dependentExprVector.empty() == false)
        {
            const auto depIdxMap = ExpressionNameToRdfIndexMap(dependentExprVector, rdfReader);
            std::vector<std::string> filteredDeps;
            filteredDeps.reserve(dependentExprVector.size());
            for (const auto &depName : dependentExprVector)
            {
                auto idxIt = depIdxMap.find(depName);
                if (idxIt != depIdxMap.end())
                {
                    const auto ft = rdfReader->getExpressionFunctionType((uint16_t)idxIt->second.first);
                    if (ft == rdf::ExpressionFunctionType::Phase || ft == rdf::ExpressionFunctionType::Split)
                    {
                        continue;
                    }
                }
                filteredDeps.push_back(depName);
            }
            dependentExprVector = std::move(filteredDeps);
        }

        dependentExpressionsPerParent[parentExpressions[i]] = std::list<std::string>(dependentExprVector.begin(), dependentExprVector.end());
    }

    for (auto it = dependentExpressionsPerParent.begin(); it != dependentExpressionsPerParent.end(); ++it)
    {
        const auto &parentName = it->first;
        const auto &children = it->second;

        for (auto it2 = dependentExpressionsPerParent.begin(); it2 != dependentExpressionsPerParent.end(); ++it2)
        {
            if (it == it2)
            {
                continue;
            }

            auto &dependent = it2->second;

            if (std::find(dependent.begin(), dependent.end(), parentName) != dependent.end())
            {
                // remove parent
                dependent.remove(parentName);

                // remove children
                for (auto cIt = children.begin(); cIt != children.end(); ++cIt)
                {
                    dependent.remove(*cIt);
                }
            }
        }
    }

    return dependentExpressionsPerParent;
}

// get multipliers used for parent deltas (primarilly used to get multipliers for sticky and bite expressions)
std::map<std::string, std::map<std::string, float>> RigCalibration::GetParentsSculptDeltasMultipliers(
    const std::map<std::string, std::vector<std::string>> &parents,
    dnac2::RigDefinitionBinaryStreamReader *rdfReader)
{
    // for every parent we need to deternime the multiplier for its delta
    // firstly, we get the names, than we get the multiplier
    std::map<std::string, std::map<std::string, float>> parentsDeltaMultipliers;

    std::vector<std::string> expressionsWithParents;
    for (auto it = parents.begin(); it != parents.end(); ++it)
    {
        expressionsWithParents.push_back(it->first);
    }

    for (const auto &expressionWithParents : expressionsWithParents)
    {
        parentsDeltaMultipliers[expressionWithParents] = {};
    }

    // get indices of expression with parents from rdf
    const auto expressionsWithParentsDNAMapping = RigCalibration::ExpressionNameToRdfIndexMap(expressionsWithParents, rdfReader);

    for (const auto &expressionName : expressionsWithParents)
    {
        auto it = expressionsWithParentsDNAMapping.find(expressionName);

        if (it != expressionsWithParentsDNAMapping.end())
        {
            // expression index for the current expression with parents
            auto targetExpressionIndex = it->second.first;

            // get cig calib indices for parent expressions
            auto parentsNames = parents.find(expressionName)->second;
            const auto parentsDNAMapping = RigCalibration::ExpressionNameToRdfIndexMap(parentsNames, rdfReader);

            for (const auto &parentName : parentsNames)
            {
                auto itParents = parentsDNAMapping.find(parentName);

                if (itParents != parentsDNAMapping.end())
                {
                    // expression index for the current parent
                    auto parentExpressionIndex = itParents->second.first;

                    // iterate over all PSD definitions until you find the one that has the current target index
                    bool targetPoseFound = false;
                    for (uint32_t psdDefinitionIndex = 0; psdDefinitionIndex < rdfReader->getPSDDefinitionCount(); ++psdDefinitionIndex)
                    {
                        auto targetPoseIndex = rdfReader->getPSDDefinitionTargetExpressionIndex((uint16_t)psdDefinitionIndex);

                        if (targetPoseIndex == targetExpressionIndex)
                        {
                            auto complexPoseIndex = rdfReader->getPSDDefinitionComplexExpressionIndex((uint16_t)psdDefinitionIndex);

                            int expFunctionIndex = rdfReader->getExpressionFunctionIndex(
                                complexPoseIndex); // for complex expressions function is always sum
                            auto complexPoseExpressionIndices = rdfReader->getSumExpressionFunctionExpressionIndices((uint16_t)expFunctionIndex);
                            auto complexPoseExpressionMultipliers = rdfReader->getSumExpressionFunctionMultipliers((uint16_t)expFunctionIndex);

                            bool parentFound = false;
                            for (uint16_t i = 0; i < complexPoseExpressionIndices.size(); ++i)
                            {
                                if (parentExpressionIndex == complexPoseExpressionIndices.at(i))
                                {
                                    parentsDeltaMultipliers[expressionName][parentName] = complexPoseExpressionMultipliers.at(i);

                                    parentFound = true;
                                    break;
                                }
                            }

                            if (parentFound == false)
                            {
                                /*LOG_INFO("RIG CALIBRATION: expression {} has parent {} which was not found in the PSD Definition. Multiplier value "
                                         "set to 1.0",
                                         expressionName,
                                         parentName);*/

                                parentsDeltaMultipliers[expressionName][parentName] = 1.0;
                            }

                            targetPoseFound = true;
                            break;
                        }
                    }

                    if (targetPoseFound == false)
                    {
                        /*LOG_INFO("RIG CALIBRATION: expression = {} is in the list of expressions that have parents, but it does not have "
                                 "target in PSD definition, target expression index = {}. Parent multiplier set to 1.0",
                                 expressionName,
                                 (int)targetExpressionIndex);*/

                        parentsDeltaMultipliers[expressionName][parentName] = 1.0;
                    }
                }
                else
                {
                    CARBON_CRITICAL("RIG CALIBRATION: expression = {} is in the list of parent expressions for {}, but is not found in the RDF",
                                    expressionName,
                                    parentName);
                }
            }
        }
        else
        {
            CARBON_CRITICAL("RIG CALIBRATION: expression = {} is in the list of expressions that should be calibrated, but is not found in the RDF",
                            expressionName);
        }
    }

    return parentsDeltaMultipliers;
}

void RigCalibration::GetPredefinedUpstreamDownstreamParents(
    const std::vector<std::string> &fittedExpressionNames,
    const std::vector<std::string> &allExpressionsNames,
    std::map<std::string, std::vector<std::string>> &predefinedInfluencedExpressionsUpstream,
    std::map<std::string, std::vector<std::string>> &predefinedInfluencedExpressionsDownstream,
    const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
    dnac2::RigDefinitionBinaryStreamReader *rdfReader,
    std::map<std::string, std::vector<std::string>> &expressionParents,
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> &expressionMaskParents,
    bool useArtistDefinedScope,
    bool useOnlyPredefinedAsUpstreams)
{
    // §21.1 mode-decides: the SCOPE SOURCE is chosen by the caller's mode, not by whether an artist
    // map happens to contain a key. The plain modes take the structural collectors and never look at
    // the artist maps, so they behave identically with a missing, empty or incorrect artist map —
    // which is what makes them usable on an unknown rig, and what lets a user fall back to defaults
    // when the artist map is wrong. The SM modes take the artist-scoped collectors.
    // (Regression note: before 2026-08-01 the plain modes reached the artist-scoped collectors and
    // silently inherited artist scope — see §17.13.19.)

    // now collect upstream expressions
    std::map<std::string, std::list<std::string>> upstreamExpressions =
        useArtistDefinedScope
        ? CollectPredefinedUpstreamExpressionsRemoveParents(fittedExpressionNames,
                                                            predefinedInfluencedExpressionsUpstream,
                                                            allExpressionsNames,
                                                            dnaCalibRig,
                                                            rdfReader,
                                                            useOnlyPredefinedAsUpstreams)
        : CollectUpstreamExpressionsRemoveParents(fittedExpressionNames, allExpressionsNames, dnaCalibRig, rdfReader);

    // If an expression is downstream to some fitted expression, it will be calibrated with the fitted one, not through the upstream branch. Thus
    // we should remove upstreams that are downstream to any fitted expressions
    std::map<std::string, std::list<std::string>> dependentExpressionsPerParentForRemoval =
        useArtistDefinedScope
        ? CollectPredefinedDependentExpressionsRemoveParents(fittedExpressionNames,
                                                             predefinedInfluencedExpressionsDownstream,
                                                             dnaCalibRig,
                                                             rdfReader)
        : CollectDependentExpressionsRemoveParents(fittedExpressionNames, dnaCalibRig, rdfReader);

    for (auto itDown = dependentExpressionsPerParentForRemoval.begin(); itDown != dependentExpressionsPerParentForRemoval.end(); ++itDown)
    {
        const auto &downstreams = itDown->second;
        for (const auto &downstreamExpr : downstreams)
        {
            for (auto itUp = upstreamExpressions.begin(); itUp != upstreamExpressions.end(); ++itUp)
            {
                // no need to check for same parent expression
                if (itDown->first == itUp->first)
                {
                    continue;
                }

                auto &upstreams = itUp->second;

                for (const auto &upstreamExpr : upstreams)
                {
                    if (downstreamExpr == upstreamExpr)
                    {
                        upstreams.remove(upstreamExpr);
                        break;
                    }
                }
            }
        }
    }

    // all expressions that will be used to get children
    std::vector<std::string> allExprForChildrenSearch = fittedExpressionNames;
    for (auto it = upstreamExpressions.begin(); it != upstreamExpressions.end(); ++it)
    {
        const auto &dependents = it->second;

        for (auto it2 = dependents.begin(); it2 != dependents.end(); ++it2)
        {
            allExprForChildrenSearch.push_back(*it2);
        }
    }

    // get per parent dependent expressions
    std::map<std::string, std::list<std::string>> dependentExpressionsPerParent =
        useArtistDefinedScope
        ? CollectPredefinedDependentExpressionsRemoveParents(allExprForChildrenSearch,
                                                             predefinedInfluencedExpressionsDownstream,
                                                             dnaCalibRig,
                                                             rdfReader)
        : CollectDependentExpressionsRemoveParents(allExprForChildrenSearch, dnaCalibRig, rdfReader);

    // NOTE: at this moment, all the upstreams that were in a downstream from a fitted expression are already removed, thus
    // the dependentExpressionsPerParent already contain only ones that are downstream from fitted or from upstreams. As the parents were removed
    // (and their dependents), expressions that are downstream from one fitted will not be in a branch that is dependent from another fitted
    // expression. Thus, if an expressions has multiple parents, they are either from a fitted or from an independent upstrema branch

    //// check if a downwards expression is already in a downstream from a fitted expression. if so, remove it from
    //// dependent expression that came from an upstream branch
    // for (auto itDown = dependentExpressionsPerParentForRemoval.begin(); itDown != dependentExpressionsPerParentForRemoval.end(); ++itDown)
    //{
    //     const auto &downstreams = itDown->second;
    //     for (const auto &downstreamExpr : downstreams)
    //     {
    //         for (auto itUpDown = dependentExpressionsPerParent.begin(); itUpDown != dependentExpressionsPerParent.end(); ++itUpDown)
    //         {
    //             // expressions that are downstream from fitted expressions will not be removed
    //             if (std::find(fittedExpressionNames.begin(), fittedExpressionNames.end(), itUpDown->first) != fittedExpressionNames.end())
    //             {
    //                 continue;
    //             }

    //            auto &upDownstream = itUpDown->second;

    //            for (const auto &upDownstreamExpr : upDownstream)
    //            {
    //                if (downstreamExpr == upDownstreamExpr)
    //                {
    //                    upDownstream.remove(upDownstreamExpr);
    //                    break;
    //                }
    //            }
    //        }
    //    }
    //}

    // Build the sculpt-delta parent map. Keys of `dependentExpressionsPerParent` span BOTH fitted
    // expressions AND the collected upstream expressions (allExprForChildrenSearch = fitted + upstreams),
    // so `parentOrUpstreamExpr` below is not necessarily a fitted expression — it can be an upstream
    // constituent whose own delta source is a DOWNSTREAM fitted expression. That is exactly how UPWARD
    // (masked) sculpt-delta transfer is expressed here.
    //
    // `expressionMaskParents[R]` stores {maskParent, deltaParent} pairs for recipient R:
    //   - deltaParent = the expression whose sculpt delta R receives (need NOT be an ancestor of R),
    //   - maskParent  = the expression whose fitting mask clips that delta (the region attribution).
    // Consumed in CalculateJointsDeltasAndCBSWithSculptDeltas: the delta comes from `deltaParent`,
    // masked by allTargetFittingMasks[maskParent].
    for (const auto &perParentDependents : dependentExpressionsPerParent)
    {
        const auto &parentOrUpstreamExpr = perParentDependents.first;
        const auto &dependentExpressions = perParentDependents.second;

        // `isUpstreamOfFitted` == true when parentOrUpstreamExpr is an UPSTREAM of some fitted
        // expression; `fittedDescendants` then holds those fitted descendant(s). In that case the
        // delta source is the fitted descendant (downstream) while the mask comes from the upstream
        // expression itself — i.e. upward transfer.
        bool isUpstreamOfFitted = false;
        std::vector<std::string> fittedDescendants;
        for (auto it = upstreamExpressions.begin(); it != upstreamExpressions.end(); ++it)
        {
            const auto &fittedOfThisUpstream = it->first;
            const auto &perExprUpstreams = it->second;

            for (auto it2 = perExprUpstreams.begin(); it2 != perExprUpstreams.end(); ++it2)
            {
                if (*it2 == parentOrUpstreamExpr)
                {
                    isUpstreamOfFitted = true;
                    fittedDescendants.push_back(fittedOfThisUpstream);
                }
            }
        }

        for (const auto &dependent : dependentExpressions)
        {
            if (isUpstreamOfFitted == true)
            {
                for (const auto &fittedDescendant : fittedDescendants)
                {
                    // Upward/lateral: delta from the fitted descendant, masked by this upstream branch.
                    expressionParents[dependent].push_back(fittedDescendant);
                    expressionMaskParents[dependent].push_back({ parentOrUpstreamExpr, fittedDescendant });
                }
            }
            else
            {
                // Downstream: delta from (and masked by) the fitted parent.
                expressionParents[dependent].push_back(parentOrUpstreamExpr);
                expressionMaskParents[dependent].push_back({ parentOrUpstreamExpr, parentOrUpstreamExpr });
            }
        }

        // Assign the expression to itself as a recipient. For a fitted expression this is the usual
        // "self parent" (it carries its own sculpt delta). For an UPSTREAM expression this is the
        // upward case: it receives its fitted descendant's delta, masked by its own region.
        if (isUpstreamOfFitted == true)
        {
            for (const auto &fittedDescendant : fittedDescendants)
            {
                expressionParents[parentOrUpstreamExpr].push_back(fittedDescendant);
                expressionMaskParents[parentOrUpstreamExpr].push_back({ parentOrUpstreamExpr, fittedDescendant });
            }
        }
        else
        {
            expressionParents[parentOrUpstreamExpr].push_back(parentOrUpstreamExpr);
            expressionMaskParents[parentOrUpstreamExpr].push_back({ parentOrUpstreamExpr, parentOrUpstreamExpr });
        }
    }
}

void RigCalibration::GetLinearSubspacePerRegionSeparateModels(const std::vector<std::pair<Eigen::VectorXf, Eigen::MatrixXf>> &expressionModes,
                                                              std::vector<Eigen::MatrixXf> &linearModelModes,
                                                              std::vector<Eigen::VectorXf> &linearModelMean)
{
    int numRegions = (int)expressionModes.size();

    linearModelModes.clear();
    linearModelMean.clear();

    for (int i = 0; i < numRegions; ++i)
    {
        linearModelMean.push_back(expressionModes[i].first);
        linearModelModes.push_back(expressionModes[i].second);
    }
}

// Forward declaration of the G1c per-dependent propagation helper. The full definition
// lives in the anonymous namespace further down in this file (next to the G1b
// dispatcher helpers, since both share the PSD-lookup machinery). Declared here so the
// four RigCalibration::Calibrate*WithFittedExpressions methods can call it.
//
// `predefinedScopeForDependent`: non-null only when the caller is one of the PREDEFINED
// variants (CalibratePredefined*). When non-null it carries the artist's curated scope
// for each dependent (built by inverting the raw predefinedInfluencedExpressionsDownstream
// map). Presence/absence of this pointer is how PropagateDependents distinguishes
// PREDEFINED from non-PREDEFINED mode — see §11.6 of the design doc for the full rule
// matrix the dispatch implements.
namespace
{
    void PropagateDependents(
        const std::map<std::string, std::vector<std::string>> &expressionParents,
        const std::map<std::string, std::vector<std::string>> *predefinedScopeForDependent,
        const std::set<std::string> &optimizedThisRun,
        const std::shared_ptr<ModelData> &modelData,
        float rigCalibRegularization,
        dnac2::RigDefinitionBinaryStreamReader *rdfReader,
        bool linearize,
        std::map<std::string, Eigen::VectorXf> &currentParameters,
        std::map<std::string, Eigen::VectorXf> *expressionStatesCache);

    // Inverts the raw `predefinedInfluencedExpressionsDownstream` map (keyed by predefined
    // ancestor → dependents) into a `dependent → ancestors` map for the §11.6 PREDEFINED
    // constraint-set filtering. The "raw" qualifier matters: we invert before
    // `CollectPredefinedDependentExpressionsRemoveParents` does its fitted-ancestor
    // pruning, so unfitted artist-scoped addends survive (per the B-all-scope choice).
    std::map<std::string, std::vector<std::string>> InvertPredefinedInfluenceMap(
        const std::map<std::string, std::vector<std::string>> &predefinedInfluencedExpressionsDownstream);

    // §17.13.16 Expand phased ("sequential") expressions in a parents map into their per-phase model
    // names. A phased expression stores its data per phase and the DB carries ONE MODEL PER PHASE
    // (`name` = phase 0, `name_phase_N` for N>=1), but every dependency walk resolves RDF indices to
    // BASE expression names — so without this expansion only phase 0 is reachable and phases >0 are
    // neither propagated nor sculpt-transferred.
    //
    // This must be applied at BOTH seams that build a parents map, because they are independent:
    //   - DetermineExpressionsForUpdate   -> the DNA write set + sculpt-delta recipient maps
    //   - Calibrate*WithFittedExpressions -> the map handed to PropagateDependents (PCA propagation)
    // Applying it to only the first leaves the phases written and sculpt-transferred but NOT
    // propagated, so they retain the scenario-dependent seed from the global identity solve — which is
    // exactly why mouth_lipsSticky_tgt_phase_1/2 diverged between 02k (2 fitted) and 03k (3 fitted)
    // while the properly-propagated phase 0 stayed bit-identical.
    //
    // Each added phase inherits the base's parents (and mask pairs when provided) verbatim. The
    // per-parent multiplier needs no special handling: GetParentsSculptDeltasMultipliers resolves via
    // ExpressionNameToRdfIndexMap, which strips `_phase_N` back to the base RDF index and so returns
    // the same PSD multiplier for every phase. Gated on the per-phase name existing in `modelNames`,
    // so no name is emitted that model-keyed consumers cannot resolve. Returns the names added.
    // `candidateNames` selects WHICH names are considered for expansion. This matters: on the write
    // path the phased expression can be in the write set without being a key of the parents map (it
    // has no sculpt parent), and in that case it must still be expanded — otherwise its phases never
    // enter the write set and never receive the transfer. Pass nullptr to use the parents-map keys
    // (correct for the propagation seam, where the parents map IS the work list).
    std::vector<std::string> ExpandPhasedParents(
        const std::vector<std::string> *candidateNames,
        std::map<std::string, std::vector<std::string>> &expressionParents,
        std::map<std::string, std::vector<std::pair<std::string, std::string>>> *expressionMaskParents,
        const std::vector<std::string> &modelNames,
        dnac2::RigDefinitionBinaryStreamReader *rdfReader)
    {
        std::vector<std::string> added;
        if (rdfReader == nullptr)
        {
            return added;
        }

        const std::set<std::string> modelNameSet(modelNames.begin(), modelNames.end());

        // Snapshot the candidate base names first: we mutate `expressionParents` below.
        std::vector<std::string> baseNames;
        if (candidateNames != nullptr)
        {
            baseNames.reserve(candidateNames->size());
            for (const auto &name : *candidateNames)
            {
                if (name.find("_phase_") == std::string::npos) { baseNames.push_back(name); }
            }
        }
        else
        {
            baseNames.reserve(expressionParents.size());
            for (const auto &namedParents : expressionParents)
            {
                if (namedParents.first.find("_phase_") == std::string::npos)
                {
                    baseNames.push_back(namedParents.first);
                }
            }
        }
        if (baseNames.empty())
        {
            return added;
        }

        const auto nameToRdf = RigCalibration::ExpressionNameToRdfIndexMap(baseNames, rdfReader);
        for (const auto &baseName : baseNames)
        {
            const auto rdfIt = nameToRdf.find(baseName);
            if (rdfIt == nameToRdf.end())
            {
                continue;
            }
            const int phaseCount = static_cast<int>(rdfReader->getExpressionPhaseCount(
                static_cast<uint16_t>(rdfIt->second.first)));
            for (int p = 1; p < phaseCount; ++p)
            {
                const std::string phaseName = baseName + "_phase_" + std::to_string(p);
                if (modelNameSet.find(phaseName) == modelNameSet.end())
                {
                    continue;
                }
                // Wire the phase only if it isn't wired yet, but ALWAYS report it. The caller decides
                // what "already handled" means for its own work list: the write path dedupes against
                // the write set (a phase can be absent from the write set while already being a
                // parents key), the propagation path against the parents map. Deduping here against
                // the parents map alone silently dropped the DOWN_UP write-path expansion.
                if (expressionParents.find(phaseName) == expressionParents.end())
                {
                    // A write-set candidate may legitimately have no sculpt parents; it still needs to
                    // be expanded so its phases enter the write set. Mirror parents only when present.
                    const auto baseParentsIt = expressionParents.find(baseName);
                    if (baseParentsIt != expressionParents.end())
                    {
                        const std::vector<std::string> inheritedParents = baseParentsIt->second;
                        expressionParents[phaseName] = inheritedParents;
                    }

                    if (expressionMaskParents != nullptr)
                    {
                        const auto maskIt = expressionMaskParents->find(baseName);
                        if (maskIt != expressionMaskParents->end())
                        {
                            const std::vector<std::pair<std::string, std::string>> inheritedMasks = maskIt->second;
                            (*expressionMaskParents)[phaseName] = inheritedMasks;
                        }
                    }
                }
                added.push_back(phaseName);
            }
        }
        return added;
    }
}

void RigCalibration::CalibratePredefinedDownstreamAndUpstreamWithFittedExpressions(
    const std::map<std::string, Eigen::VectorXf> &fittedParameters,
    const std::set<std::string> &optimizedThisRun,
    std::map<std::string, std::vector<std::string>> predefinedInfluencedExpressionsUpstream,
    std::map<std::string, std::vector<std::string>> predefinedInfluencedExpressionsDownstream,
    const float rigCalibRegularization,
    const std::shared_ptr<ModelData> &modelData,
    const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
    dnac2::RigDefinitionBinaryStreamReader *rdfReader,
    bool linearize,
    std::map<std::string, Eigen::VectorXf> &currentParameters,
    std::map<std::string, Eigen::VectorXf> *expressionStatesCache)
{
    auto fittedModelParameters = fittedParameters;

    // get names of the fitted expressions
    std::vector<std::string> fittedExpressionNames;
    for (const auto &[name, _] : fittedModelParameters)
    {
        // we want to remove the neutral from the fitting process
        if (name == modelData->GetNeutralName())
        {
            continue;
        }

        fittedExpressionNames.push_back(name);
    }

    // if there are no fitted expressions, then just return
    if (fittedExpressionNames.empty())
    {
        return;
    }

    // get a map that connects fitted expressions (parents) with the ones that should be updated by using them
    std::map<std::string, std::vector<std::string>> expressionParents;
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> DUMMY_expressionMaskParents;
    // §26.18: the `correctivePredefinedOnly` gate that used to force "artist or nothing" on a missing
    // key is gone. It existed so that no unscoped dependent could reach PropagateDependents' Cell 4,
    // and Cell 4 no longer exists. Keeping it made this path disagree with the fit, which is §26.6.
    // A missing key now takes the structural default here, exactly as it does in the freeze mask.
    GetPredefinedUpstreamDownstreamParents(fittedExpressionNames,
                                           modelData->GetModelNames(),
                                           predefinedInfluencedExpressionsUpstream,
                                           predefinedInfluencedExpressionsDownstream,
                                           dnaCalibRig,
                                           rdfReader,
                                           expressionParents,
                                           DUMMY_expressionMaskParents,
                                           // This function serves SM_DOWN_UP only, so the scope source is the artist map by definition.
                                           /*useArtistDefinedScope = */ true);

    // G1c per-dependent propagation. Scope-determination above is unchanged; the per-combo
    // identity-recovery body that used to live here is now centralised in PropagateDependents
    // (see anonymous namespace above for the per-dependent / per-combo rule).
    //
    // PREDEFINED mode: inverted raw artist-influence map is passed in. PropagateDependents
    // uses its presence to dispatch into the PREDEFINED branches of §11.6's rule matrix.
    // §17.13.16: expand phased expressions so PropagateDependents re-derives EVERY phase's params.
    // Without this, phases >0 are written and sculpt-transferred but never propagated, so they retain
    // the scenario-dependent seed from the global identity solve.
    {
        const auto addedPhases = ExpandPhasedParents(nullptr, expressionParents, nullptr,
                                                     modelData->GetModelNames(), rdfReader);
        if (!addedPhases.empty())
        {
            std::string joined;
            for (const auto &n : addedPhases) { joined += n + " "; }
            LOG_INFO("[phase-expand-prop] added {} per-phase propagation entries: [{}]",
                     (int)addedPhases.size(), joined);
        }
    }

    const auto predefinedScopeForDependent = InvertPredefinedInfluenceMap(predefinedInfluencedExpressionsDownstream);
    PropagateDependents(expressionParents,
                        &predefinedScopeForDependent,
                        optimizedThisRun,
                        modelData,
                        rigCalibRegularization,
                        rdfReader,
                        linearize,
                        currentParameters,
                        expressionStatesCache);
}

void RigCalibration::CalibratePredefinedDownstreamWithFittedExpressions(
    const std::map<std::string, Eigen::VectorXf> &fittedParameters,
    const std::set<std::string> &optimizedThisRun,
    std::map<std::string, std::vector<std::string>> predefinedInfluencedExpressionsDownstream,
    const float rigCalibRegularization,
    const std::shared_ptr<ModelData> &modelData,
    const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
    dnac2::RigDefinitionBinaryStreamReader *rdfReader,
    bool linearize,
    std::map<std::string, Eigen::VectorXf> &currentParameters,
    std::map<std::string, Eigen::VectorXf> *expressionStatesCache)
{
    auto fittedModelParameters = fittedParameters;

    // get names of the fitted expressions
    std::vector<std::string> fittedExpressionNames;
    for (const auto &[name, _] : fittedModelParameters)
    {
        // we want to remove the neutral from the fitting process
        if (name == modelData->GetNeutralName())
        {
            continue;
        }

        fittedExpressionNames.push_back(name);
    }

    // if there are no fitted expressions, then just return
    if (fittedExpressionNames.empty())
    {
        return;
    }

    // §17.13 Philosophy A: corrective SM_DOWN is artist-bounded — no rig-walk fallback for
    // dependents, so every propagated dependent is artist-scoped. Non-corrective unchanged.
    // get per parent dependent expressions
    // §26.18: this call used to pass `IsCorrectiveDatabase()` inline as `predefinedOnlyDependents` —
    // the third and least visible of the sites setting that policy, since it never named a variable.
    // A missing artist key now takes the structural default, consistently with every other site.
    std::map<std::string, std::list<std::string>> dependentExpressionsPerParent = CollectPredefinedDependentExpressionsRemoveParents(
        fittedExpressionNames,
        predefinedInfluencedExpressionsDownstream,
        dnaCalibRig,
        rdfReader);

    // Iterate over fitted expressions and save them as parents for their children
    std::map<std::string, std::vector<std::string>> expressionParents;

    for (const auto &perFittedExpressionDependents : dependentExpressionsPerParent)
    {
        const auto &fittedExprName = perFittedExpressionDependents.first;
        const auto &dependentExpressions = perFittedExpressionDependents.second;

        for (const auto &dependent : dependentExpressions)
        {
            expressionParents[dependent].push_back(fittedExprName);
        }
    }

    // put fitted expressions as their own parents
    for (const auto &fittedExprName : fittedExpressionNames)
    {
        expressionParents[fittedExprName].push_back(fittedExprName);
    }

    // G1c per-dependent propagation — see PropagateDependents.
    //
    // PREDEFINED mode: inverted raw artist-influence map is passed in. PropagateDependents
    // uses its presence to dispatch into the PREDEFINED branches of §11.6's rule matrix.
    // §17.13.16: expand phased expressions so PropagateDependents re-derives EVERY phase's params.
    // Without this, phases >0 are written and sculpt-transferred but never propagated, so they retain
    // the scenario-dependent seed from the global identity solve.
    {
        const auto addedPhases = ExpandPhasedParents(nullptr, expressionParents, nullptr,
                                                     modelData->GetModelNames(), rdfReader);
        if (!addedPhases.empty())
        {
            std::string joined;
            for (const auto &n : addedPhases) { joined += n + " "; }
            LOG_INFO("[phase-expand-prop] added {} per-phase propagation entries: [{}]",
                     (int)addedPhases.size(), joined);
        }
    }

    const auto predefinedScopeForDependent = InvertPredefinedInfluenceMap(predefinedInfluencedExpressionsDownstream);
    PropagateDependents(expressionParents,
                        &predefinedScopeForDependent,
                        optimizedThisRun,
                        modelData,
                        rigCalibRegularization,
                        rdfReader,
                        linearize,
                        currentParameters,
                        expressionStatesCache);
}

// collects dependent expressions, but will remove ones that are dependent from another expression in the list
// for example, if both jaw_open and jaw_open_extreme_tgt are in the parent expressions, dependents for jaw_open will
// not contain dependents for jaw_open_extreme_tgt as there is a more direct ancestor for them in the parent expressions
std::map<std::string, std::list<std::string>> RigCalibration::CollectDependentExpressionsRemoveParents(
    const std::vector<std::string> &parentExpressions,
    const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
    dnac2::RigDefinitionBinaryStreamReader *rdfReader)
{
    if (parentExpressions.empty() == true)
    {
        return {};
    }

    // get dependent expression per fitted expression, and later remove dependent if there is a fitted one down the chain
    std::map<std::string, std::list<std::string>> dependentExpressionsPerParent;

    for (int i = 0; i < (int)parentExpressions.size(); ++i)
    {
        auto dependentExprVector = CollectDependentExpressions({ parentExpressions[i] }, dnaCalibRig, rdfReader);

        dependentExpressionsPerParent[parentExpressions[i]] = std::list<std::string>(dependentExprVector.begin(), dependentExprVector.end());
    }

    for (auto it = dependentExpressionsPerParent.begin(); it != dependentExpressionsPerParent.end(); ++it)
    {
        const auto &parentName = it->first;
        const auto &children = it->second;

        for (auto it2 = dependentExpressionsPerParent.begin(); it2 != dependentExpressionsPerParent.end(); ++it2)
        {
            if (it == it2)
            {
                continue;
            }

            auto &dependent = it2->second;

            if (std::find(dependent.begin(), dependent.end(), parentName) != dependent.end())
            {
                // remove parent
                dependent.remove(parentName);

                // remove children
                for (auto cIt = children.begin(); cIt != children.end(); ++cIt)
                {
                    dependent.remove(*cIt);
                }
            }
        }
    }

    return dependentExpressionsPerParent;
}

void RigCalibration::CalibrateDependentExpressionsParamsWithFittedExpressions(const std::map<std::string, Eigen::VectorXf> &fittedParameters,
                                                                              const std::set<std::string> &optimizedThisRun,
                                                                              const float rigCalibRegularization,
                                                                              const std::shared_ptr<ModelData> &modelData,
                                                                              const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
                                                                              dnac2::RigDefinitionBinaryStreamReader *rdfReader,
                                                                              bool linearize,
                                                                              std::map<std::string, Eigen::VectorXf> &currentParameters,
                                                                              std::map<std::string, Eigen::VectorXf> *expressionStatesCache)
{
    auto fittedModelParameters = fittedParameters;

    // get names of the fitted expressions
    std::vector<std::string> fittedExpressionNames;
    for (const auto &[name, _] : fittedModelParameters)
    {
        // we want to remove the neutral from the fitting process
        if (name == modelData->GetNeutralName())
        {
            continue;
        }

        fittedExpressionNames.push_back(name);
    }

    // if there are no fitted expressions, then just return
    if (fittedExpressionNames.empty())
    {
        return;
    }

    // get per parent dependent expressions
    std::map<std::string, std::list<std::string>> dependentExpressionsPerParent = CollectDependentExpressionsRemoveParents(fittedExpressionNames,
                                                                                                                           dnaCalibRig,
                                                                                                                           rdfReader);

    // Iterate over fitted expressions and save them as parents for their children
    std::map<std::string, std::vector<std::string>> expressionParents;

    for (const auto &perFittedExpressionDependents : dependentExpressionsPerParent)
    {
        const auto &fittedExprName = perFittedExpressionDependents.first;
        const auto &dependentExpressions = perFittedExpressionDependents.second;

        for (const auto &dependent : dependentExpressions)
        {
            expressionParents[dependent].push_back(fittedExprName);
        }
    }

    // put fitted expressions as their own parents
    for (const auto &fittedExprName : fittedExpressionNames)
    {
        expressionParents[fittedExprName].push_back(fittedExprName);
    }

    // G1c per-dependent propagation — see PropagateDependents.
    //
    // Non-PREDEFINED mode: predefinedScopeForDependent is nullptr. PropagateDependents
    // uses the null pointer to dispatch into the non-PREDEFINED branches of §11.6's
    // rule matrix (PSD-chain dedup for non-corrective DB; all-addends for corrective DB).
    //
    // §17.13.16: expand phased expressions first so every phase's params are re-derived.
    {
        const auto addedPhases = ExpandPhasedParents(nullptr, expressionParents, nullptr,
                                                     modelData->GetModelNames(), rdfReader);
        if (!addedPhases.empty())
        {
            std::string joined;
            for (const auto &n : addedPhases) { joined += n + " "; }
            LOG_INFO("[phase-expand-prop] added {} per-phase propagation entries: [{}]",
                     (int)addedPhases.size(), joined);
        }
    }

    PropagateDependents(expressionParents,
                        /*predefinedScopeForDependent=*/nullptr,
                        optimizedThisRun,
                        modelData,
                        rigCalibRegularization,
                        rdfReader,
                        linearize,
                        currentParameters,
                        expressionStatesCache);
}

std::map<std::string, std::list<std::string>> RigCalibration::CollectUpstreamExpressionsRemoveParents(
    const std::vector<std::string> &parentExpressions,
    const std::vector<std::string> &allExpressions,
    const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
    dnac2::RigDefinitionBinaryStreamReader *rdfReader)
{
    std::map<std::string, std::list<std::string>> perParentUpstreamExpressions;

    for (const auto &parent : parentExpressions)
    {
        auto upstreamVec = CollectUpstreamExpressions({ parent }, allExpressions, dnaCalibRig, rdfReader);

        perParentUpstreamExpressions[parent] = std::list<std::string>(upstreamVec.begin(), upstreamVec.end());
    }

    for (auto it = perParentUpstreamExpressions.begin(); it != perParentUpstreamExpressions.end(); ++it)
    {
        const auto &parentName = it->first;
        const auto &upstreams = it->second;

        for (auto it2 = perParentUpstreamExpressions.begin(); it2 != perParentUpstreamExpressions.end(); ++it2)
        {
            if (it == it2)
            {
                continue;
            }

            auto &dependent = it2->second;

            if (std::find(dependent.begin(), dependent.end(), parentName) != dependent.end())
            {
                // remove parent
                dependent.remove(parentName);

                // remove children
                for (auto cIt = upstreams.begin(); cIt != upstreams.end(); ++cIt)
                {
                    dependent.remove(*cIt);
                }
            }
        }
    }

    return perParentUpstreamExpressions;
}

void RigCalibration::CalibrateDownstreamAndUpstreamWithFittedExpressions(const std::map<std::string, Eigen::VectorXf> &fittedParameters,
                                                                         const std::set<std::string> &optimizedThisRun,
                                                                         const float rigCalibRegularization,
                                                                         const std::shared_ptr<ModelData> &modelData,
                                                                         const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
                                                                         dnac2::RigDefinitionBinaryStreamReader *rdfReader,
                                                                         bool linearize,
                                                                         std::map<std::string, Eigen::VectorXf> &currentParameters,
                                                                         std::map<std::string, Eigen::VectorXf> *expressionStatesCache)
{
    auto fittedModelParameters = fittedParameters;

    // get names of the fitted expressions
    std::vector<std::string> fittedExpressionNames;
    for (const auto &[name, _] : fittedModelParameters)
    {
        // we want to remove the neutral from the fitting process
        if (name == modelData->GetNeutralName())
        {
            continue;
        }

        fittedExpressionNames.push_back(name);
    }

    // if there are no fitted expressions, then just return
    if (fittedExpressionNames.empty())
    {
        return;
    }

    // now collect upstream expressions
    std::map<std::string, std::list<std::string>> upstreamExpressions = CollectUpstreamExpressionsRemoveParents(fittedExpressionNames,
                                                                                                                modelData->GetModelNames(),
                                                                                                                dnaCalibRig,
                                                                                                                rdfReader);

    // If an expression is downstream to some fitted expression, it will be calibrated with the fitted one, not through the upstream branch. Thus
    // we should remove upstreams that are downstream to any fitted expressions
    std::map<std::string, std::list<std::string>> dependentExpressionsPerParentForRemoval = CollectDependentExpressionsRemoveParents(
        fittedExpressionNames,
        dnaCalibRig,
        rdfReader);

    for (auto itDown = dependentExpressionsPerParentForRemoval.begin(); itDown != dependentExpressionsPerParentForRemoval.end(); ++itDown)
    {
        const auto &downstreams = itDown->second;
        for (const auto &downstreamExpr : downstreams)
        {
            for (auto itUp = upstreamExpressions.begin(); itUp != upstreamExpressions.end(); ++itUp)
            {
                // no need to check for same parent expression
                if (itDown->first == itUp->first)
                {
                    continue;
                }

                auto &upstreams = itUp->second;

                for (const auto &upstreamExpr : upstreams)
                {
                    if (downstreamExpr == upstreamExpr)
                    {
                        upstreams.remove(upstreamExpr);
                        break;
                    }
                }
            }
        }
    }

    // all expressions that will be used to get children
    std::vector<std::string> allExpreForChildrenSearch = fittedExpressionNames;
    for (auto it = upstreamExpressions.begin(); it != upstreamExpressions.end(); ++it)
    {
        const auto &dependents = it->second;

        for (auto it2 = dependents.begin(); it2 != dependents.end(); ++it2)
        {
            allExpreForChildrenSearch.push_back(*it2);
        }
    }

    // get per parent dependent expressions
    std::map<std::string, std::list<std::string>> dependentExpressionsPerParent = CollectDependentExpressionsRemoveParents(allExpreForChildrenSearch,
                                                                                                                           dnaCalibRig,
                                                                                                                           rdfReader);

    // check if a downwards expression is already in a downstream from a fitted expression. if so, remove it from
    // dependent expression that came from an upstream branch
    for (auto itDown = dependentExpressionsPerParentForRemoval.begin(); itDown != dependentExpressionsPerParentForRemoval.end(); ++itDown)
    {
        const auto &downstreams = itDown->second;
        for (const auto &downstreamExpr : downstreams)
        {
            for (auto itUpDown = dependentExpressionsPerParent.begin(); itUpDown != dependentExpressionsPerParent.end(); ++itUpDown)
            {
                // expressions that are downstream from fitted expressions will not be removed
                if (std::find(fittedExpressionNames.begin(), fittedExpressionNames.end(), itUpDown->first) != fittedExpressionNames.end())
                {
                    continue;
                }

                auto &upDownstream = itUpDown->second;

                for (const auto &upDownstreamExpr : upDownstream)
                {
                    if (downstreamExpr == upDownstreamExpr)
                    {
                        upDownstream.remove(upDownstreamExpr);
                        break;
                    }
                }
            }
        }
    }

    // Iterate over fitted expressions and save them as parents for their children
    std::map<std::string, std::vector<std::string>> expressionParents;
    for (const auto &perFittedExpressionDependents : dependentExpressionsPerParent)
    {
        const auto &fittedExprName = perFittedExpressionDependents.first;
        const auto &dependentExpressions = perFittedExpressionDependents.second;

        bool isDependent = false;
        std::vector<std::string> parentName;
        for (auto it = upstreamExpressions.begin(); it != upstreamExpressions.end(); ++it)
        {
            const auto &parent = it->first;
            const auto &perExprDependents = it->second;

            for (auto it2 = perExprDependents.begin(); it2 != perExprDependents.end(); ++it2)
            {
                if (*it2 == fittedExprName)
                {
                    isDependent = true;
                    parentName.push_back(parent);
                }
            }
        }

        for (const auto &dependent : dependentExpressions)
        {
            if (isDependent == true)
            {
                for (const auto &expr : parentName)
                {
                    expressionParents[dependent].push_back(expr);
                }
            }
            else
            {
                expressionParents[dependent].push_back(fittedExprName);
            }
        }

        // put fitted expressions as their own parents
        if (isDependent == true)
        {
            for (const auto &expr : parentName)
            {
                expressionParents[fittedExprName].push_back(expr);
            }
        }
        else
        {
            expressionParents[fittedExprName].push_back(fittedExprName);
        }
    }

    // G1c per-dependent propagation — see PropagateDependents.
    //
    // Non-PREDEFINED (DOWNSTREAM_AND_UPSTREAM auto-discovery) mode: predefinedScopeForDependent
    // is nullptr. PropagateDependents dispatches into the non-PREDEFINED branches of
    // §11.6's rule matrix.
    //
    // §17.13.16: expand phased expressions first so every phase's params are re-derived.
    {
        const auto addedPhases = ExpandPhasedParents(nullptr, expressionParents, nullptr,
                                                     modelData->GetModelNames(), rdfReader);
        if (!addedPhases.empty())
        {
            std::string joined;
            for (const auto &n : addedPhases) { joined += n + " "; }
            LOG_INFO("[phase-expand-prop] added {} per-phase propagation entries: [{}]",
                     (int)addedPhases.size(), joined);
        }
    }

    PropagateDependents(expressionParents,
                        /*predefinedScopeForDependent=*/nullptr,
                        optimizedThisRun,
                        modelData,
                        rigCalibRegularization,
                        rdfReader,
                        linearize,
                        currentParameters,
                        expressionStatesCache);
}

// =============================================================================
// G1b helpers — internal to the FitExpressions dispatcher. Kept file-static so
// they do not leak into the public RigCalibration API. See design doc §16
// (G1b) for the role each helper plays in the dispatcher.
// =============================================================================
namespace
{
    // Resolve the PSD addend list of a *corrective Target* expression in a corrective DB.
    //
    // Returns:
    //   - Empty vector for Main expressions (Mains have no PSD addends).
    //   - Vector of (addendModelName, multiplier) pairs for Target expressions, where
    //     `addendModelName` is the Target-expression model name in the DB (parent Correctives
    //     are addressed by their owning-Target name, mirroring the convention used by
    //     `RigCalibration::EvaluateModels`'s corrective-to-target reconstruction).
    //
    // Throws `CARBON_CRITICAL` on any inconsistency (missing PSD def for a Target, phased
    // addend, addend not present in the DB, etc.) so problems surface loudly rather than
    // producing silently degraded fits.
    std::vector<std::pair<std::string, float>> ResolveCorrectivePsdAddends(
        const std::string &targetModelName,
        const std::map<std::string, std::pair<int, int>> &nameToRdfIndex,
        const std::map<std::pair<uint16_t, int>, std::string> &rdfIndexPhaseToModelName,
        const std::map<uint16_t, uint16_t> &targetToPsdDef,
        dnac2::RigDefinitionBinaryStreamReader *rdfReader)
    {
        auto nameIt = nameToRdfIndex.find(targetModelName);
        if (nameIt == nameToRdfIndex.end())
        {
            CARBON_CRITICAL("ResolveCorrectivePsdAddends: model '{}' has no RDF mapping", targetModelName);
        }
        uint16_t exprIndex = static_cast<uint16_t>(nameIt->second.first);
        auto exprType = rdfReader->getExpressionType(exprIndex);

        if (exprType == rdf::ExpressionType::Main)
        {
            return {};
        }
        if (exprType != rdf::ExpressionType::Target)
        {
            CARBON_CRITICAL("ResolveCorrectivePsdAddends: expression '{}' (index {}) has unexpected type {} "
                            "(only Main and Target are supported)",
                            targetModelName, exprIndex, static_cast<int>(exprType));
        }

        auto psdIt = targetToPsdDef.find(exprIndex);
        if (psdIt == targetToPsdDef.end())
        {
            CARBON_CRITICAL("ResolveCorrectivePsdAddends: Target '{}' (index {}) has no PSD definition",
                            targetModelName, exprIndex);
        }

        uint16_t psdDefIndex = psdIt->second;
        uint16_t complexIdx = rdfReader->getPSDDefinitionComplexExpressionIndex(psdDefIndex);
        uint16_t funcIdx = rdfReader->getExpressionFunctionIndex(complexIdx);

        auto addendIndices = rdfReader->getSumExpressionFunctionExpressionIndicesWithCorrectives(funcIdx);
        auto addendMultipliers = rdfReader->getSumExpressionFunctionMultipliersWithCorrectives(funcIdx);
        if (addendIndices.size() != addendMultipliers.size())
        {
            CARBON_CRITICAL("ResolveCorrectivePsdAddends: addend indices ({}) and multipliers ({}) size mismatch "
                            "for Target '{}'",
                            addendIndices.size(), addendMultipliers.size(), targetModelName);
        }

        std::vector<std::pair<std::string, float>> result;
        result.reserve(addendIndices.size());

        for (uint16_t a = 0; a < addendIndices.size(); ++a)
        {
            const uint16_t addendRdfIdx = addendIndices[a];
            const float multiplier = addendMultipliers[a];
            const auto addendType = rdfReader->getExpressionType(addendRdfIdx);

            std::string addendModelName;
            if (addendType == rdf::ExpressionType::Main)
            {
                if (rdfReader->getExpressionPhaseCount(addendRdfIdx) > 1)
                {
                    CARBON_CRITICAL("ResolveCorrectivePsdAddends: phased Main addend '{}' (index {}) of "
                                    "Target '{}' (index {}) — phased addends are not supported",
                                    std::string(rdfReader->getExpressionName(addendRdfIdx)), addendRdfIdx,
                                    targetModelName, exprIndex);
                }
                auto key = std::make_pair(addendRdfIdx, 0);
                auto it = rdfIndexPhaseToModelName.find(key);
                if (it == rdfIndexPhaseToModelName.end())
                {
                    CARBON_CRITICAL("ResolveCorrectivePsdAddends: Main addend '{}' (index {}) of Target '{}' "
                                    "(index {}) is not present in the DB model list",
                                    std::string(rdfReader->getExpressionName(addendRdfIdx)), addendRdfIdx,
                                    targetModelName, exprIndex);
                }
                addendModelName = it->second;
            }
            else if (addendType == rdf::ExpressionType::Corrective)
            {
                // Corrective addends are addressed by their owning-Target model name (same
                // convention as in EvaluateModels' corrective-to-target reconstruction).
                uint16_t corrFuncIdx = rdfReader->getExpressionFunctionIndex(addendRdfIdx);

                // §26.3: only a Subtract-function corrective HAS a minuend. Of the 849 Corrective-type
                // expressions in the def6 rig, just 254 are Subtract (`*_cor`, one per Target); the other
                // 595 are Split children of those (`*_L`, `*_R`, and four-way `*_INL/INR/OUTL/OUTR`).
                // Reading a Subtract minuend out of a Split function would resolve to an unrelated
                // expression, silently. No sum currently contains a Split child — verified indirectly,
                // since the per-depth engine's de-duplicated addend counts match the joint engine's
                // non-deduplicated ones for every target the sweep exercises — but nothing enforced it.
                if (rdfReader->getExpressionFunctionType(addendRdfIdx) != rdf::ExpressionFunctionType::Subtract)
                {
                    CARBON_CRITICAL("ResolveCorrectivePsdAddends: Corrective addend '{}' (index {}) of Target "
                                    "'{}' has function type {}, not Subtract, so it has no minuend to resolve "
                                    "an owning Target from. Split children of a corrective are not supported "
                                    "as addends (§26.3).",
                                    std::string(rdfReader->getExpressionName(addendRdfIdx)), addendRdfIdx,
                                    targetModelName,
                                    static_cast<int>(rdfReader->getExpressionFunctionType(addendRdfIdx)));
                }

                uint16_t corrTargetIdx = rdfReader->getSubtractExpressionFunctionMinuendExpressionIndex(corrFuncIdx);

                if (rdfReader->getExpressionPhaseCount(corrTargetIdx) > 1)
                {
                    CARBON_CRITICAL("ResolveCorrectivePsdAddends: phased Target '{}' (index {}) used as "
                                    "corrective addend of Target '{}' (index {}) — phased addends are "
                                    "not supported",
                                    std::string(rdfReader->getExpressionName(corrTargetIdx)), corrTargetIdx,
                                    targetModelName, exprIndex);
                }
                auto key = std::make_pair(corrTargetIdx, 0);
                auto it = rdfIndexPhaseToModelName.find(key);
                if (it == rdfIndexPhaseToModelName.end())
                {
                    CARBON_CRITICAL("ResolveCorrectivePsdAddends: Corrective addend's owning Target '{}' "
                                    "(index {}) of Target '{}' (index {}) is not present in the DB model list",
                                    std::string(rdfReader->getExpressionName(corrTargetIdx)), corrTargetIdx,
                                    targetModelName, exprIndex);
                }
                addendModelName = it->second;
            }
            else
            {
                CARBON_CRITICAL("ResolveCorrectivePsdAddends: addend '{}' (index {}) of Target '{}' has "
                                "unsupported type {} (only Main and Corrective are supported)",
                                std::string(rdfReader->getExpressionName(addendRdfIdx)), addendRdfIdx,
                                targetModelName, static_cast<int>(addendType));
            }

            result.emplace_back(std::move(addendModelName), multiplier);
        }

        return result;
    }

    // Memo for ComputeTargetPsdDepth: the resolved depth per expression, plus the chain currently
    // being resolved. `path` exists only so a cyclic PSD graph can be reported with the cycle named
    // rather than overflowing the stack (§26.11); it is empty whenever the function is not recursing.
    struct PsdDepthMemo
    {
        std::map<std::string, int> depth;
        std::vector<std::string> path;
    };

    // Compute the PSD depth of a target:
    //   Main expression:                            depth = 1.
    //   Target with all-Main addends only:          depth = 2.
    //   Target with at least one Corrective addend: depth = 1 + max(depth of Corrective addends).
    //
    // Memoizes via `memo.depth`. Throws via the underlying `ResolveCorrectivePsdAddends` on any
    // inconsistency, and on a cyclic graph (§26.11).
    //
    // The depth ordering is what lets the dispatcher process levels strictly in order:
    // when we fit a target at depth d, every Corrective addend it references (depth < d) has
    // already had its PCA params written back to `expressionStates`, so freezing the addend
    // at the cache value is well-defined.
    int ComputeTargetPsdDepth(
        const std::string &targetModelName,
        const std::map<std::string, std::pair<int, int>> &nameToRdfIndex,
        const std::map<std::pair<uint16_t, int>, std::string> &rdfIndexPhaseToModelName,
        const std::map<uint16_t, uint16_t> &targetToPsdDef,
        dnac2::RigDefinitionBinaryStreamReader *rdfReader,
        PsdDepthMemo &memo)
    {
        auto &depthCache = memo.depth;

        auto cached = depthCache.find(targetModelName);
        if (cached != depthCache.end())
        {
            return cached->second;
        }

        // §26.11: the memo is written only *after* the recursion returns, so it cannot break a cycle —
        // a cyclic PSD graph would recurse until the stack died, reporting nothing about which
        // expressions formed the loop. Carrying the path costs a short linear scan (paths are a handful
        // deep) and turns that into a message naming the cycle. This function is also what guarantees an
        // addend is always strictly shallower than its target, which is what makes §26.2 unreachable.
        if (std::find(memo.path.begin(), memo.path.end(), targetModelName) != memo.path.end())
        {
            std::string cycle;
            bool inCycle = false;
            for (const auto &n : memo.path)
            {
                if (n == targetModelName) { inCycle = true; }
                if (inCycle) { cycle += n + " -> "; }
            }
            cycle += targetModelName;
            CARBON_CRITICAL("ComputeTargetPsdDepth: cyclic PSD graph — '{}' is its own ancestor. Cycle: {}",
                            targetModelName, cycle);
        }
        memo.path.push_back(targetModelName);
        struct PathPop
        {
            std::vector<std::string> *p;
            ~PathPop() { p->pop_back(); }
        } pathPop { &memo.path };

        auto nameIt = nameToRdfIndex.find(targetModelName);
        if (nameIt == nameToRdfIndex.end())
        {
            CARBON_CRITICAL("ComputeTargetPsdDepth: model '{}' has no RDF mapping", targetModelName);
        }
        uint16_t exprIndex = static_cast<uint16_t>(nameIt->second.first);
        auto exprType = rdfReader->getExpressionType(exprIndex);

        if (exprType == rdf::ExpressionType::Main)
        {
            depthCache[targetModelName] = 1;
            return 1;
        }

        auto addends = ResolveCorrectivePsdAddends(
            targetModelName, nameToRdfIndex, rdfIndexPhaseToModelName, targetToPsdDef, rdfReader);

        int maxCorrectiveAddendDepth = 0;
        for (const auto &[addendName, multiplier] : addends)
        {
            (void)multiplier;
            int d = ComputeTargetPsdDepth(
                addendName, nameToRdfIndex, rdfIndexPhaseToModelName, targetToPsdDef, rdfReader, memo);
            if (d > 1 && d > maxCorrectiveAddendDepth)
            {
                maxCorrectiveAddendDepth = d;
            }
        }

        // depth = max(2, 1 + maxCorrectiveAddendDepth). Targets with only Main addends are
        // depth 2; adding a depth-2 corrective addend bumps to depth 3, etc.
        int depth = std::max(2, 1 + maxCorrectiveAddendDepth);
        depthCache[targetModelName] = depth;
        return depth;
    }

    // Inverts predefinedInfluencedExpressionsDownstream (ancestor → dependents) into
    // (dependent → ancestors) — see forward-declaration comment for why we invert the
    // RAW map and not the post-`CollectPredefinedDependentExpressionsRemoveParents`
    // pruned one. Cheap; runs once per PREDEFINED call.
    std::map<std::string, std::vector<std::string>> InvertPredefinedInfluenceMap(
        const std::map<std::string, std::vector<std::string>> &predefinedInfluencedExpressionsDownstream)
    {
        std::map<std::string, std::vector<std::string>> inverted;
        for (const auto &[ancestor, dependents] : predefinedInfluencedExpressionsDownstream)
        {
            for (const auto &dep : dependents)
            {
                inverted[dep].push_back(ancestor);
            }
        }
        return inverted;
    }

    // Returns the transitive set of PSD addend names below `name` (excluding `name`
    // itself). For a Main: empty. For a Target: union over each direct addend of
    // {direct addend} ∪ {its transitive chain}. Memoizes via `chainCache` so the
    // per-call DAG walk is amortized O(edges) regardless of how many addends share
    // overlapping subtrees.
    //
    // Used by the non-corrective non-PREDEFINED dedup helper (§11.6 cell 1) to test
    // "is X already represented inside another addend's full-shape PCA?".
    const std::set<std::string> &GetTransitivePsdChain(
        const std::string &name,
        const std::map<std::string, std::pair<int, int>> &nameToRdfIndex,
        const std::map<std::pair<uint16_t, int>, std::string> &rdfIndexPhaseToModelName,
        const std::map<uint16_t, uint16_t> &targetToPsdDef,
        dnac2::RigDefinitionBinaryStreamReader *rdfReader,
        std::map<std::string, std::set<std::string>> &chainCache)
    {
        auto cacheIt = chainCache.find(name);
        if (cacheIt != chainCache.end())
        {
            return cacheIt->second;
        }

        std::set<std::string> chain;

        auto nameIt = nameToRdfIndex.find(name);
        if (nameIt != nameToRdfIndex.end())
        {
            const auto exprType = rdfReader->getExpressionType(static_cast<uint16_t>(nameIt->second.first));
            if (exprType == rdf::ExpressionType::Target)
            {
                try
                {
                    const auto directAddends = ResolveCorrectivePsdAddends(
                        name, nameToRdfIndex, rdfIndexPhaseToModelName, targetToPsdDef, rdfReader);
                    for (const auto &[childName, mult] : directAddends)
                    {
                        (void)mult;
                        if (childName == name)
                        {
                            continue; // self-reference (corrective DB convention); skip
                        }
                        chain.insert(childName);
                        const auto &childChain = GetTransitivePsdChain(
                            childName, nameToRdfIndex, rdfIndexPhaseToModelName, targetToPsdDef,
                            rdfReader, chainCache);
                        chain.insert(childChain.begin(), childChain.end());
                    }
                }
                catch (const std::exception &)
                {
                    // No PSD definition for this Target — should not happen for valid DBs,
                    // but we tolerate it to avoid masking the real error elsewhere.
                }
            }
        }

        auto inserted = chainCache.emplace(name, std::move(chain));
        return inserted.first->second;
    }

    // §11.6 cell 1 (non-corrective DB, non-PREDEFINED) dedup helper.
    //
    // Terminology used below:
    //   - pNorm = L2 norm of an expression's PCA parameter vector p, i.e. ||p||_2 =
    //             sqrt(sum p_i^2). Small pNorm ≈ population-mean shape; large pNorm
    //             ≈ heavily actor-specific shape. Used here to characterise the
    //             cache-value magnitudes that flow into the LS gene-code solve.
    //   - PSD chain = the transitive set of addends a Target's PSD sum-function
    //                 references (Mains + child Correctives + their Correctives' …),
    //                 walked via ResolveCorrectivePsdAddends.
    //
    // Drop any addend X whose name appears in another addend's transitive PSD chain.
    // Justification: in non-corrective DB the Target PCA models encode the full target
    // shape (sum of PSD addends + delta), so a Main addend whose contribution is already
    // present in another Target addend's full-shape PCA is redundant. Concretely for the
    // 06a failure case: ResolveCorrectivePsdAddends("McornerPull_Jopen_tgt") returns
    // {mouth_cornerPull_left, mouth_cornerPull_right, jaw_open, mouth_cornerPull_tgt};
    // mouth_cornerPull_tgt's PSD chain is {left, right}, so left and right are dropped,
    // leaving {jaw_open, mouth_cornerPull_tgt} — which matches the baseline 06a constraint
    // set and resolves the autorig-L/R-pNorm domination observed in the original sweep.
    std::vector<std::pair<std::string, float>> DedupRedundantAddends(
        const std::vector<std::pair<std::string, float>> &addends,
        const std::map<std::string, std::pair<int, int>> &nameToRdfIndex,
        const std::map<std::pair<uint16_t, int>, std::string> &rdfIndexPhaseToModelName,
        const std::map<uint16_t, uint16_t> &targetToPsdDef,
        dnac2::RigDefinitionBinaryStreamReader *rdfReader)
    {
        std::map<std::string, std::set<std::string>> chainCache;
        std::set<std::string> shadowedNames;
        for (const auto &[name, mult] : addends)
        {
            (void)mult;
            const auto &chain = GetTransitivePsdChain(
                name, nameToRdfIndex, rdfIndexPhaseToModelName, targetToPsdDef, rdfReader, chainCache);
            shadowedNames.insert(chain.begin(), chain.end());
        }

        std::vector<std::pair<std::string, float>> result;
        result.reserve(addends.size());
        for (const auto &ap : addends)
        {
            if (shadowedNames.count(ap.first) == 0)
            {
                result.push_back(ap);
            }
        }
        return result;
    }

    // -------------------------------------------------------------------------
    // G1c per-dependent / per-combo propagation helper.
    //
    // The four Calibrate*WithFittedExpressions functions all share the same body
    // after they've determined their scope (`expressionParents` map). This helper
    // implements that body once, with the constraint-set rule matrix from
    // design-rig-calibration-corrective.md §11.6.
    //
    // §24.5 — propagation's contract. One honest test replaces three proxies:
    //
    //   An expression is skipped if and only if the FIT already determined its value
    //   (`optimizedThisRun`), or there is nothing to derive it from.
    //
    // The three proxies this replaces were each right for the population their author had in mind and
    // wrong for another: `fittedParameters.count(D)` missed co-optimized addends; `isMainExpression(D)
    // && isCorrectiveDb` was a *type* test standing in for "was co-optimized"; and the artist-scope
    // map-miss was a *map-miss* standing in for the same thing. A co-optimized corrective matched none
    // of the three, and was re-derived — its fitted value discarded. That was invisible only because
    // the identity seed overwrote it anyway (§17.13.20); under §24's single store it would be visible
    // damage, which is why §24.3's seeding change and this test must land together.
    //
    // Dispatch on `(isCorrectiveDb, predefinedScopeForDependent != nullptr)`:
    //   - Main dependent (no PSD addends; only appears in D&U-mode scopes):
    //     * Corrective DB: nothing to derive from — a Main has no addends. Logged and skipped.
    //       In practice the D&U fit co-optimizes these, so they are usually skipped as `optimized`
    //       before reaching here; the log distinguishes the two cases.
    //     * Non-corrective DB: today's combo logic, live-state reads. Mains sharing
    //       the same combo are grouped into a single CalibrateExpressionsAndSkinning
    //       call. Independent of mode.
    //   - Corrective Target dependent (has PSD addends): the four §11.6 cells:
    //     * Non-corrective DB + non-PREDEFINED: PSD addends with DedupRedundantAddends
    //       applied (drop addends whose contribution is already represented inside
    //       another addend's full-shape PCA). cache value: fitted if fitted, autorig
    //       otherwise.
    //     * Non-corrective DB + PREDEFINED: `expressionParents[D]` directly (skip the
    //       PSD-addend lookup entirely). This is the legacy convention restored:
    //       fitted artist-scoped ancestors only. Preserves byte-identity with the
    //       pre-G1c PREDEFINED baselines for the 07-family scenarios.
    //     * Corrective DB + non-PREDEFINED: all PSD addends, no dedup (addends are
    //       complementary in corrective DB: Mains carry linear content, Correctives
    //       carry the delta). cache value: fitted if fitted, autorig otherwise.
    //     * Corrective DB + PREDEFINED: **no such cell.** §17.13.10 collapsed the old
    //       Cell 4 (PSD addends ∩ artist scope) into Cell 3 and §24.5 removed its last
    //       remnant, so a corrective Target is grounded in all its PSD addends whether
    //       or not the caller is a PREDEFINED variant. `predefinedScopeForDependent` is
    //       never dereferenced on the corrective path. (§26.1: this entry described
    //       Cell 4 as live long after it was deleted — and Cell 4's absence is what
    //       justifies §26.18 deleting the artist-scope flags, so a reader trusting the
    //       old text would have had every reason to put them back.)
    //
    //   - Order: Mains first (depth 1, no addends), then Correctives in PSD-depth
    //     ascending order (so a Corrective at depth N sees its lower-depth
    //     dependents already propagated in the cache).
    //   - Live state: reads go to *expressionStatesCache (G1d-ingested + G1b fit
    //     updates + any prior G1c propagation); writes go to BOTH
    //     *expressionStatesCache and currentParameters (so deeper-depth processing
    //     sees the update, and the returned expressionModeParameters reflects it).
    //
    // Every error path is CARBON_CRITICAL — design doc §11.4 + user preference is
    // "no silent fails".
    void PropagateDependents(
        const std::map<std::string, std::vector<std::string>> &expressionParents,
        const std::map<std::string, std::vector<std::string>> *predefinedScopeForDependent,
        const std::set<std::string> &optimizedThisRun,
        const std::shared_ptr<ModelData> &modelData,
        float rigCalibRegularization,
        dnac2::RigDefinitionBinaryStreamReader *rdfReader,
        bool linearize,
        std::map<std::string, Eigen::VectorXf> &currentParameters,
        std::map<std::string, Eigen::VectorXf> *expressionStatesCache)
    {
        if (expressionParents.empty())
        {
            LOG_INFO("[prop-summary] nothing to propagate (empty parents map)");
            return;
        }
        if (rdfReader == nullptr)
        {
            CARBON_CRITICAL("PropagateDependents: rdfReader is null — required for PSD-addend lookup");
        }
        if (expressionStatesCache == nullptr)
        {
            CARBON_CRITICAL("PropagateDependents: expressionStatesCache is null — required to source "
                            "live-state PCA params for each dependent's PSD addends "
                            "(G1d ingestion must have run)");
        }
        auto &cache = *expressionStatesCache;

        // PSD lookup caches (built once per call).
        const auto &allModelNames = modelData->GetModelNames();
        const auto nameToRdfIndex = RigCalibration::ExpressionNameToRdfIndexMap(allModelNames, rdfReader);

        std::map<std::pair<uint16_t, int>, std::string> rdfIndexPhaseToModelName;
        for (const auto &[name, indexAndPhase] : nameToRdfIndex)
        {
            rdfIndexPhaseToModelName[{static_cast<uint16_t>(indexAndPhase.first), indexAndPhase.second}] = name;
        }

        std::map<uint16_t, uint16_t> targetToPsdDef;
        const uint16_t psdCount = rdfReader->getPSDDefinitionCount();
        for (uint16_t p = 0; p < psdCount; ++p)
        {
            targetToPsdDef[rdfReader->getPSDDefinitionTargetExpressionIndex(p)] = p;
        }

        PsdDepthMemo depthMemo;
        const bool isCorrectiveDb = modelData->IsCorrectiveDatabase();
        const std::string &neutralName = modelData->GetNeutralName();

        auto isMainExpression = [&](const std::string &name) -> bool
        {
            auto it = nameToRdfIndex.find(name);
            if (it == nameToRdfIndex.end())
            {
                CARBON_CRITICAL("PropagateDependents: expression '{}' has no RDF mapping", name);
            }
            return rdfReader->getExpressionType(static_cast<uint16_t>(it->second.first))
                == rdf::ExpressionType::Main;
        };

        auto readCacheOrCrash = [&](const std::string &name) -> const Eigen::VectorXf &
        {
            auto it = cache.find(name);
            if (it == cache.end())
            {
                CARBON_CRITICAL("PropagateDependents: expression '{}' missing from expressionStatesCache "
                                "(G1d ingestion did not cover it, or the cache was not refreshed after a "
                                "DNA reload)", name);
            }
            return it->second;
        };

        // --- PCA-propagation report (design §24.7) ---
        //
        // Records, per expression in the parents map, whether propagation actually re-derived its PCA
        // parameters and — when it did not — WHY. Two of the reasons below are the proxies §24.5 replaces
        // with a single "was this optimized by the fit" test, so this log is also the before/after
        // evidence for that change.
        //
        // This is the authoritative statement of *PCA* parentage. The write path's `[calib-ledger]`
        // reports *sculpt* parentage, which is a different relation; conflating the two cost a wrong
        // hypothesis during the §17.13.20 investigation (§23.8).
        std::vector<std::string> derivedNames;
        std::map<std::string, std::vector<std::string>> skippedByReason;
        auto noteSkip = [&](const std::string &name, const char *reason)
        {
            skippedByReason[reason].push_back(name);
        };

        // --- Classify dependents into Mains-by-combo and Correctives-by-depth ---
        std::map<std::vector<std::string>, std::vector<std::string>> mainsByCombo;
        std::map<int, std::vector<std::string>> correctivesByDepth;

        for (const auto &[D, parents] : expressionParents)
        {
            if (optimizedThisRun.count(D))
            {
                // §24.5, the only skip that carries authority: the fit determined this value, so the
                // cache already holds the truth for it and re-deriving would discard the fit.
                //
                // D19 NOTE (port section 15.5z): this replaces `fittedParameters.count(D)`, and on a
                // NON-CORRECTIVE database the two are the same set, so the swap is inert there rather
                // than merely believed to be. `FitExpressions` inserts exactly `fittingExprNames` into
                // `optimizedNames`, and `CalibrateExpressionsParameters` builds `fittedParameters` by
                // iterating that same list; only the two corrective engines add co-optimized addends,
                // and the G1b dispatch puts both behind `IsCorrectiveDatabase()`.
                noteSkip(D, "optimized-by-fit");
                continue;
            }
            if (D == neutralName)
            {
                noteSkip(D, "neutral");
                continue;
            }
            // DELIBERATE DEVIATION FROM THE SOURCE COMMIT (deviation D19, port section 15.5h).
            //
            // The fork sends only Mains through the per-combo pass and routes every Corrective through the
            // depth-ordered branch below, for BOTH database types. That changes non-corrective output: the
            // fork's own 52-scenario sweep recorded 16 scenarios differing by +2% to +15%, all of them the
            // DOWN* non-PREDEFINED modes that land in Cell 1. It also ships a known distortion from Cell 1
            // (01g and 05h, McornerPull_Jopen_tgt) which the fork attributes to a ~100x pNorm asymmetry
            // between fitted and autorig addends in the same constraint set.
            //
            // The legacy code this commit replaces made NO Main/Corrective distinction - every dependent went
            // through one per-combo solve. So sending all non-corrective dependents down the per-combo pass
            // IS the main branch's behaviour, and it is why this is a guard rather than a rewrite. Cells 1 and 2
            // become unreachable for non-corrective databases; they are kept, not deleted, so that the four
            // later commits which rework Cells 3 and 4 still apply.
            //
            // Equivalence rests on Fix C (see CalibrateParametersWithFittedExpressions above), which syncs
            // fitted values into the cache: the legacy body read `fittedModelParameters[parent]` while this
            // pass reads the cache, and Fix C is what makes those the same value. Without it, every
            // non-corrective run would CARBON_CRITICAL in readCacheOrCrash on the first parent.
            if (isMainExpression(D) || !isCorrectiveDb)
            {
                if (isCorrectiveDb)
                {
                    // A Main on a corrective DB has no PSD addends, so there is genuinely nothing to
                    // derive it from. Reaching here means the fit did NOT co-optimize it, which is
                    // worth seeing in the log rather than passing over in silence: it is left at
                    // whatever the cache holds.
                    noteSkip(D, "main-nothing-to-derive-from");
                    continue;
                }
                if (parents.empty())
                {
                    CARBON_CRITICAL("PropagateDependents: upstream Main '{}' has an empty parent list — "
                                    "scope-determination bug (cannot determine any constraint for it)", D);
                }
                std::vector<std::string> combo = parents;
                std::sort(combo.begin(), combo.end());
                combo.erase(std::unique(combo.begin(), combo.end()), combo.end());
                mainsByCombo[combo].push_back(D);
            }
            else
            {
                const int depth = ComputeTargetPsdDepth(
                    D, nameToRdfIndex, rdfIndexPhaseToModelName, targetToPsdDef, rdfReader, depthMemo);
                correctivesByDepth[depth].push_back(D);
            }
        }

        // --- Mains first (no PSD addends, no inter-Main dependencies). ---
        //
        // Sequential across combos so the cache's std::map isn't written to
        // concurrently. Different combos write to disjoint keys, but the map's
        // red-black tree isn't thread-safe under concurrent inserts. The Mains
        // pass is small in practice (few combos), so sequential is fine.
        for (const auto &[combo, mains] : mainsByCombo)
        {
            std::map<std::string, Eigen::VectorXf> parentsParameters;
            for (const auto &parent : combo)
            {
                parentsParameters[parent] = readCacheOrCrash(parent);
            }
            auto calibrated = RigCalibration::CalibrateExpressionsAndSkinning(
                modelData, parentsParameters, rigCalibRegularization, linearize);
            for (const auto &M : mains)
            {
                auto cIt = calibrated.find(M);
                if (cIt == calibrated.end())
                {
                    CARBON_CRITICAL("PropagateDependents: Main '{}' missing from "
                                    "CalibrateExpressionsAndSkinning result", M);
                }
                currentParameters[M] = cIt->second;
                cache[M] = cIt->second;
                derivedNames.push_back(M);
            }
        }

        // --- Correctives in PSD-depth ascending order. ---
        //
        // Each Corrective gets its own CalibrateExpressionsAndSkinning call because
        // their PSD-addend sets are typically distinct. Sequential within a depth
        // for the same std::map thread-safety reason as above; safe to parallelize
        // later (writes are to disjoint keys).
        const bool isPredefined = (predefinedScopeForDependent != nullptr);
        for (auto &[depth, deps] : correctivesByDepth)
        {
            (void)depth;
            for (const auto &D : deps)
            {
                // §11.6 dispatch: build the effective constraint addend list per the
                // (isCorrectiveDb, isPredefined) cell. Multipliers are not consumed
                // downstream (CalibrateExpressionsAndSkinning takes a name → params map),
                // but we keep the (name, multiplier) pair shape for cross-cell uniformity.
                std::vector<std::pair<std::string, float>> effectiveAddends;

                if (!isCorrectiveDb && isPredefined)
                {
                    // Cell 2: non-corrective PREDEFINED — restore legacy behavior. Use
                    // expressionParents[D] directly (artist-scoped fitted ancestors only,
                    // already curated by CollectPredefinedDependentExpressionsRemoveParents
                    // upstream). Skip the PSD-addend lookup entirely.
                    auto parentsIt = expressionParents.find(D);
                    if (parentsIt == expressionParents.end() || parentsIt->second.empty())
                    {
                        CARBON_CRITICAL("PropagateDependents: dependent '{}' has no expressionParents "
                                        "in non-corrective PREDEFINED mode — scope-determination bug",
                                        D);
                    }
                    effectiveAddends.reserve(parentsIt->second.size());
                    for (const auto &p : parentsIt->second)
                    {
                        effectiveAddends.emplace_back(p, 1.0f);
                    }
                }
                else
                {
                    // Cells 1, 3, 4: start from the full PSD addend list, then apply
                    // per-cell filtering.
                    auto addends = ResolveCorrectivePsdAddends(
                        D, nameToRdfIndex, rdfIndexPhaseToModelName, targetToPsdDef, rdfReader);
                    if (addends.empty())
                    {
                        CARBON_CRITICAL("PropagateDependents: Corrective dependent '{}' has empty PSD-addend "
                                        "list — should have been classified as a Main", D);
                    }

                    if (!isCorrectiveDb && !isPredefined)
                    {
                        // Cell 1: non-corrective non-PREDEFINED — apply transitive PSD-chain
                        // dedup (drop redundant addends already represented inside another
                        // addend's full-shape PCA).
                        addends = DedupRedundantAddends(
                            addends, nameToRdfIndex, rdfIndexPhaseToModelName, targetToPsdDef, rdfReader);
                    }
                    // Cell 3 — CORRECTIVE database, SM and non-SM alike: no filtering. All PSD addends
                    // are kept; in a corrective DB they are complementary (Mains carry linear content,
                    // Corrective addends carry the delta on top) rather than redundant.
                    //
                    // §17.13.10 decoupled the artist map from the calibration CONSTRAINT: the artist
                    // scope still decides WHICH dependents are re-derived (the update set, determined in
                    // DetermineExpressionsForUpdate) and how sculpt deltas flow, but not which ancestors
                    // ground each re-derivation. dnacalib reconstructs an expression from ALL its PSD
                    // addends, so calibrating against all of them is the only self-consistent choice —
                    // intersecting with the artist scope drops Mains and biases the identity (the
                    // §17.13.8 symptom / §17.13.9 grounding problem).
                    //
                    // §24.5 completed that collapse by removing the keep-as-is branch that still sat
                    // here for SM. It fired when D was absent from the inverted artist scope map and left
                    // D at its cache value, reasoning that a fitted descendant had been solved against
                    // exactly that value ("used-frozen => keep-as-is"). A map-miss is a poor proxy for
                    // that: what it was protecting is a value the FIT determined, which
                    // `optimizedThisRun` now identifies directly and skips before reaching here. What
                    // remained in the map-miss population is upstreams the fit merely froze, and
                    // re-deriving those at the new identity is what this same cell has always done for
                    // non-SM — so keeping SM different would be behaviour decided by the artist map
                    // rather than by the mode (§21.1). With it gone, the artist scope map is no longer
                    // wired into corrective propagation at all, and the SM/non-SM distinction disappears
                    // from the corrective Target path.
                    //
                    // Measured before removing, and it confirms the proxy reading rather than assuming it:
                    // the population is empty in 03b/03e, and in 04b it is exactly one entry —
                    // `nose_wrinkle_tgt` — which the same run reports as CO-OPTIMIZED. So its only member
                    // is caught by the `optimizedThisRun` skip above and never reaches this dispatch. The
                    // removal is inert on those three scenarios, and `[prop-skip]` surfaces the population
                    // per run if a different rig or artist map ever makes it non-empty.
                    //
                    // Worth noting what that entry also demonstrates: `nose_wrinkle_tgt` is a co-optimized
                    // *corrective*. Had the artist keyed it, the old code would have taken the Cell-3 path
                    // and re-derived it, discarding its fitted value — the damage §24.5 predicted, which
                    // was invisible only because the identity seed was going to overwrite it anyway.

                    effectiveAddends = std::move(addends);
                }

                std::map<std::string, Eigen::VectorXf> parentsParameters;
                for (const auto &[addendName, multiplier] : effectiveAddends)
                {
                    (void)multiplier;
                    if (addendName == D)
                    {
                        continue;
                    }
                    parentsParameters[addendName] = readCacheOrCrash(addendName);
                }
                if (parentsParameters.empty())
                {
                    CARBON_CRITICAL("PropagateDependents: Corrective dependent '{}' has no non-self "
                                    "constraint addends after §11.6 dispatch (isCorrectiveDb={}, "
                                    "isPredefined={})",
                                    D, isCorrectiveDb, isPredefined);
                }

                auto calibrated = RigCalibration::CalibrateExpressionsAndSkinning(
                    modelData, parentsParameters, rigCalibRegularization, linearize);
                auto cIt = calibrated.find(D);
                if (cIt == calibrated.end())
                {
                    CARBON_CRITICAL("PropagateDependents: Corrective '{}' missing from "
                                    "CalibrateExpressionsAndSkinning result", D);
                }
                currentParameters[D] = cIt->second;
                cache[D] = cIt->second;
                derivedNames.push_back(D);
            }
        }

        {
            auto join = [](const std::vector<std::string> &v)
            {
                std::string s;
                for (const auto &e : v) { s += (s.empty() ? "" : ",") + e; }
                return s;
            };
            int skippedTotal = 0;
            for (const auto &[reason, names] : skippedByReason) { (void)reason; skippedTotal += (int)names.size(); }
            LOG_INFO("[prop-summary] candidates={} derived={} skipped={}",
                     (int)expressionParents.size(), (int)derivedNames.size(), skippedTotal);
            LOG_INFO("[prop-derived] {}", join(derivedNames));
            for (const auto &[reason, names] : skippedByReason)
            {
                LOG_INFO("[prop-skip] reason={} count={} names={}", reason, (int)names.size(), join(names));
            }
        }
    }

    // Clone an `IdentityBlendModel<float, -1>` into a fresh `IdentityBlendModel<float>` (D=3),
    // mirroring the existing clone pattern in FitExpressions. The G1a / per-region engines
    // operate on the D=3 instantiation, while ModelData stores D=-1 instances. The clone is
    // independent of the source — safe to pass to the engine which mutates state internally.
    std::shared_ptr<IdentityBlendModel<float>> CloneToD3(
        const std::shared_ptr<IdentityBlendModel<float, -1>> &source)
    {
        if (!source)
        {
            CARBON_CRITICAL("CloneToD3: source model is null");
        }
        std::vector<IdentityBlendModel<float>::RegionData> regionData;
        regionData.reserve(source->NumRegions());
        for (int i = 0; i < source->NumRegions(); ++i)
        {
            IdentityBlendModel<float>::RegionData region;
            region.modeNames = source->ModeNames(i);
            region.modes = source->RegionModes(i);
            region.regionName = source->RegionName(i);
            region.vertexIDs = source->RegionVertexIds(i);
            region.weights = source->RegionWeights(i);
            regionData.push_back(std::move(region));
        }
        auto cloned = std::make_shared<IdentityBlendModel<float>>();
        cloned->SetModel(std::move(source->Base()), std::move(regionData));
        return cloned;
    }
} // namespace

// =============================================================================
// G1b dispatcher — per-target-mode path (corrective DB only).
//
// Walks the user-selected fitting targets in PSD-depth order. At each depth d
// >= 2 (correctives), each target is fit via the G1a engine
// (RegisterMultiplePosesPerRegionProjectToLinearCorrective) with its PSD
// addends supplied as CorrectiveFitAddendData. Mains (depth 1) are routed
// through the existing engine to preserve bit-identity with the legacy code
// path on the addend-less case.
//
// Freeze rules per RigCalibrationMode (see design doc §16, G1b):
//   * DOWNSTREAM and SHAPES_MODELING_PREDEFINED_DOWNSTREAM:
//       all addends frozen at the current expressionStatesCache value.
//   * DOWNSTREAM_AND_UPSTREAM and SHAPES_MODELING_PREDEFINED_DOWNSTREAM_AND_UPSTREAM:
//       Main addends are co-optimized (unfrozen); Corrective addends frozen.
//
// Write-back: after each fit, the corrective's PCA params overwrite
// expressionStates[i]. For any unfrozen addend co-optimized by this fit, the
// returned params are written to either the local expressionStates slot (if
// the addend is in fittingExprNames) or directly to expressionStatesCache
// (otherwise) so subsequent fits — and the downstream calibration step — see
// the update.
//
// Cross-target negotiation within a depth. §26.1: this paragraph used to describe
// the opposite — "last fit wins" — long after that had stopped being true, and a
// stale comment of exactly this kind is what produced §26.6. An addend free for more
// than one target at the same depth is NOT resolved by processing order: §17.13's
// component grouping unions targets that share a free addend and solves them in one
// engine call, and D7's promotion makes frozen-ness a property of the (depth, addend)
// pair, so any two targets sharing such an addend necessarily land in the same
// component. The outcome is order-independent.
// =============================================================================
static std::vector<SculptFittingState<float>> FitExpressionsByPsdDepth(
    const RigCalibration::ExpressionsFittingInputs &input)
{
    const auto &models = input.models;
    const auto &targetVertices = input.targetVertices;
    const auto &targetToModelMapping = input.targetToModelMapping;
    const auto &targetFittingMasks = input.targetFittingMasks;
    const auto &fittingExprNames = input.fittingExprNames;
    const auto &modelData = input.modelData;
    const auto &rigGeometry = input.rigGeometry;
    const auto &params = input.params;
    const auto rigCalibMode = input.rigCalibMode;

    if (input.rdfReader == nullptr)
    {
        CARBON_CRITICAL("FitExpressionsByPsdDepth: rdfReader is null — required for PSD-addend lookup "
                        "on a corrective DB");
    }
    if (input.expressionStatesCache == nullptr)
    {
        CARBON_CRITICAL("FitExpressionsByPsdDepth: expressionStatesCache is null — required to supply "
                        "frozen-addend PCA params on a corrective DB (G1d ingestion must have run)");
    }
    auto &expressionStatesCache = *input.expressionStatesCache;
    auto *rdfReader = input.rdfReader;

    const int numTargets = static_cast<int>(fittingExprNames.size());

    // --- PSD lookup caches (built once per dispatcher call) ---

    // nameToRdfIndex covers EVERY model name in the DB — we need this so addends that are
    // not in fittingExprNames still resolve correctly.
    const auto &allModelNames = modelData->GetModelNames();
    const auto nameToRdfIndex = RigCalibration::ExpressionNameToRdfIndexMap(allModelNames, rdfReader);

    std::map<std::pair<uint16_t, int>, std::string> rdfIndexPhaseToModelName;
    for (const auto &[name, indexAndPhase] : nameToRdfIndex)
    {
        rdfIndexPhaseToModelName[{static_cast<uint16_t>(indexAndPhase.first), indexAndPhase.second}] = name;
    }

    std::map<uint16_t, uint16_t> targetToPsdDef;
    const uint16_t psdCount = rdfReader->getPSDDefinitionCount();
    for (uint16_t p = 0; p < psdCount; ++p)
    {
        targetToPsdDef[rdfReader->getPSDDefinitionTargetExpressionIndex(p)] = p;
    }

    PsdDepthMemo depthMemo;

    // --- Per-target derived data ---

    std::vector<std::vector<Eigen::MatrixXf>> perRegionLinearModels(numTargets);
    std::vector<std::vector<Eigen::VectorXf>> perRegionLinearModelsMeans(numTargets);
    std::vector<SculptFittingState<float>> expressionStates(numTargets);
    std::vector<int> targetDepths(numTargets);
    std::vector<std::vector<std::pair<std::string, float>>> targetAddends(numTargets);

    // Reverse lookup from fittingExprName to its index. Use first-occurrence semantics; the
    // user is responsible for deduplication. (Duplicates would also break the engine.)
    std::map<std::string, int> fittingNameToIndex;
    for (int i = 0; i < numTargets; ++i)
    {
        if (!fittingNameToIndex.emplace(fittingExprNames[i], i).second)
        {
            CARBON_CRITICAL("FitExpressionsByPsdDepth: duplicate target name '{}' in fittingExprNames",
                            fittingExprNames[i]);
        }
    }

    for (int i = 0; i < numTargets; ++i)
    {
        RigCalibration::GetLinearSubspacePerRegionSeparateModels(
            modelData->GetExpressionGeneCodeModes(fittingExprNames[i]),
            perRegionLinearModels[i], perRegionLinearModelsMeans[i]);

        SculptFittingState<float> placeholder;
        placeholder.pcaParameters = models[i]->DefaultParameters();
        expressionStates[i] = placeholder;

        targetDepths[i] = ComputeTargetPsdDepth(
            fittingExprNames[i], nameToRdfIndex, rdfIndexPhaseToModelName, targetToPsdDef,
            rdfReader, depthMemo);

        if (targetDepths[i] >= 2)
        {
            targetAddends[i] = ResolveCorrectivePsdAddends(
                fittingExprNames[i], nameToRdfIndex, rdfIndexPhaseToModelName, targetToPsdDef, rdfReader);
        }
    }

    // --- Group targets by depth so depth 1 is processed first, then depth 2, etc. ---

    std::map<int, std::vector<int>> targetsByDepth;
    for (int i = 0; i < numTargets; ++i)
    {
        targetsByDepth[targetDepths[i]].push_back(i);
    }

    // --- Helper: look up the current PCA params for an addend name (frozen-source view) ---
    //
    // The local expressionStates slot wins over the cache when the addend is itself in the
    // calibration target set — this is what lets a depth-2 target see the just-fit value of
    // a depth-1 Main addend that the user also picked as a target.
    // Tracks which fitting targets have actually been fitted, so the lookup below can tell a real
    // in-flight value from the `DefaultParameters()` placeholder every slot starts life holding.
    std::vector<bool> targetHasBeenFitted(numTargets, false);

    auto fetchAddendParams = [&](const std::string &addendName) -> const Eigen::VectorXf &
    {
        auto it = fittingNameToIndex.find(addendName);
        if (it != fittingNameToIndex.end())
        {
            // §26.2: `expressionStates[i]` is seeded with the model's DefaultParameters() and only
            // replaced once that target is fitted, so reading it before then yields the PCA mean where
            // §23.5 requires the addend's *ingested* value — a silent substitution of a plausible-looking
            // face. Depth ordering makes this unreachable (ComputeTargetPsdDepth guarantees an addend is
            // strictly shallower than its target, and depths run ascending), but that guarantee lives in
            // a different function and nothing here depended on it visibly.
            if (!targetHasBeenFitted[it->second])
            {
                CARBON_CRITICAL("FitExpressionsByPsdDepth: addend '{}' is a fitting target that has not been "
                                "fitted yet, so its slot still holds the model default rather than a real "
                                "value. Reading it would freeze the addend at the PCA mean instead of its "
                                "ingested value (§26.2). This should be impossible under PSD-depth ordering.",
                                addendName);
            }
            return expressionStates[it->second].pcaParameters;
        }
        auto cacheIt = expressionStatesCache.find(addendName);
        if (cacheIt == expressionStatesCache.end())
        {
            CARBON_CRITICAL("FitExpressionsByPsdDepth: addend '{}' has no entry in the expression-states "
                            "cache and is not in fittingExprNames — cannot determine its current PCA "
                            "params for freezing",
                            addendName);
        }
        return cacheIt->second;
    };

    // --- Helper: write back updated params for an unfrozen addend ---
    auto writeBackAddendParams = [&](const std::string &addendName, const Eigen::VectorXf &newParams)
    {
        auto it = fittingNameToIndex.find(addendName);
        if (it != fittingNameToIndex.end())
        {
            expressionStates[it->second].pcaParameters = newParams;
        }
        expressionStatesCache[addendName] = newParams;
        // §24.3: this write IS the definition of "the fit determined this expression's value".
        // Reporting it from the same place that performs it is what keeps the optimized set honest.
        if (input.optimizedNames != nullptr)
        {
            input.optimizedNames->insert(addendName);
        }
    };

    const bool freezeMainsToo =
        (rigCalibMode == RigCalibration::RigCalibrationMode::DOWNSTREAM) ||
        (rigCalibMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_PREDEFINED_DOWNSTREAM);
    // The remaining per-target modes are the D&U variants; those leave Mains unfrozen. We
    // assert mode validity here so a future RigCalibrationMode addition that lands in this
    // dispatcher is caught loudly rather than silently picking an unintended freeze rule.
    if (!freezeMainsToo &&
        rigCalibMode != RigCalibration::RigCalibrationMode::DOWNSTREAM_AND_UPSTREAM &&
        rigCalibMode != RigCalibration::RigCalibrationMode::SHAPES_MODELING_PREDEFINED_DOWNSTREAM_AND_UPSTREAM)
    {
        CARBON_CRITICAL("FitExpressionsByPsdDepth: unexpected rigCalibMode {} reached the per-target "
                        "dispatcher — the corrective-DB joint path should be used for "
                        "ALL_EXPRESSIONS modes", static_cast<int>(rigCalibMode));
    }

    // §17.13 Philosophy A dynamic freeze mask. In the D&U variants (Mains not blanket-frozen),
    // an addend is co-optimized only if it is (a) NOT already settled — i.e. neither co-optimized
    // by an earlier PSD depth (`touchedAddends`) nor itself an explicitly-fitted expression of any
    // type (`fittingNameToIndex`) — and (b) for SM_DOWN_UP, an artist-declared parent of the target
    // (`predefinedInfluencedExpressionsUpstream[target]`). Everything else is frozen at its
    // authoritative value. The explicitly-fitted-any-type guard is what stops a fitted expression
    // (e.g. jaw_open) from being overwritten when it appears as an addend of a deeper fitted target.
    const bool isPredefinedUpMode =
        (rigCalibMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_PREDEFINED_DOWNSTREAM_AND_UPSTREAM);
    const auto *predefinedUpstream = input.predefinedInfluencedExpressionsUpstream;
    if (isPredefinedUpMode && predefinedUpstream == nullptr)
    {
        CARBON_CRITICAL("FitExpressionsByPsdDepth: SM_DOWN_UP on a corrective DB requires "
                        "predefinedInfluencedExpressionsUpstream, but it is null");
    }
    std::set<std::string> touchedAddends;

    // --- Main loop: depth-by-depth, sequential ---

    for (const auto &[depth, indices] : targetsByDepth)
    {
        if (depth <= 1)
        {
            // Depth-1 = Main targets (no PSD addends). Route through the existing engine
            // in parallel — bit-identical to the legacy code path for this case.
            auto fitMainRoutine = [&](int start, int end)
            {
                for (int k = start; k < end; ++k)
                {
                    const int expr = indices[k];
                    auto localRigGeometry = rigGeometry->Clone();
                    auto cloned = CloneToD3(models[expr]);

                    auto stateOutput = SculptFittingOptimization<float>::RegisterMultiplePosesPerRegionProjectToLinear(
                        { targetVertices[expr] },
                        { targetToModelMapping[expr] },
                        { expressionStates[expr] },
                        localRigGeometry,
                        { cloned },
                        { perRegionLinearModels[expr] },
                        { perRegionLinearModelsMeans[expr] },
                        { targetFittingMasks[expr] },
                        params);

                    // Indexed per expression, so writing it from several threads is safe. The CACHE
                    // write is deliberately not done here — see below.
                    expressionStates[expr] = stateOutput[0];
                }
            };
            TITAN_NAMESPACE::TaskThreadPoolUtils::RunTaskRangeAndWait(static_cast<int>(indices.size()), fitMainRoutine);

            // §26.12: the cache write used to live inside the parallel routine above. Concurrent
            // `operator[]` on a std::map is only safe if every key already exists — an insert
            // rebalances the tree — so that was correct solely because ingestion had pre-created them.
            // PropagateDependents serialises for exactly this hazard and says so in a comment; this
            // path relied on the same invariant silently. Doing it sequentially here costs nothing:
            // nothing reads the cache until the depth completes, and it matches EvaluateModels, which
            // collects per index in parallel and merges afterwards.
            //
            // Maintains the cache invariant: the Main expression's updated PCA params are visible to
            // higher-depth correctives that may reference it as a frozen addend.
            for (int k = 0; k < (int)indices.size(); ++k)
            {
                const int expr = indices[k];
                expressionStatesCache[fittingExprNames[expr]] = expressionStates[expr].pcaParameters;
                targetHasBeenFitted[expr] = true;
            }
            continue;
        }

        // --- Depth >= 2: Corrective targets, with §10.4 cross-conflict grouping (§17.13) -------
        // Targets at this depth that share an *unsettled* (co-optimizable) addend are solved in ONE
        // joint corrective-engine call, so a shared co-optimized addend gets a single consistent
        // value instead of the old per-target "last-write-wins". Targets that share no unsettled
        // addend form singleton groups == the previous per-target behavior. Addends co-optimized
        // this depth are marked "settled" only AFTER the whole depth completes (the "touched by an
        // earlier layer" rule).
        std::vector<std::string> depthCoOptimized;

        // Per-(target,addend) freeze decision — the §17.13 dynamic mask.
        //
        // D1 (§23.9): a target with NO artist entry at all falls back to the structural default rather
        // than having every addend frozen. Two different questions were being answered with one lookup:
        //
        //   * the target HAS an entry and this addend is not on it  -> the artist excluded it. Freeze.
        //   * the target has NO entry                               -> nothing was specified about it.
        //
        // Partiality is the contract with the artists, so a missing key is information rather than
        // absent data, and the structural default is the right reading of it — which is what the
        // parents-map subsystem already did for the very same missing key. Answering it differently here
        // meant the same missing data produced two different answers, and the user who asked for
        // DOWN_UP silently got DOWN for that target (a §21.2 silent fallback).
        // The freeze decision AND the reason for it, from one place. The reason is reported by
        // [freeze-summary] and [artist-scope-fallback]; deriving it a second time at those log sites
        // would put the freeze rule in three places and let the report drift from the decision — the
        // same shape as D3 and §26.5, which this batch added guards for.
        //
        // Frozen-ness is unchanged by construction: everything other than `Free` is frozen, and the
        // disjunction below is the original `freezeMainsToo || settled || outsideArtistScope`.
        enum class FreezeReason
        {
            Free,               //!< co-optimized: the fit may move this addend
            BlanketMains,       //!< a DOWN-only mode: no upstream may move at all
            Settled,            //!< already determined — co-optimized at a shallower depth, or itself fitted
            OutsideArtistScope  //!< SM_DOWN_UP: the artist keyed this target and omitted this addend
        };
        auto computeFreezeReason = [&](const std::string &tName, const std::string &aName) -> FreezeReason
        {
            if (freezeMainsToo) { return FreezeReason::BlanketMains; }
            // Reported in preference to the artist gate when both apply: it is mode-independent and it
            // is the answer to "why didn't D1 free this?", which is the question that gets asked.
            const bool settled = (touchedAddends.count(aName) != 0) || (fittingNameToIndex.count(aName) != 0);
            if (settled) { return FreezeReason::Settled; }
            if (isPredefinedUpMode)
            {
                const auto pit = predefinedUpstream->find(tName);
                if (pit != predefinedUpstream->end())
                {
                    if (std::find(pit->second.begin(), pit->second.end(), aName) == pit->second.end())
                    {
                        return FreezeReason::OutsideArtistScope;
                    }
                }
                // else: no artist entry -> leave the artist gate open and let the structural rule decide.
            }
            return FreezeReason::Free;
        };
        auto freezeReasonName = [](FreezeReason r) -> const char *
        {
            switch (r)
            {
                case FreezeReason::Free:               return "free";
                case FreezeReason::BlanketMains:       return "blanket-mains";
                case FreezeReason::Settled:            return "settled";
                case FreezeReason::OutsideArtistScope: return "outside-artist-scope";
            }
            return "unknown";
        };
        auto targetHasArtistEntry = [&](const std::string &tName) -> bool
        {
            return isPredefinedUpMode && predefinedUpstream->find(tName) != predefinedUpstream->end();
        };
        auto addendIsMainType = [&](const std::string &aName) -> bool
        {
            auto it = nameToRdfIndex.find(aName);
            if (it == nameToRdfIndex.end()) { return false; }
            return rdfReader->getExpressionType(static_cast<uint16_t>(it->second.first)) == rdf::ExpressionType::Main;
        };

        // Step 1: per target, determine which addends are UNFROZEN (co-optimized).
        struct TargetFitInfo
        {
            int expr;
            std::vector<std::pair<std::string, float>> addends; // (name, multiplier)
            std::set<std::string> unfrozen;                     // addends this target co-optimizes
            std::map<std::string, FreezeReason> freezeReason;   // why each addend ended up where it did
        };
        std::vector<TargetFitInfo> tfits;
        tfits.reserve(indices.size());
        for (int expr : indices)
        {
            TargetFitInfo tf;
            tf.expr = expr;
            std::set<std::string> seen;
            for (const auto &[addendName, multiplier] : targetAddends[expr])
            {
                // §26.4: a repeated addend name used to be silently dropped here, keeping the first
                // occurrence and discarding the later ones *including their multipliers* — while the
                // joint engine did not de-duplicate at all and would sum the contribution twice. Two
                // engines, two answers, neither written down. We do not know whether a duplicate would
                // mean "contributes twice" or "listed twice", and cannot find out from a case that never
                // occurs, so refuse rather than guess. Verified absent on the def6 rig: the per-depth and
                // joint addend counts agree for every target the sweep exercises.
                if (!seen.insert(addendName).second)
                {
                    CARBON_CRITICAL("FitExpressionsByPsdDepth: target '{}' lists addend '{}' more than once. "
                                    "Whether that means it contributes twice or was merely listed twice is "
                                    "undefined, and the two fit engines would answer differently (§26.4).",
                                    fittingExprNames[expr], addendName);
                }
                tf.addends.emplace_back(addendName, multiplier);
                const FreezeReason reason = computeFreezeReason(fittingExprNames[expr], addendName);
                tf.freezeReason[addendName] = reason;
                if (reason == FreezeReason::Free) { tf.unfrozen.insert(addendName); }
            }
            if (isPredefinedUpMode && !targetHasArtistEntry(fittingExprNames[expr]))
            {
                // The counts alone read as "D1 did nothing" whenever the addends were already settled —
                // which is what 04b/04e look like, where all four are frozen because `mouth_cornerPull_tgt`
                // is itself fitted and its addends settled at a shallower depth. D1 *did* apply there; it
                // found nothing left to free. Naming the reasons keeps that distinguishable from the case
                // D1 actually governs (§26.24).
                int settled = 0, blanket = 0;
                std::string frozenDetail;
                for (const auto &[addendName, multiplier] : tf.addends)
                {
                    (void)multiplier;
                    const FreezeReason r = tf.freezeReason[addendName];
                    if (r == FreezeReason::Free) { continue; }
                    if (r == FreezeReason::Settled) { ++settled; }
                    if (r == FreezeReason::BlanketMains) { ++blanket; }
                    frozenDetail += (frozenDetail.empty() ? "" : ",")
                                    + addendName + ":" + freezeReasonName(r);
                }
                LOG_INFO("[artist-scope-fallback] T='{}' has no artist upstream entry — using the structural "
                         "default for its addends (D1), {} of {} left free; frozen: settled={} blanketMains={} "
                         "detail=[{}]",
                         fittingExprNames[expr], (int)tf.unfrozen.size(), (int)tf.addends.size(),
                         settled, blanket, frozenDetail);
            }
            tfits.push_back(std::move(tf));
        }

        // Step 1b: D7 (§23.4 rule 5) — promotion within a depth.
        //
        // Frozen-ness is per (target, addend) in the SM modes, so two targets at the same depth can
        // disagree about a shared addend. The depth is then solved as components, and whichever target's
        // group wrote the addend last determined its value: an order dependence, and there is no ordering
        // that resolves the circular case (A frees x and freezes y while B frees y and freezes x).
        //
        // Resolved by promotion instead: if ANY target at this depth may move an addend, it is free for
        // every target at this depth that uses it. The union-find below then joins those targets into one
        // component, so they negotiate a single consistent value rather than overwriting each other.
        //
        // The cost is accepted knowingly: an addend the artist excluded from target B's list can now be
        // influenced by B, because A freed it. The alternative — leaving the result dependent on
        // iteration order — is worse, and it is silent. Promotions are logged individually so the
        // trade-off is visible per run rather than inferred from the design doc.
        {
            std::set<std::string> freedByAnyTarget;
            for (const auto &tf : tfits)
            {
                freedByAnyTarget.insert(tf.unfrozen.begin(), tf.unfrozen.end());
            }
            for (auto &tf : tfits)
            {
                for (const auto &[addendName, multiplier] : tf.addends)
                {
                    (void)multiplier;
                    if (freedByAnyTarget.count(addendName) == 0) { continue; }
                    if (tf.unfrozen.insert(addendName).second)
                    {
                        LOG_INFO("[promotion] depth={} addend='{}' promoted to free for T='{}' (was {}) — "
                                 "another target at this depth may move it",
                                 depth, addendName, fittingExprNames[tf.expr],
                                 freezeReasonName(tf.freezeReason[addendName]));
                        tf.freezeReason[addendName] = FreezeReason::Free;
                    }
                }
            }
        }

        // [freeze-summary] (#3): visibility into the freeze-mask behaviour per fitted target. Emitted
        // AFTER promotion so it reports the decision the engine actually receives — before D7 landed
        // there was no difference, and reporting the pre-promotion state would now quietly mislead.
        //
        // §26.9: the NAMES matter, not just the counts. Without them nobody can check that the freed set
        // matches what the engine reports back (§26.5), and the sweep-wide C6 invariant cannot apply its
        // "except through its own target's fit" caveat because nothing says which target owns which
        // addend. Both were blocked on this line.
        for (const auto &tf : tfits)
        {
            int coMain = 0, coCor = 0, frMain = 0, frCor = 0;
            std::string coNames, frNames;
            for (const auto &[addendName, multiplier] : tf.addends)
            {
                (void)multiplier;
                const bool mainType = addendIsMainType(addendName);
                const bool frozen = (tf.unfrozen.count(addendName) == 0);
                if (frozen)
                {
                    if (mainType) { ++frMain; } else { ++frCor; }
                    // Each frozen name carries WHY. Without it "frozen" covers three quite different
                    // situations — a DOWN-only mode, an already-settled value, an artist exclusion — and
                    // only the third is a scope decision anyone can act on.
                    frNames += (frNames.empty() ? "" : ",")
                               + addendName + ":" + freezeReasonName(tf.freezeReason.at(addendName));
                }
                else
                {
                    if (mainType) { ++coMain; } else { ++coCor; }
                    coNames += (coNames.empty() ? "" : ",") + addendName;
                }
            }
            LOG_INFO("[freeze-summary] T='{}' mode={} coOpt main={} cor={} frozen main={} cor={} "
                     "coOptNames=[{}] frozenNames=[{}]",
                     fittingExprNames[tf.expr], static_cast<int>(rigCalibMode),
                     coMain, coCor, frMain, frCor, coNames, frNames);
        }

        // Step 2: connected components over targets that share an unfrozen addend (union-find).
        std::vector<int> ufParent(tfits.size());
        for (int i = 0; i < (int)tfits.size(); ++i) { ufParent[i] = i; }
        auto ufFind = [&](int x) { while (ufParent[x] != x) { ufParent[x] = ufParent[ufParent[x]]; x = ufParent[x]; } return x; };
        auto ufUnion = [&](int a, int b) { ufParent[ufFind(a)] = ufFind(b); };
        {
            std::map<std::string, std::vector<int>> unfrozenToTargets;
            for (int i = 0; i < (int)tfits.size(); ++i)
            {
                for (const auto &an : tfits[i].unfrozen) { unfrozenToTargets[an].push_back(i); }
            }
            for (const auto &[an, tis] : unfrozenToTargets)
            {
                (void)an;
                for (size_t k = 1; k < tis.size(); ++k) { ufUnion(tis[0], tis[k]); }
            }
        }
        std::map<int, std::vector<int>> components;
        for (int i = 0; i < (int)tfits.size(); ++i) { components[ufFind(i)].push_back(i); }

        // Step 3: solve each component (joint if it has >1 target) with one corrective-engine call.
        for (const auto &[root, memberIdx] : components)
        {
            (void)root;
            // Derive the group container element types straight from the inputs so we never drift
            // from the engine's expected map value types.
            std::vector<std::decay_t<decltype(targetVertices[0])>> grpTargetVertices;
            std::vector<std::decay_t<decltype(targetToModelMapping[0])>> grpTargetToModelMapping;
            std::vector<SculptFittingState<float>> grpStates;
            std::vector<std::decay_t<decltype(targetFittingMasks[0])>> grpMasks;
            std::vector<std::shared_ptr<IdentityBlendModel<float>>> correctiveModels;
            std::vector<std::vector<Eigen::MatrixXf>> correctiveGeneCodeMatrices;
            std::vector<std::vector<Eigen::VectorXf>> correctiveGeneCodeMeans;
            std::vector<std::string> targetNames;
            std::vector<std::vector<CorrectiveFitAddendSpec<float>>> perTargetAddendSpecs;
            std::map<std::string, CorrectiveFitAddendData<float>> addends;

            for (int ti : memberIdx)
            {
                const int expr = tfits[ti].expr;
                grpTargetVertices.push_back(targetVertices[expr]);
                grpTargetToModelMapping.push_back(targetToModelMapping[expr]);
                grpStates.push_back(expressionStates[expr]);
                grpMasks.push_back(targetFittingMasks[expr]);
                correctiveModels.push_back(CloneToD3(models[expr]));
                correctiveGeneCodeMatrices.push_back(perRegionLinearModels[expr]);
                correctiveGeneCodeMeans.push_back(perRegionLinearModelsMeans[expr]);
                targetNames.push_back(fittingExprNames[expr]);

                std::vector<CorrectiveFitAddendSpec<float>> specs;
                specs.reserve(tfits[ti].addends.size());
                for (const auto &[addendName, multiplier] : tfits[ti].addends)
                {
                    specs.push_back({ addendName, multiplier });
                    if (addends.count(addendName)) { continue; }
                    CorrectiveFitAddendData<float> data;
                    auto srcModel = modelData->GetModel(addendName);
                    if (!srcModel)
                    {
                        CARBON_CRITICAL("FitExpressionsByPsdDepth: addend '{}' of target '{}' has no model "
                                        "in the DB", addendName, fittingExprNames[expr]);
                    }
                    data.model = CloneToD3(srcModel);
                    RigCalibration::GetLinearSubspacePerRegionSeparateModels(
                        modelData->GetExpressionGeneCodeModes(addendName),
                        data.geneCodeMatrices, data.geneCodeMeans);
                    addends.emplace(addendName, std::move(data));
                }
                perTargetAddendSpecs.push_back(std::move(specs));
            }

            // Freeze resolution for the (possibly shared) addends map: an addend is a co-optimization
            // VARIABLE iff it is unfrozen for at least one member target; otherwise it is frozen at its
            // current cache value. (Union semantics: a shared unsettled addend is co-optimized jointly
            // across every member that wants it — this is what removes the last-write-wins race.)
            for (auto &[addendName, data] : addends)
            {
                bool anyUnfrozen = false;
                for (int ti : memberIdx) { if (tfits[ti].unfrozen.count(addendName)) { anyUnfrozen = true; break; } }
                if (!anyUnfrozen) { data.freezeValue = fetchAddendParams(addendName); }
            }

            // [conflict-group] (#2): only log genuinely joint groups (>1 target).
            if (memberIdx.size() > 1)
            {
                std::string names, shared;
                std::map<std::string, int> unfrozenCount;
                for (int ti : memberIdx)
                {
                    names += (names.empty() ? "" : ",") + fittingExprNames[tfits[ti].expr];
                    for (const auto &an : tfits[ti].unfrozen) { unfrozenCount[an]++; }
                }
                for (const auto &[an, c] : unfrozenCount) { if (c > 1) { shared += (shared.empty() ? "" : ",") + an; } }
                // §26.8: this is the POST-promotion sharing, so an addend listed here may be shared
                // because D7 promoted it rather than because two targets independently freed it. The
                // [promotion] lines above carry that distinction; the field name alone no longer does.
                LOG_INFO("[conflict-group] depth={} targets=[{}] sharedFreeAfterPromotion=[{}]",
                         depth, names, shared);
            }

            auto localRigGeometry = rigGeometry->Clone();
            auto result = SculptFittingOptimization<float>::RegisterMultiplePosesPerRegionProjectToLinearCorrective(
                grpTargetVertices,
                grpTargetToModelMapping,
                grpStates,
                localRigGeometry,
                correctiveModels,
                correctiveGeneCodeMatrices,
                correctiveGeneCodeMeans,
                targetNames,
                perTargetAddendSpecs,
                addends,
                grpMasks,
                params);

            if (result.size() != memberIdx.size())
            {
                CARBON_CRITICAL("FitExpressionsByPsdDepth: corrective engine returned {} results for a "
                                "{}-target group", result.size(), memberIdx.size());
            }

            for (size_t gi = 0; gi < memberIdx.size(); ++gi)
            {
                const int expr = tfits[memberIdx[gi]].expr;
                expressionStates[expr] = result[gi].correctiveState;
                expressionStatesCache[fittingExprNames[expr]] = result[gi].correctiveState.pcaParameters;
                targetHasBeenFitted[expr] = true;

                // §26.5: the dispatcher decides what is free; the engine reports what it moved; and both
                // the settled set and the optimized set are built from the ENGINE's answer. If the two
                // ever diverge, an addend the dispatcher freed would be neither marked settled (so a
                // deeper depth could move it again, overwriting this one) nor reported as optimized (so
                // propagation would re-derive it, discarding the fit). Nothing checked they agreed, and
                // §24 made the optimized set load-bearing for the authority rule. This is the same shape
                // as D3 — the decision and the record of it living in different places.
                for (const auto &[addendName, updatedParams] : result[gi].updatedAddends)
                {
                    (void)updatedParams;
                    if (tfits[memberIdx[gi]].unfrozen.count(addendName) == 0)
                    {
                        CARBON_CRITICAL("FitExpressionsByPsdDepth: engine returned an updated value for addend "
                                        "'{}' of target '{}', but the freeze mask had it FROZEN. The fit moved "
                                        "something it was told to hold fixed (§26.5).",
                                        addendName, fittingExprNames[expr]);
                    }
                }
                for (const auto &freedName : tfits[memberIdx[gi]].unfrozen)
                {
                    if (result[gi].updatedAddends.find(freedName) == result[gi].updatedAddends.end())
                    {
                        CARBON_CRITICAL("FitExpressionsByPsdDepth: addend '{}' of target '{}' was freed by the "
                                        "freeze mask but the engine returned no value for it, so it would be "
                                        "neither marked settled nor reported as optimized (§26.5).",
                                        freedName, fittingExprNames[expr]);
                    }
                }

                for (const auto &[addendName, updatedParams] : result[gi].updatedAddends)
                {
                    writeBackAddendParams(addendName, updatedParams);
                    depthCoOptimized.push_back(addendName);
                }
            }
        }

        // §17.13: mark this depth's co-optimized addends settled for all deeper depths.
        for (const auto &n : depthCoOptimized)
        {
            touchedAddends.insert(n);
        }
    }

    return expressionStates;
}

// =============================================================================
// G1b joint dispatcher — ALL_EXPRESSIONS / SHAPES_MODELING_ALL_EXPRESSIONS path
// for corrective DBs.
//
// Single G1a engine call covering every user-selected target. The engine
// shares a per-region mixing coefficient @c b across all targets, so the
// resulting gene-code is consistent across the rig — this is the property the
// ALL_EXPRESSIONS mode promises.
//
// Freeze rules in joint mode (D6, §23.9): there are none — every addend is free.
// The engine solves one shared per-region mixing vector b and derives
// p_X = A_X * b + mean_X for every target and every addend, so freeing an
// addend costs no decision variables while keeping the mode's promise that
// every expression is re-expressed at the new identity.
//
// Mains in fittingExprNames are handled inside the same engine call (they
// degenerate to "corrective with empty addend list" — the engine's loss reduces
// to a Main fit). This keeps a single code path for the joint case and avoids
// having to split Mains vs Correctives into two engine invocations whose `b`
// coefficients would diverge and break the ALL_EXPRESSIONS shared-b guarantee.
// =============================================================================
static std::vector<SculptFittingState<float>> FitAllExpressionsJointly(
    const RigCalibration::ExpressionsFittingInputs &input)
{
    const auto &models = input.models;
    const auto &targetVertices = input.targetVertices;
    const auto &targetToModelMapping = input.targetToModelMapping;
    const auto &targetFittingMasks = input.targetFittingMasks;
    const auto &fittingExprNames = input.fittingExprNames;
    const auto &modelData = input.modelData;
    const auto &rigGeometry = input.rigGeometry;
    const auto &params = input.params;

    if (input.rdfReader == nullptr)
    {
        CARBON_CRITICAL("FitAllExpressionsJointly: rdfReader is null — required for PSD-addend lookup "
                        "on a corrective DB");
    }
    if (input.expressionStatesCache == nullptr)
    {
        // Since D6 freed every addend, this is no longer needed to supply frozen-addend values — but the
        // fit writes each target's and each co-optimized addend's result back into it, and that cache is
        // the authority those values are read from afterwards (§24.3).
        CARBON_CRITICAL("FitAllExpressionsJointly: expressionStatesCache is null — the fit's results for "
                        "every target and co-optimized addend are written back to it, and it is the "
                        "authority they are then read from (G1d ingestion must have run)");
    }
    auto &expressionStatesCache = *input.expressionStatesCache;
    auto *rdfReader = input.rdfReader;

    const int numTargets = static_cast<int>(fittingExprNames.size());

    // PSD lookup caches.
    const auto &allModelNames = modelData->GetModelNames();
    const auto nameToRdfIndex = RigCalibration::ExpressionNameToRdfIndexMap(allModelNames, rdfReader);

    std::map<std::pair<uint16_t, int>, std::string> rdfIndexPhaseToModelName;
    for (const auto &[name, indexAndPhase] : nameToRdfIndex)
    {
        rdfIndexPhaseToModelName[{static_cast<uint16_t>(indexAndPhase.first), indexAndPhase.second}] = name;
    }

    std::map<uint16_t, uint16_t> targetToPsdDef;
    const uint16_t psdCount = rdfReader->getPSDDefinitionCount();
    for (uint16_t p = 0; p < psdCount; ++p)
    {
        targetToPsdDef[rdfReader->getPSDDefinitionTargetExpressionIndex(p)] = p;
    }

    std::set<std::string> fittingNameSet(fittingExprNames.begin(), fittingExprNames.end());
    if (static_cast<int>(fittingNameSet.size()) != numTargets)
    {
        CARBON_CRITICAL("FitAllExpressionsJointly: duplicate target name(s) in fittingExprNames "
                        "(unique count {} vs total {})", fittingNameSet.size(), numTargets);
    }

    // Per-target derived data — same shapes as the per-target dispatcher.
    std::vector<std::shared_ptr<IdentityBlendModel<float>>> correctiveModels;
    std::vector<std::vector<Eigen::MatrixXf>> correctiveGeneCodeMatrices;
    std::vector<std::vector<Eigen::VectorXf>> correctiveGeneCodeMeans;
    std::vector<std::vector<CorrectiveFitAddendSpec<float>>> perTargetAddendSpecs;
    std::vector<SculptFittingState<float>> expressionStates(numTargets);
    correctiveModels.reserve(numTargets);
    correctiveGeneCodeMatrices.reserve(numTargets);
    correctiveGeneCodeMeans.reserve(numTargets);
    perTargetAddendSpecs.reserve(numTargets);

    // Shared addend payload map: populated once per unique addend name across all targets.
    std::map<std::string, CorrectiveFitAddendData<float>> addends;

    for (int i = 0; i < numTargets; ++i)
    {
        const auto &targetName = fittingExprNames[i];

        SculptFittingState<float> placeholder;
        placeholder.pcaParameters = models[i]->DefaultParameters();
        expressionStates[i] = placeholder;

        correctiveModels.push_back(CloneToD3(models[i]));

        std::vector<Eigen::MatrixXf> modesPerRegion;
        std::vector<Eigen::VectorXf> meanPerRegion;
        RigCalibration::GetLinearSubspacePerRegionSeparateModels(
            modelData->GetExpressionGeneCodeModes(targetName), modesPerRegion, meanPerRegion);
        correctiveGeneCodeMatrices.push_back(std::move(modesPerRegion));
        correctiveGeneCodeMeans.push_back(std::move(meanPerRegion));

        auto addendList = ResolveCorrectivePsdAddends(
            targetName, nameToRdfIndex, rdfIndexPhaseToModelName, targetToPsdDef, rdfReader);

        std::vector<CorrectiveFitAddendSpec<float>> specs;
        specs.reserve(addendList.size());
        std::set<std::string> seenForThisTarget;
        for (const auto &[addendName, multiplier] : addendList)
        {
            // §26.4: unlike the per-depth engine, this loop never de-duplicated — a repeated name would
            // get a second spec and have its contribution summed twice, where the per-depth engine
            // silently dropped it. Refuse rather than pick one of the two behaviours: the meaning of a
            // duplicate is undefined and cannot be settled from a case that never occurs.
            if (!seenForThisTarget.insert(addendName).second)
            {
                CARBON_CRITICAL("FitAllExpressionsJointly: target '{}' lists addend '{}' more than once. "
                                "Whether that means it contributes twice or was merely listed twice is "
                                "undefined, and the two fit engines would answer differently (§26.4).",
                                targetName, addendName);
            }

            specs.push_back({ addendName, multiplier });

            if (addends.count(addendName))
            {
                continue;
            }

            CorrectiveFitAddendData<float> data;
            auto srcModel = modelData->GetModel(addendName);
            if (!srcModel)
            {
                CARBON_CRITICAL("FitAllExpressionsJointly: addend '{}' of target '{}' has no model in the DB",
                                addendName, targetName);
            }
            data.model = CloneToD3(srcModel);
            RigCalibration::GetLinearSubspacePerRegionSeparateModels(
                modelData->GetExpressionGeneCodeModes(addendName),
                data.geneCodeMatrices, data.geneCodeMeans);

            // D6 (§23.9) — every addend is left FREE in the ALL modes. `freezeValue` stays unset, so
            // the engine derives the addend's params from the shared per-region mixing coefficients b
            // at each iteration, exactly as it does for a target.
            //
            // The reason is consistency with what the mode does at write time: ALL re-expresses every
            // expression at the new identity, so holding some of a target's addends at their previous
            // values contradicts the mode's own promise. The three objections normally raised —
            // identifiability, unanchored Mains drifting, a much larger system — do not apply here,
            // because the engine solves ONE shared b for the whole call: p_X = A_X * b + mean_X for
            // every X in targets ∪ unfrozen addends. Freeing an addend adds no decision variables at
            // all; it only moves that addend from a precomputed constant into the data term.
            //
            // The cache lookup that used to supply the freeze value is gone with it. Nothing in the
            // joint path reads a frozen value any more, and the addends' post-fit values reach the
            // cache through the write-back below.
            addends.emplace(addendName, std::move(data));
        }
        perTargetAddendSpecs.push_back(std::move(specs));
    }

    // [freeze-summary] / [freeze-global] (§23.8 — D5). Deliberately the SAME tag and field names as the
    // per-depth engine's summary so one log analysis works across modes; without this the ALL modes can
    // only be verified by diffing DNAs, which is what made D6 unverifiable.
    {
        auto addendIsMainType = [&](const std::string &aName) -> bool
        {
            auto it = nameToRdfIndex.find(aName);
            if (it == nameToRdfIndex.end()) { return false; }
            return rdfReader->getExpressionType(static_cast<uint16_t>(it->second.first)) == rdf::ExpressionType::Main;
        };

        // Frozen-ness is read back from the payload the engine will actually receive, rather than
        // re-derived from the freeze rule. Re-deriving it is how a summary comes to disagree with the
        // behaviour it claims to describe (§22.1 shape 2) — and D6 changed that rule.
        auto addendIsFrozen = [&](const std::string &aName) -> bool
        {
            const auto it = addends.find(aName);
            return it != addends.end() && it->second.freezeValue.has_value();
        };

        for (int i = 0; i < numTargets; ++i)
        {
            int coMain = 0, coCor = 0, frMain = 0, frCor = 0;
            std::string coNames, frNames;
            for (const auto &spec : perTargetAddendSpecs[i])
            {
                const bool frozen = addendIsFrozen(spec.addendName);
                const bool mainType = addendIsMainType(spec.addendName);
                if (frozen)
                {
                    if (mainType) { ++frMain; } else { ++frCor; }
                    frNames += (frNames.empty() ? "" : ",") + spec.addendName;
                }
                else
                {
                    if (mainType) { ++coMain; } else { ++coCor; }
                    coNames += (coNames.empty() ? "" : ",") + spec.addendName;
                }
            }
            // §26.9: same tag and field names as the per-depth engine, now including the names, so one
            // log analysis works across modes and the ownership of each addend is readable.
            LOG_INFO("[freeze-summary] T='{}' mode={} coOpt main={} cor={} frozen main={} cor={} "
                     "coOptNames=[{}] frozenNames=[{}]",
                     fittingExprNames[i], static_cast<int>(input.rigCalibMode),
                     coMain, coCor, frMain, frCor, coNames, frNames);
        }

        // The size of the joint solve: distinct addends across all targets, and how many of them the
        // engine may move. This is the line that shows whether a freeze-policy change did anything.
        int freeDistinct = 0, frozenDistinct = 0;
        for (const auto &[aName, data] : addends)
        {
            (void)data;
            if (addendIsFrozen(aName)) { ++frozenDistinct; } else { ++freeDistinct; }
        }
        LOG_INFO("[freeze-global] engine=joint mode={} targets={} distinctAddends={} free={} frozen={}",
                 static_cast<int>(input.rigCalibMode), numTargets, (int)addends.size(),
                 freeDistinct, frozenDistinct);
    }

    auto localRigGeometry = rigGeometry->Clone();
    auto result = SculptFittingOptimization<float>::RegisterMultiplePosesPerRegionProjectToLinearCorrective(
        targetVertices,
        targetToModelMapping,
        expressionStates,
        localRigGeometry,
        correctiveModels,
        correctiveGeneCodeMatrices,
        correctiveGeneCodeMeans,
        fittingExprNames,
        perTargetAddendSpecs,
        addends,
        targetFittingMasks,
        params);

    if (static_cast<int>(result.size()) != numTargets)
    {
        CARBON_CRITICAL("FitAllExpressionsJointly: corrective engine returned {} results for a {}-target "
                        "joint call", result.size(), numTargets);
    }

    // Build a reverse lookup so addend write-back to the local state vector is O(log n).
    std::map<std::string, int> fittingNameToIndex;
    for (int i = 0; i < numTargets; ++i)
    {
        fittingNameToIndex[fittingExprNames[i]] = i;
    }

    // Write back results: each target's corrective state + every unfrozen addend the engine
    // touched. Updated PCA params for user-targets land in expressionStates AND the cache;
    // updated params for non-user-target addends (which only happens if the caller marks
    // them unfrozen — currently nothing does in joint mode, but keep the path symmetric)
    // land only in the cache.
    for (int i = 0; i < numTargets; ++i)
    {
        const auto &targetName = fittingExprNames[i];
        expressionStates[i] = result[i].correctiveState;
        expressionStatesCache[targetName] = result[i].correctiveState.pcaParameters;
        for (const auto &[addendName, updatedParams] : result[i].updatedAddends)
        {
            auto it = fittingNameToIndex.find(addendName);
            if (it != fittingNameToIndex.end())
            {
                expressionStates[it->second].pcaParameters = updatedParams;
            }
            expressionStatesCache[addendName] = updatedParams;
            // §24.3, same rule as the per-depth engine: the write-back defines "optimized". Reached
            // only for addends the engine was allowed to move, which today means user targets — and
            // every addend once D6 frees them.
            if (input.optimizedNames != nullptr)
            {
                input.optimizedNames->insert(addendName);
            }
        }
    }

    return expressionStates;
}

std::vector<SculptFittingState<float>> RigCalibration::FitExpressions(const ExpressionsFittingInputs &input)
{
    // create aliases
    const auto &models = input.models;
    const auto &targetVertices = input.targetVertices;
    const auto &targetToModelMapping = input.targetToModelMapping;
    const auto &targetFittingMasks = input.targetFittingMasks;
    const auto &fittingExprNames = input.fittingExprNames;
    const auto &modelData = input.modelData;
    const auto &rigGeometry = input.rigGeometry;
    const auto &params = input.params;
    const auto &rigCalibMode = input.rigCalibMode;

    std::vector<SculptFittingState<float>> expressionStates;

    std::vector<std::vector<Eigen::MatrixXf>> perRegionLinearModels;
    std::vector<std::vector<Eigen::VectorXf>> perRegionLinearModelsMeans;

    for (int i = 0; i < (int)fittingExprNames.size(); ++i)
    {
        std::vector<Eigen::MatrixXf> linearModelModes;
        std::vector<Eigen::VectorXf> linearModelMean;

        GetLinearSubspacePerRegionSeparateModels(modelData->GetExpressionGeneCodeModes(fittingExprNames[i]), linearModelModes, linearModelMean);

        perRegionLinearModels.push_back(linearModelModes);
        perRegionLinearModelsMeans.push_back(linearModelMean);

        SculptFittingState<float> placeholderFittingState;
        placeholderFittingState.pcaParameters = models[i]->DefaultParameters();
        expressionStates.push_back(placeholderFittingState);
    }

    auto fitExpressionRoutine = [&](int start, int end)
    {
        for (int expr = start; expr < end; ++expr)
        {
            std::shared_ptr<RigGeometry<float>> localRigGeometry;
            localRigGeometry = rigGeometry->Clone();

            std::vector<IdentityBlendModel<float>::RegionData> regionData;
            std::shared_ptr<IdentityBlendModel<float>> model = std::make_shared<IdentityBlendModel<float>>();
            for (int i = 0; i < models[expr]->NumRegions(); ++i)
            {
                IdentityBlendModel<float>::RegionData region;
                region.modeNames = models[expr]->ModeNames(i);
                region.modes = models[expr]->RegionModes(i);
                region.regionName = models[expr]->RegionName(i);
                region.vertexIDs = models[expr]->RegionVertexIds(i);
                region.weights = models[expr]->RegionWeights(i);

                regionData.push_back(region);
            }

            model->SetModel(std::move(models[expr]->Base()), std::move(regionData));

            auto stateOutput = SculptFittingOptimization<float>::RegisterMultiplePosesPerRegionProjectToLinear({ targetVertices[expr] },
                                                                                                               { targetToModelMapping[expr] },
                                                                                                               { expressionStates[expr] },
                                                                                                               localRigGeometry,
                                                                                                               { model },
                                                                                                               { perRegionLinearModels[expr] },
                                                                                                               { perRegionLinearModelsMeans[expr] },
                                                                                                               { targetFittingMasks[expr] },
                                                                                                               params);

            expressionStates[expr] = stateOutput[0];
        }
    };

    auto fitExpressionsSimultaneously = [&]()
    {
        std::vector<std::map<std::string, Eigen::Matrix3Xf>> allTargetVertices;
        std::vector<std::map<std::string, std::pair<int, int>>> allTargetToModelMapping;
        std::vector<SculptFittingState<float>> allExpressionStates;
        std::vector<std::shared_ptr<IdentityBlendModel<float>>> allModels;
        std::vector<std::map<std::string, Eigen::VectorXf>> allTargetFittingMasksVector;

        std::vector<std::vector<Eigen::MatrixXf>> allPerRegionLinearModels;
        std::vector<std::vector<Eigen::VectorXf>> allPerRegionLinearModelsMeans;

        std::shared_ptr<RigGeometry<float>> localRigGeometry;
        localRigGeometry = rigGeometry->Clone();

        for (int expr = 0; expr < (int)fittingExprNames.size(); ++expr)
        {
            std::vector<IdentityBlendModel<float>::RegionData> regionData;
            std::shared_ptr<IdentityBlendModel<float>> model = std::make_shared<IdentityBlendModel<float>>();
            for (int i = 0; i < models[expr]->NumRegions(); ++i)
            {
                IdentityBlendModel<float>::RegionData region;
                region.modeNames = models[expr]->ModeNames(i);
                region.modes = models[expr]->RegionModes(i);
                region.regionName = models[expr]->RegionName(i);
                region.vertexIDs = models[expr]->RegionVertexIds(i);
                region.weights = models[expr]->RegionWeights(i);

                regionData.push_back(region);
            }

            model->SetModel(std::move(models[expr]->Base()), std::move(regionData));

            auto target = targetVertices[expr];
            auto fittingMask = targetFittingMasks[expr];

            // allTargetVertices.push_back(targetVertices[expr]);
            allTargetVertices.push_back(target);
            allTargetToModelMapping.push_back(targetToModelMapping[expr]);
            allExpressionStates.push_back(expressionStates[expr]);
            allModels.push_back(model);
            allPerRegionLinearModels.push_back(perRegionLinearModels[expr]);
            allPerRegionLinearModelsMeans.push_back(perRegionLinearModelsMeans[expr]);
            // allTargetFittingMasksVector.push_back(targetFittingMasks[expr]);
            allTargetFittingMasksVector.push_back(fittingMask);
        }

        expressionStates = SculptFittingOptimization<float>::RegisterMultiplePosesPerRegionProjectToLinear(allTargetVertices,
                                                                                                           allTargetToModelMapping,
                                                                                                           allExpressionStates,
                                                                                                           localRigGeometry,
                                                                                                           allModels,
                                                                                                           allPerRegionLinearModels,
                                                                                                           allPerRegionLinearModelsMeans,
                                                                                                           allTargetFittingMasksVector,
                                                                                                           params);
    };

    // §24.3: every user-selected target is optimized by definition, in every mode and on both
    // database types, so it is recorded here rather than in each engine. The engines add only the
    // addends they co-optimize on some target's behalf.
    if (input.optimizedNames != nullptr)
    {
        input.optimizedNames->insert(fittingExprNames.begin(), fittingExprNames.end());
    }

    // Emitted after the fit so it reports what actually happened rather than what was requested.
    // This set is the input to the identity solve and to propagation's skip test (§24.4), so having
    // it in the log is what makes a change to either reviewable.
    auto logOptimizedSet = [&]()
    {
        if (input.optimizedNames == nullptr) { return; }
        std::set<std::string> targetSet(fittingExprNames.begin(), fittingExprNames.end());
        std::string coOptimized;
        for (const auto &n : *input.optimizedNames)
        {
            if (targetSet.count(n) == 0) { coOptimized += (coOptimized.empty() ? "" : ",") + n; }
        }
        LOG_INFO("[fit-optimized] mode={} corrDb={} targets={} coOptimized={} coOptimizedNames=[{}]",
                 static_cast<int>(rigCalibMode), modelData->IsCorrectiveDatabase(),
                 (int)targetSet.size(), (int)(input.optimizedNames->size() - targetSet.size()),
                 coOptimized);
    };

    // G1b dispatch: corrective DB takes the addend-aware paths (the legacy engines have no
    // notion of PSD addends and would silently produce inconsistent results). Non-corrective
    // DBs always fall through to the legacy path for bit-identity with pre-G1b baselines.
    if (modelData->IsCorrectiveDatabase())
    {
        std::vector<SculptFittingState<float>> states;
        if (rigCalibMode == RigCalibration::RigCalibrationMode::ALL_EXPRESSIONS
            || rigCalibMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_ALL_EXPRESSIONS)
        {
            states = FitAllExpressionsJointly(input);
        }
        else
        {
            states = FitExpressionsByPsdDepth(input);
        }
        logOptimizedSet();
        return states;
    }

    if (rigCalibMode == RigCalibration::RigCalibrationMode::ALL_EXPRESSIONS
        || rigCalibMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_ALL_EXPRESSIONS)
    {
        fitExpressionsSimultaneously();
    }
    else
    {
        TITAN_NAMESPACE::TaskThreadPoolUtils::RunTaskRangeAndWait((int)fittingExprNames.size(), fitExpressionRoutine);
    }

    // The legacy engines co-optimize nothing — they fit each target standalone — so the optimized set
    // is exactly the targets already recorded above.
    logOptimizedSet();

    return expressionStates;
}

std::map<std::string, Eigen::VectorXf> RigCalibration::CalibrateParametersWithFittedExpressions(
    const std::map<std::string, Eigen::VectorXf> &fittedParameters,
    const std::set<std::string> &optimizedThisRun,
    ParametersCalibrationInput &input)
{
    // create aliases
    const auto &modelData = input.modelData;
    const auto &rigCalibRegularization = input.rigCalibRegularization;
    const auto &rigCalibMode = input.rigCalibMode;
    const auto &dnaCalibRig = input.dnaCalibRig;
    dnac2::RigDefinitionBinaryStreamReader *rdfReader = input.rdfReader;
    const auto predefinedInfluencedExpressionsUpstream = input.predefinedInfluencedExpressionsUpstream;
    const auto predefinedInfluencedExpressionsDownstream = input.predefinedInfluencedExpressionsDownstream;
    auto *expressionStatesCache = input.expressionStatesCache;

    // G1c: refresh the live-state cache with the fit step's output for every fitted
    // expression, so PropagateDependents reads fit-step values rather than the
    // stale G1d-ingested values. For non-corrective DB the legacy FitExpressions
    // path doesn't write to the cache at all, and even for corrective DB this just
    // overwrites entries G1b's dispatcher already wrote with the same values
    // (idempotent). This is the "live state, not snapshot" semantic of design doc
    // §11.4 — the cache should reflect the rig's current best estimate of every
    // expression's PCA params at the moment propagation reads it.
    //
    // §26.17: neutral and skinning are skipped. `operator[]` inserts, so a *fitted neutral* — which this
    // code base clearly anticipates, since the propagation helpers filter the neutral out of their fitted
    // lists explicitly — would put the neutral into the cache for the rest of the session. §24.6 states
    // the cache stays free of both, the ALL-mode write-back is written to preserve that, and the
    // neutral/skinning top-up leans on it. An invariant asserted in three places should not be quietly
    // breakable by a fourth. A fitted neutral's value still reaches the output: the top-up prefers it.
    if (expressionStatesCache != nullptr)
    {
        for (const auto &[name, params] : fittedParameters)
        {
            if (name == modelData->GetNeutralName() || name == modelData->GetSkinningName()) { continue; }
            (*expressionStatesCache)[name] = params;
        }
    }

    const bool isCorrectiveDb = modelData->IsCorrectiveDatabase();
    const bool isAllMode = (rigCalibMode == RigCalibration::RigCalibrationMode::ALL_EXPRESSIONS
                            || rigCalibMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_ALL_EXPRESSIONS);

    // §24.3 — one store, in the scoped modes on a corrective database. The cache is the single
    // authority and the output view at once: no seeding, no copy, no reconciliation.
    //
    // The identity solve is dropped here because its output was *already* entirely discarded in these
    // modes: fitted entries were copied verbatim, in-scope dependents were overwritten by propagation,
    // and out-of-scope entries were reset to the cache by §17.13.11's reconciliation. The only place its
    // value reached the output was the co-optimized addends — which is precisely the §17.13.20 bug. So
    // removing the call is a simplification whose sole behavioural effect is the fix.
    //
    // Restricted to the corrective path deliberately. On a NON-corrective database the seed is the
    // shipped value for every out-of-scope expression (the reconciliation was corrective-only), so
    // dropping it there would be a wholesale behaviour change rather than a fix — and §24's global
    // constraint is that the non-corrective path stays byte-identical.
    const bool cacheIsTheOutputView = isCorrectiveDb && !isAllMode;

    std::map<std::string, Eigen::VectorXf> expressionModeParameters;
    if (cacheIsTheOutputView)
    {
        if (expressionStatesCache == nullptr)
        {
            CARBON_CRITICAL("CalibrateParametersWithFittedExpressions: expressionStatesCache is null on a "
                            "corrective database in a scoped mode — it is the authority for every "
                            "expression's PCA parameters (§24.3), so there is nothing to calibrate from "
                            "(G1d ingestion must have run)");
        }

        // §21.2 / §24.11: the cache must cover every expression, and ONLY the expressions. Downstream
        // consumers — the full-target reconstruction and the exact-fit residual — silently substitute
        // the PCA mean or zero for a missing addend, so an incomplete cache would degrade output rather
        // than fail. Ingestion can skip an expression (it only LOG_WARNINGs), so this is checked.
        //
        // §26.16: the reverse direction matters too, and is newly load-bearing. This map used to be
        // produced by the identity solve, which returns exactly the model set; it is now a copy of the
        // cache. An extra entry therefore reaches `UpdateExpressions`, whose exact-count check fails
        // with "Input parameters must be the same as number of models" — from a function far from the
        // cause, naming nothing. Checking both directions here costs one pass and names the offender.
        {
            const auto &neutralName = modelData->GetNeutralName();
            const auto &skinningName = modelData->GetSkinningName();

            std::set<std::string> expected;
            for (const auto &name : modelData->GetModelNames())
            {
                if (name == neutralName || name == skinningName) { continue; }
                expected.insert(name);
            }

            std::string missing, unexpected;
            int missingCount = 0, unexpectedCount = 0;
            for (const auto &name : expected)
            {
                if (expressionStatesCache->count(name) == 0)
                {
                    ++missingCount;
                    if (missingCount <= 20) { missing += (missing.empty() ? "" : ",") + name; }
                }
            }
            for (const auto &[name, params] : *expressionStatesCache)
            {
                (void)params;
                if (expected.count(name) == 0)
                {
                    ++unexpectedCount;
                    if (unexpectedCount <= 20) { unexpected += (unexpected.empty() ? "" : ",") + name; }
                }
            }
            if (missingCount != 0 || unexpectedCount != 0)
            {
                CARBON_CRITICAL("CalibrateParametersWithFittedExpressions: expressionStatesCache does not match "
                                "the model set — the cache is the authority for these values (§24.3) and is the "
                                "output map's key set. Missing {} (first 20: {}); unexpected {} (first 20: {}). "
                                "A missing entry makes reconstruction substitute the PCA mean; an extra one "
                                "fails the downstream cardinality check with no name attached (§26.16).",
                                missingCount, missing, unexpectedCount, unexpected);
            }
        }

        expressionModeParameters = *expressionStatesCache;
    }
    else
    {
        // firstly calibrate all the expressions with the "average" of all fitted expressions, and afterwards calibrate expressions
        // that depend on a specific fitted expression )or their combination)
        //
        // §24.4: on a corrective database the solve is seeded from everything the fit determined, not
        // just the user's targets — a co-optimized addend is as much a product of the fit as a target is.
        //
        // This is LIVE, and load-bearing for every ALL-mode fit. The previous version of this comment
        // said the two sets coincide "until D6 frees the rest", which was true when written and stopped
        // being true when D6 landed: the joint engine now frees every addend, so `optimizedThisRun` is
        // strictly larger than the user's targets and the extra entries reach the solve only through
        // here. Seeding from `fittedParameters` alone would silently discard D6's work. (Corrected per
        // the §26.24 audit — a comment describing live code as inert is how §26.6 happened.)
        //
        // The non-corrective path keeps `fittedParameters` verbatim for byte-identity.
        std::map<std::string, Eigen::VectorXf> identitySeed;
        if (isCorrectiveDb)
        {
            if (expressionStatesCache == nullptr)
            {
                CARBON_CRITICAL("CalibrateParametersWithFittedExpressions: expressionStatesCache is null on a "
                                "corrective database — it holds the values for everything the fit optimized "
                                "(§24.3), which is what seeds the identity solve");
            }
            for (const auto &name : optimizedThisRun)
            {
                // The cache excludes the neutral by design (§24.6), so a fitted neutral's value can only
                // come from the fit's own output.
                if (name == modelData->GetNeutralName())
                {
                    const auto fp = fittedParameters.find(name);
                    if (fp != fittedParameters.end()) { identitySeed[name] = fp->second; continue; }
                }
                const auto it = expressionStatesCache->find(name);
                if (it == expressionStatesCache->end())
                {
                    CARBON_CRITICAL("CalibrateParametersWithFittedExpressions: '{}' was reported as optimized "
                                    "by the fit but has no cache entry — the cache holds the fit's values "
                                    "(§24.3), so the identity solve has nothing to read for it", name);
                }
                identitySeed[name] = it->second;
            }
        }
        else
        {
            identitySeed = fittedParameters;
        }

        expressionModeParameters = RigCalibration::CalibrateExpressionsAndSkinning(modelData,
                                                                                  identitySeed,
                                                                                  rigCalibRegularization);

        // §24.4: write the identity result back into the cache so the cache means "current best
        // estimate" in every mode. Without this, a second calibration would start from the previous
        // run's *ingested* values rather than its results, making sequential edits incoherent.
        // Neutral and skinning are excluded so the cache stays free of both (§24.6) and the top-up
        // below stays unconditional rather than becoming conditional on history.
        if (isCorrectiveDb && expressionStatesCache != nullptr)
        {
            for (const auto &[name, params] : expressionModeParameters)
            {
                if (name == modelData->GetNeutralName() || name == modelData->GetSkinningName()) { continue; }
                (*expressionStatesCache)[name] = params;
            }
        }
    }

    // If "ALL_EXPRESSIONS" mode is selected, then there is no special treatment for the
    // dependent expressions
    if (!isAllMode)
    {
        // For downstream calibration, only the dependent (downstream) expressions are updated with respect to parents
        if (rigCalibMode == RigCalibration::RigCalibrationMode::DOWNSTREAM)
        {
            CalibrateDependentExpressionsParamsWithFittedExpressions(fittedParameters,
                                                                     optimizedThisRun,
                                                                     rigCalibRegularization,
                                                                     modelData,
                                                                     dnaCalibRig,
                                                                     rdfReader,
                                                                     /*linearize =*/false,
                                                                     expressionModeParameters,
                                                                     expressionStatesCache);
        }

        // For "DOWNSTREAM_AND_UPSTREAM" calibration, both the downstream and upstream expressions are updated
        // with respect to the fitted ones
        if (rigCalibMode == RigCalibration::RigCalibrationMode::DOWNSTREAM_AND_UPSTREAM)
        {
            CalibrateDownstreamAndUpstreamWithFittedExpressions(fittedParameters,
                                                                optimizedThisRun,
                                                                rigCalibRegularization,
                                                                modelData,
                                                                dnaCalibRig,
                                                                rdfReader,
                                                                /*linearize =*/false,
                                                                expressionModeParameters,
                                                                expressionStatesCache);
        }

        // For "SHAPES_MODELING_PREDEFINED_DOWNSTREAM" calibration, only predefined downstream expressions (or default if non are defined)
        // will be updated
        if (rigCalibMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_PREDEFINED_DOWNSTREAM)
        {
            CalibratePredefinedDownstreamWithFittedExpressions(fittedParameters,
                                                               optimizedThisRun,
                                                               *predefinedInfluencedExpressionsDownstream,
                                                               rigCalibRegularization,
                                                               modelData,
                                                               dnaCalibRig,
                                                               rdfReader,
                                                               /*linearize =*/false,
                                                               expressionModeParameters,
                                                               expressionStatesCache);
        }

        // For "SHAPES_MODELING_PREDEFINED_DOWNSTREAM_AND_UPSTREAM" calibration, only predefined expressions (that might be both upstream and
        // downstream) will be updated. If no predefined expressions are defined for the fitted expressions, the generic ones will be used
        if (rigCalibMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_PREDEFINED_DOWNSTREAM_AND_UPSTREAM)
        {
            CalibratePredefinedDownstreamAndUpstreamWithFittedExpressions(fittedParameters,
                                                                          optimizedThisRun,
                                                                          *predefinedInfluencedExpressionsUpstream,
                                                                          *predefinedInfluencedExpressionsDownstream,
                                                                          rigCalibRegularization,
                                                                          modelData,
                                                                          dnaCalibRig,
                                                                          rdfReader,
                                                                          /*linearize =*/false,
                                                                          expressionModeParameters,
                                                                          expressionStatesCache);
        }
    }

    // §24.6 — top up the neutral and the skinning entry.
    //
    // Neither is ever calibrated: skin weights are updated by autorigging only, and within calibration
    // both entries are excluded by every consumer (the write-set list, EvaluateModels, both ingestion
    // paths, the write path's name list, the expression-hierarchy build). The skinning entry must
    // nevertheless EXIST, because RigCalibrationDnaInterface performs a cardinality check on the number
    // of parameter entries. Its value is never read.
    //
    // Needed only where the cache is the output view: the identity solve produces both entries itself.
    // Values match RigState's ingest-roundtrip workaround and CalibrateExpressionsAndSkinning
    // respectively, so the two paths agree. This is exactly equivalent to the previous behaviour rather
    // than an approximation — the old values were computed and then discarded.
    if (cacheIsTheOutputView)
    {
        const auto &neutralName = modelData->GetNeutralName();
        if (expressionModeParameters.count(neutralName) == 0)
        {
            // A fitted neutral is the one case where the fit has a value for it; the cache never does.
            const auto fp = fittedParameters.find(neutralName);
            if (fp != fittedParameters.end())
            {
                expressionModeParameters[neutralName] = fp->second;
            }
            else
            {
                const auto neutralModel = modelData->GetModel(neutralName);
                if (neutralModel == nullptr)
                {
                    CARBON_CRITICAL("CalibrateParametersWithFittedExpressions: no model for the neutral '{}'",
                                    neutralName);
                }
                expressionModeParameters[neutralName] = neutralModel->DefaultParameters();
            }
        }

        const auto &skinningName = modelData->GetSkinningName();
        const auto &skinningModel = modelData->GetSkinningModel();
        if (!skinningModel.empty() && expressionModeParameters.count(skinningName) == 0)
        {
            int totalSkinningCols = 0;
            for (const auto &[regionName, region] : skinningModel)
            {
                (void)regionName;
                totalSkinningCols += static_cast<int>(region.modes.cols());
            }
            expressionModeParameters[skinningName] = Eigen::VectorXf::Zero(totalSkinningCols);
        }
    }

    return expressionModeParameters;
}

std::map<std::string, std::map<std::string, Eigen::Matrix<float, 3, -1>>> RigCalibration::CalculateSculptDeltas(
    const std::map<std::string, Eigen::VectorXf> &expressionModeParameters,
    SculptDeltasCalculationInput &input)
{
    // create aliases
    const auto &fittingExprNames = input.fittingExprNames;
    const auto &models = input.models;
    const auto &exactFitToTarget = input.exactFitToTarget;
    auto dnaReader = input.dnaReader;
    const auto &rigGeometry = input.rigGeometry;
    const auto &targetVertices = input.targetVertices;
    const auto &targetFittingMasks = input.targetFittingMasks;

    std::map<std::string, std::map<std::string, Eigen::Matrix<float, 3, -1>>> sculptDeltas;
    for (int i = 0; i < (int)fittingExprNames.size(); ++i)
    {
        if (exactFitToTarget[i] == true)
        {
            // G3: for a corrective DB the model stores only the corrective delta; the exact-fit
            // residual must be computed against the FULL target. EvaluateExpressionFullTarget adds
            // the PSD addend contributions (evaluated at the just-fitted params) on top. For a
            // non-corrective DB it reduces to the original DecodeExpressionData call (byte-identical).
            ExpressionData expressionData;
            if (input.modelData != nullptr && input.modelData->IsCorrectiveDatabase())
            {
                expressionData = RigCalibration::EvaluateExpressionFullTarget(
                    input.modelData,
                    fittingExprNames[i],
                    expressionModeParameters.find(fittingExprNames[i])->second,
                    dnaReader,
                    input.rdfReader,
                    &expressionModeParameters);
            }
            else
            {
                expressionData = RigCalibrationTools::DecodeExpressionData(models[i],
                                                                           expressionModeParameters.find(fittingExprNames[i])->second,
                                                                           dnaReader);
            }
            std::pair<std::vector<int>, std::vector<DiffDataMatrix<float, 3, -1>>> outputBs;
            for (const auto &[name, deltas] : expressionData.blendshapeDeltas)
            {
                outputBs.second.push_back(DiffDataMatrix<float, 3, -1>(deltas));
                outputBs.first.push_back(rigGeometry->GetMeshIndex(name));
            }

            auto rigState = rigGeometry->EvaluateWithPerMeshBlendshapes(DiffDataAffine<float, 3, 3> {},
                                                                        DiffData<float>(expressionData.jointDeltas),
                                                                        outputBs.second,
                                                                        outputBs.first);

            // TODO: change that the head mesh position is not hard coded
            Eigen::Matrix3Xf currentSculpt = rigState.Vertices()[3].Matrix();

            // Target geometry needs to be transformed to model space
            auto headMeashName = rigGeometry->GetMeshName(0);
            Eigen::Matrix<float, 3, -1> target = targetVertices[i].find(headMeashName)->second;
            const Eigen::VectorXf &mask = targetFittingMasks[i].find(headMeashName)->second;

            auto delta = target - currentSculpt;
            for (int v = 0; v < (int)target.cols(); ++v)
            {
                target.col(v) = currentSculpt.col(v) + mask[v] * delta.col(v);
            }

            auto jointDeltas = expressionData.jointDeltas;

            std::map<std::string, Eigen::Matrix<float, 3, -1>> targetMap;
            targetMap[headMeashName] = target;
            auto blendshapeDeltas = CalculateBlendshapesFromSculpt(targetMap, jointDeltas, &(*rigGeometry));

            // save sculpt delta as the difference between the starting blendshape delta and the blendshape delta that gives
            // exact fit
            sculptDeltas[fittingExprNames[i]][rigGeometry->GetMeshName(0)] = blendshapeDeltas[headMeashName] - outputBs.second[3].Matrix();
        }
    }

    return sculptDeltas;
}

void RigCalibration::CalibrateExpressionsParameters(const ExpressionsFittingInputs &expressionsFittingInputs,
                                                    ParametersCalibrationInput &parametersCalibrationInput,
                                                    SculptDeltasCalculationInput &sculptDeltasCalculationInput,
                                                    std::map<std::string, std::map<std::string, Eigen::Matrix<float, 3, -1>>> &sculptDeltas,
                                                    std::map<std::string, Eigen::VectorXf> &expressionModeParameters)
{
    // §24.3 — collect what the fit determined. Owned here rather than by the callers: this function is
    // the only consumer, and routing it through `RigState` / the two wrappers would make three call
    // sites responsible for a detail none of them cares about. A caller that wants the set can still
    // set the field before calling `FitExpressions` directly.
    std::set<std::string> optimizedNames;
    ExpressionsFittingInputs fittingInputs = expressionsFittingInputs;
    fittingInputs.optimizedNames = &optimizedNames;

    auto expressionStates = FitExpressions(fittingInputs);

    std::map<std::string, Eigen::VectorXf> fittedParameters;
    for (int i = 0; i < (int)expressionsFittingInputs.fittingExprNames.size(); ++i)
    {
        fittedParameters[expressionsFittingInputs.fittingExprNames[i]] = expressionStates[i].pcaParameters;
    }

    expressionModeParameters = CalibrateParametersWithFittedExpressions(fittedParameters,
                                                                        optimizedNames,
                                                                        parametersCalibrationInput);

    sculptDeltas = CalculateSculptDeltas(expressionModeParameters, sculptDeltasCalculationInput);
}

std::tuple<std::vector<std::string>,
           std::map<std::string, std::vector<std::string>>,
           std::map<std::string, std::vector<std::pair<std::string, std::string>>>,
           std::map<std::string, std::map<std::string, float>>>
RigCalibration::DetermineExpressionsForUpdate(const std::vector<std::string> &fittedExpressions,
                                              const std::vector<std::string> &allExpressions,
                                              const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
                                              dnac2::RigDefinitionBinaryStreamReader *rdfReader,
                                              std::map<std::string, std::vector<std::string>> *predefinedInfluencedExpressionsUpstream,
                                              std::map<std::string, std::vector<std::string>> *predefinedInfluencedExpressionsDownstream,
                                              const RigCalibration::RigCalibrationMode &calibrationMode,
                                              bool isCorrectiveDb)
{
    // An SM mode takes its scope from the artist influence maps, so a map that is absent and a map
    // that is EMPTY are the same failure: there is no artist scope to work from. This tested only for
    // null, which left the empty case to slip through - and it slips through exactly on the
    // FaceFittingApp path, because FFA passes the address of a workspace member and so can never pass
    // null, while RigState's own check is also null-only. An SM run against a template_description
    // carrying no influence entries would therefore have proceeded with artist-scope-of-nothing
    // instead of stopping. The wrapper has always tested `.empty()` in
    // RigCalibrationWrapperMetahuman::Calibrate(); this makes the engine agree with it rather than
    // relying on one caller to be stricter than the code it calls. Added with B35, port section
    // 15.8.8: B35 makes the maps legitimately omittable, which is precisely what makes this gap
    // reachable rather than theoretical.
    if ((calibrationMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_ALL_EXPRESSIONS
         || calibrationMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_PREDEFINED_DOWNSTREAM
         || calibrationMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_PREDEFINED_DOWNSTREAM_AND_UPSTREAM)
        && (predefinedInfluencedExpressionsUpstream == nullptr || predefinedInfluencedExpressionsDownstream == nullptr
            || predefinedInfluencedExpressionsUpstream->empty() || predefinedInfluencedExpressionsDownstream->empty()))
    {
        CARBON_CRITICAL("Rig calibration mode {} requires artist predefined influence maps, but the "
                        "upstream map is {} and the downstream map is {}. A Shapes-Modeling mode takes "
                        "its scope from these maps, so an empty one is as unusable as a missing one.",
                        static_cast<int>(calibrationMode),
                        predefinedInfluencedExpressionsUpstream == nullptr ? "null"
                            : (predefinedInfluencedExpressionsUpstream->empty() ? "empty" : "present"),
                        predefinedInfluencedExpressionsDownstream == nullptr ? "null"
                            : (predefinedInfluencedExpressionsDownstream->empty() ? "empty" : "present"));
    }

    // §26.18: `predefinedOnlyDeps` is gone. It forced "artist or nothing" for an expression the artist
    // had not keyed, in both directions, so that the write set matched a propagation path that was
    // narrowed for the same reason — keeping unscoped dependents away from PropagateDependents'
    // Cell 4. Cell 4 no longer exists, and the narrowing outlived it: D1 gave the FIT the structural
    // fallback while this stayed artist-only, so the fit determined values the write set then refused
    // to ship (§26.6, measured in 02b). All three subsystems now share the collectors' three-valued
    // rule — keyed means the artist's list, unkeyed means the structural default.
    std::vector<std::string> upstreamExpressions;
    if (calibrationMode == RigCalibration::RigCalibrationMode::DOWNSTREAM_AND_UPSTREAM)
    {
        // if we have modified both the downstream and upstream expressions, we need to modify
        // all the dependents, both for the fitted and their upstream. We can achieve this
        // by adding the upstream expressions to the fitted ones, which will trigger the
        // update of all the dependents
        auto upstreamExpressionsMap = CollectUpstreamExpressionsRemoveParents(fittedExpressions, allExpressions, dnaCalibRig, rdfReader);

        for (const auto &expPair : upstreamExpressionsMap)
        {
            const auto &upstreams = expPair.second;
            for (const auto &upExpr : upstreams)
            {
                upstreamExpressions.push_back(upExpr);
            }
        }

        // [update-set-upstream] on the PLAIN path. The SM branch below has always logged this; this one
        // did not, so "the tag is absent" looked like "no upstreams were collected" when it only meant
        // "this mode does not log it" — an inference that produced twelve false positives in the §26.24
        // audit. Every upstream here is structural by definition (§17.13.19: plain modes never consult
        // the artist maps), so there is no artist/fallback split to report; `source=structural` says so
        // explicitly rather than emitting an empty `predefined=[]` that would invite the same misreading.
        {
            std::string ups;
            for (const auto &expPair : upstreamExpressionsMap)
            {
                for (const auto &u : expPair.second) { ups += (ups.empty() ? "" : ",") + u; }
            }
            LOG_INFO("[update-set-upstream] mode={} corrDb={} source=structural upstreams=[{}]",
                     static_cast<int>(calibrationMode), isCorrectiveDb, ups);
        }
    }

    if (calibrationMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_PREDEFINED_DOWNSTREAM_AND_UPSTREAM
        || calibrationMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_ALL_EXPRESSIONS)
    {
        // if we have modified both the downstream and upstream expressions, we need to modify
        // all the dependents, both for the fitted and their upstream. We can achieve this
        // by adding the upstream expressions to the fitted ones, which will trigger the
        // update of all the dependents
        // §17.13.7 narrowed this call to artist-only for corrective SM, matching a propagation path that
        // had been narrowed for the Cell-4 reason. §26.18 undid both: a fitted expression not keyed in
        // the artist upstream map now takes the structural rig-walk here, exactly as it does in the fit's
        // freeze mask and in propagation. §17.13.7's actual objection — expressions being *re-evaluated
        // without being recalibrated* — is answered by propagation now deriving them, rather than by
        // removing them from the write set.
        auto upstreamExpressionsMap = CollectPredefinedUpstreamExpressionsRemoveParents(fittedExpressions,
                                                                                        *predefinedInfluencedExpressionsUpstream,
                                                                                        allExpressions,
                                                                                        dnaCalibRig,
                                                                                        rdfReader);

        // [update-set-upstream] (reusable debugging aid): splits the collected upstreams by source —
        // artist list versus structural rig-walk fallback. Makes "why did an artist-omitted upstream
        // change?" answerable straight from a sweep log, with no rerun.
        {
            std::string predefUps, rigWalkUps;
            for (const auto &expPair : upstreamExpressionsMap)
            {
                const bool parentInMap =
                    predefinedInfluencedExpressionsUpstream->find(expPair.first) != predefinedInfluencedExpressionsUpstream->end();
                for (const auto &u : expPair.second)
                {
                    if (parentInMap) { predefUps += (predefUps.empty() ? "" : ",") + u; }
                    else { rigWalkUps += (rigWalkUps.empty() ? "" : ",") + u; }
                }
            }
            LOG_INFO("[update-set-upstream] mode={} corrDb={} source=artist-scoped predefined=[{}] rigWalkFallback=[{}]",
                     static_cast<int>(calibrationMode), isCorrectiveDb, predefUps, rigWalkUps);
        }

        for (const auto &expPair : upstreamExpressionsMap)
        {
            const auto &upstreams = expPair.second;
            for (const auto &upExpr : upstreams)
            {
                upstreamExpressions.push_back(upExpr);
            }
        }
    }

    // An upstream shared by two fitted expressions is in the list of each of them: the collectors strip an upstream
    // only when it is itself fitted. Keep one entry per expression. Every entry of the write set is one parallel task
    // in CalculateExpressionsAddSculptDeltasAndRefine, and two tasks for one expression write the same outputs from
    // two threads (heap corruption) and apply the scale multipliers to it twice.
    {
        std::set<std::string> seenUpstreamExpressions;
        std::vector<std::string> uniqueUpstreamExpressions;
        for (const auto &upExpr : upstreamExpressions)
        {
            if (seenUpstreamExpressions.insert(upExpr).second)
            {
                uniqueUpstreamExpressions.push_back(upExpr);
            }
        }
        upstreamExpressions = std::move(uniqueUpstreamExpressions);
    }

    std::vector<std::string> expressionsToGetDependentes = fittedExpressions;
    expressionsToGetDependentes.insert(expressionsToGetDependentes.end(), upstreamExpressions.begin(), upstreamExpressions.end());

    // get dependent expression for all fitted and upstreams
    std::map<std::string, std::list<std::string>> dependentExpressionsPerParent;

    if (calibrationMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_PREDEFINED_DOWNSTREAM
        || calibrationMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_PREDEFINED_DOWNSTREAM_AND_UPSTREAM
        || calibrationMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_ALL_EXPRESSIONS)
    {
        dependentExpressionsPerParent = CollectPredefinedDependentExpressionsRemoveParents(expressionsToGetDependentes,
                                                                                           *predefinedInfluencedExpressionsDownstream,
                                                                                           dnaCalibRig,
                                                                                           rdfReader);
    }
    else
    {
        dependentExpressionsPerParent = CollectDependentExpressionsRemoveParents(expressionsToGetDependentes, dnaCalibRig, rdfReader);
    }

    std::set<std::string> dependentExpressionsSet;

    for (auto it = dependentExpressionsPerParent.begin(); it != dependentExpressionsPerParent.end(); ++it)
    {
        const auto &children = it->second;

        for (const auto &childName : children)
        {
            dependentExpressionsSet.insert(childName);
        }
    }

    // get expressions that will receive sculpt deltas from parents. here we get the downstream expressions
    std::map<std::string, std::list<std::string>> dependentExpressionsPerFitted;

    if (calibrationMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_PREDEFINED_DOWNSTREAM
        || calibrationMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_PREDEFINED_DOWNSTREAM_AND_UPSTREAM
        || calibrationMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_ALL_EXPRESSIONS)
    {
        dependentExpressionsPerFitted = CollectPredefinedDependentExpressionsRemoveParents(fittedExpressions,
                                                                                           *predefinedInfluencedExpressionsDownstream,
                                                                                           dnaCalibRig,
                                                                                           rdfReader);
    }
    else
    {
        dependentExpressionsPerFitted = CollectDependentExpressionsRemoveParents(fittedExpressions, dnaCalibRig, rdfReader);
    }

    // save parent/child pairs for only expressions that are directly downstream from fitted ones (for sculpt deltas), 
    // except when we have predefined upstreams (only then we will take into accound poragation of sculpt deltas upstream)
    std::map<std::string, std::vector<std::string>> parents;
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> expressionMaskParentsPairs;
    // §17.13.12 (Proposal A): use the upstream-aware parent builder for ALL up-and-downstream modes,
    // not just the SM ones, so plain DOWN_UP / ALL_EXPRESSIONS get the same masked upward
    // sculpt-delta transfer the SM modes already have. DOWN / SM_DOWN stay downstream-only
    // (else-branch).
    //
    // §17.13.19: routing a mode through this builder must NOT change its scope source. Proposal A
    // originally relied on `CollectPredefined*` falling back to a rig-walk for non-SM, but those
    // helpers prefer the artist list whenever the parent is a key — so plain DOWN_UP / ALL silently
    // inherited artist scope. `useArtistDefinedScope` now selects the collectors outright, keeping
    // "which mechanism" (routing) independent of "which data" (scope source).
    //
    // DELIBERATE DEVIATION FROM THE SOURCE COMMIT (deviation D23, port section 15.5s).
    //
    // The fork adds DOWNSTREAM_AND_UPSTREAM and ALL_EXPRESSIONS unconditionally, for BOTH database
    // types. Those two modes previously took the else-branch below - downstream-only, no upward
    // sculpt-delta transfer at all - so routing them here changes non-corrective output, which this
    // port exists to hold fixed. `isCorrectiveDb` gates only the two new modes; the two SM modes are
    // untouched, because they were already here.
    //
    // Guarding rather than declining, because corrective DOWN_UP / ALL_EXPRESSIONS are wanted on the
    // fork's behaviour: they enter with isSM=false and so take the structural rig-walk, exactly as
    // the fork intends. The guard therefore reproduces the fork for corrective databases and the main branch
    // for non-corrective ones, which is the port's requirement in one condition.
    //
    // Two reasons this is a guard and not a wait-and-see (contrast a2985110d, taken unguarded on a
    // testable inertness claim): the fork makes no inertness claim here - it says plainly that non-SM
    // modes gain behaviour - and Proposal A as shipped is admitted-broken for exactly these modes.
    // 0ff1b6e3c's 17.13.19 records that `CollectPredefined*` prefer the artist list whenever the
    // parent is a key, so plain DOWN_UP / ALL silently inherited ARTIST scope rather than the
    // rig-walk this comment claims. Unguarded, we would move non-corrective output twice: once to a
    // state the fork itself calls wrong, then again three commits later when it is fixed.
    //
    // Stability, checked before choosing this shape: no later commit rewrites these four mode lines -
    // they are byte-identical at the fork's HEAD - so this deviation is decided once rather than
    // re-litigated per commit, and it never becomes redundant (after 0ff1b6e3c the intended non-SM
    // behaviour is still masked upward transfer, which the main branch does not do for these modes).
    //
    // ONE FRAGILITY, RECORDED SO IT IS NOT DISCOVERED THE HARD WAY: at the fork's end state
    // `isCorrectiveDb` survives in this function ONLY as an argument to two LOG_INFO calls, making
    // it look like an unused parameter. It is load-bearing here. Do not "clean it up".
    if (calibrationMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_PREDEFINED_DOWNSTREAM_AND_UPSTREAM
        || calibrationMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_ALL_EXPRESSIONS
        || (isCorrectiveDb && calibrationMode == RigCalibration::RigCalibrationMode::DOWNSTREAM_AND_UPSTREAM)
        || (isCorrectiveDb && calibrationMode == RigCalibration::RigCalibrationMode::ALL_EXPRESSIONS))
    {
        const bool isSM = (calibrationMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_PREDEFINED_DOWNSTREAM_AND_UPSTREAM
                           || calibrationMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_ALL_EXPRESSIONS);
        // Null-map guard only: the non-SM path ignores these maps entirely (useArtistDefinedScope
        // is false), but the builder takes them by reference, so empty stand-ins are needed when the
        // pointers are absent. Correctness on the non-SM path does NOT depend on them being empty.
        std::map<std::string, std::vector<std::string>> emptyUpstreamMap;
        std::map<std::string, std::vector<std::string>> emptyDownstreamMap;
        auto &upstreamMap = (predefinedInfluencedExpressionsUpstream != nullptr)
                                ? *predefinedInfluencedExpressionsUpstream : emptyUpstreamMap;
        auto &downstreamMap = (predefinedInfluencedExpressionsDownstream != nullptr)
                                  ? *predefinedInfluencedExpressionsDownstream : emptyDownstreamMap;
        // D24 (port section 15.8.4b): the upstream rule is selected by DATABASE TYPE and nothing
        // else. A non-corrective database keeps the main branch's "artist or nothing" - a fitted expression
        // the artist never keyed contributes no upstreams, so no sculpt delta is transferred to them
        // or to anything downstream of them. A corrective database takes the fork's three-valued
        // rule, where a missing key falls back to the structural rig walk.
        //
        // Deliberately NOT `isSM && !isCorrectiveDb`, although the two are equivalent today: D23
        // keeps the plain modes out of this branch for non-corrective, so `isSM` is already implied.
        // Keying only on the database type means one question decides it, and the branch reads the
        // same as the rest of the corrective/non-corrective splits in this file.
        //
        // Consequence, accepted knowingly: for non-corrective SM modes the write set still rig-walks
        // (traversal A, the collection above) while this map does not, so an artist-unkeyed
        // expression's upstreams are re-evaluated without being derived. That disagreement is the
        // defect the fork records as 26.6 - it is the main branch's behaviour, and 15.8.4b is the decision to
        // keep it rather than change what old databases produce.
        GetPredefinedUpstreamDownstreamParents(fittedExpressions,
                                               allExpressions,
                                               upstreamMap,
                                               downstreamMap,
                                               dnaCalibRig,
                                               rdfReader,
                                               parents,
                                               expressionMaskParentsPairs,
                                               /*useArtistDefinedScope = */ isSM,
                                               /*useOnlyPredefinedAsUpstreams = */ !isCorrectiveDb);
    }
    else
    {
        for (auto it = dependentExpressionsPerFitted.begin(); it != dependentExpressionsPerFitted.end(); ++it)
        {
            const auto &parentName = it->first;
            const auto &children = it->second;

            for (const auto &childName : children)
            {
                parents[childName].push_back(parentName);
                expressionMaskParentsPairs[childName].push_back({ parentName, parentName });
            }
        }
    }

    std::vector<std::string> allDependentExpressions = {};
    allDependentExpressions.insert(allDependentExpressions.end(), dependentExpressionsSet.begin(), dependentExpressionsSet.end());
    allDependentExpressions.insert(allDependentExpressions.end(), upstreamExpressions.begin(), upstreamExpressions.end());

    std::vector<std::string> allNonDependentExpressions = {};

    // if we want to calibrate all expressions, we are going to calibrate firstly the
    // fitted ones, than the dependent and the notDependent expressions
    if (calibrationMode == RigCalibration::RigCalibrationMode::ALL_EXPRESSIONS
        || calibrationMode == RigCalibration::RigCalibrationMode::SHAPES_MODELING_ALL_EXPRESSIONS)
    {
        std::set<std::string> allExpr(allExpressions.begin(), allExpressions.end());

        // remove fitted
        for (const auto &fittedExpr : fittedExpressions)
        {
            allExpr.erase(fittedExpr);
        }

        // remove dependent
        for (const auto &dependentExpr : allDependentExpressions)
        {
            allExpr.erase(dependentExpr);
        }

        allNonDependentExpressions.insert(allNonDependentExpressions.begin(), allExpr.begin(), allExpr.end());
    }

    std::vector<std::string> allNonFittedExpressions;
    allNonFittedExpressions.insert(allNonFittedExpressions.begin(), allDependentExpressions.begin(), allDependentExpressions.end());
    allNonFittedExpressions.insert(allNonFittedExpressions.begin(), allNonDependentExpressions.begin(), allNonDependentExpressions.end());

    // §17.13.16 per-phase expansion of phased ("sequential") expressions.
    //
    // A phased expression (rdf phaseCount > 1) stores its joint/BS data PER PHASE, and the DB carries
    // ONE MODEL PER PHASE: `name` is phase 0 and `name_phase_N` is phase N>=1. The dependency walk,
    // however, resolves RDF indices to BASE expression names (CollectDependentExpressions emits the
    // Complex's Target name), so without this step only phase 0 ever enters the write set and the
    // sculpt-delta recipient maps, and phases >0 silently keep their ingested (autorig) values.
    //
    // Concretely: mouth_lipsSticky_tgt has 3 phases; its complex is `mouth_lipsSticky*1.0 +
    // jaw_open*0.25` and is itself UNPHASED, so an exact-fit jaw_open residual must shift every phase
    // by the same 0.25*delta. Before this expansion only phase 0 received it, so the correction showed
    // on the runtime ph1 copy (slider ~0.33) and vanished on ph2/ph3 (~0.66/1.0).
    //
    // Each expanded phase inherits the base's sculpt parents and mask pairs verbatim (the per-parent
    // multiplier needs no special handling: GetParentsSculptDeltasMultipliers resolves through
    // ExpressionNameToRdfIndexMap, which strips `_phase_N` back to the base RDF index and therefore
    // returns the same PSD multiplier for every phase). Entering the write set also means
    // PropagateDependents re-derives each phase's PCA params, which is the intended behaviour.
    //
    // Gated strictly on the per-phase name existing in the model set, so we never emit a name that
    // model-keyed consumers cannot resolve — the same protection the Phase/Split dependent skip gives.
    // The derived `_phN` copies stay excluded (they are regenerated by dnacalib and have no models).
    // Note: this expands the DEPENDENT/write set only; fitting a phased expression directly is a
    // separate concern and is not addressed here.
    {
        // Expand the sculpt-recipient maps (shared helper, also used at the propagation seam), then
        // mirror the additions into the DNA write set. A phase already present in the write set (ALL
        // modes list every model) is skipped by the helper and by the guard below.
        // Candidates are the WRITE SET, not the parents-map keys: in DOWN_UP the phased expression is
        // in the write set without being a parents key, and it must still be expanded.
        const auto phaseExpansion = ExpandPhasedParents(&allNonFittedExpressions, parents,
                                                        &expressionMaskParentsPairs,
                                                        allExpressions, rdfReader);
        std::vector<std::string> newWriteEntries;
        for (const auto &phaseName : phaseExpansion)
        {
            if (std::find(allNonFittedExpressions.begin(), allNonFittedExpressions.end(), phaseName)
                == allNonFittedExpressions.end())
            {
                newWriteEntries.push_back(phaseName);
            }
        }

        if (!newWriteEntries.empty())
        {
            std::string joined;
            for (const auto &n : newWriteEntries) { joined += n + " "; }
            LOG_INFO("[phase-expand] added {} per-phase write-set entries: [{}]", (int)newWriteEntries.size(), joined);
            allNonFittedExpressions.insert(allNonFittedExpressions.end(), newWriteEntries.begin(), newWriteEntries.end());
        }
    }

    // get multipliers for parent sculpt deltas. they are equal to the multipliers used in the sum function used to produce the complex expression. this is 
    // primarilly for multiplying jaw_open delta in sticky and bite expressions
    std::map<std::string, std::map<std::string, float>> parentsDeltaMultipliers = GetParentsSculptDeltasMultipliers(parents, rdfReader);

    return { allNonFittedExpressions, parents, expressionMaskParentsPairs, parentsDeltaMultipliers };
}

/**
 * @brief Evaluates pca models based on input parameters to get joint and BS deltas. If the forceUpdate is false,
 * joints and BS delatas that already exist in the jointDeltas and blendshapeDeltas will not be updated
 *
 * Neutral and skinning models will not be evaluated, thus if they are in the models, we
 * will get an empty output for them (currently, skinning is not in the expressions names, only neutral)
 */
ExpressionData RigCalibration::EvaluateExpressionFullTarget(
    const std::shared_ptr<const ModelData> &modelData,
    const std::string &exprName,
    const Eigen::VectorXf &params,
    dna::Reader *dnaReader,
    dnac2::RigDefinitionBinaryStreamReader *rdfReader,
    const std::map<std::string, Eigen::VectorXf> *addendParamsOverride)
{
    const auto &model = modelData->GetModel(exprName);
    if (model == nullptr)
    {
        CARBON_CRITICAL("EvaluateExpressionFullTarget: no model for expression '{}'", exprName);
    }
    ExpressionData data = RigCalibrationTools::DecodeExpressionData(model, params, dnaReader);

    // Non-corrective database: the model already encodes the full target shape.
    if (!modelData->IsCorrectiveDatabase())
    {
        return data;
    }
    if (rdfReader == nullptr)
    {
        CARBON_CRITICAL("EvaluateExpressionFullTarget: corrective DB requires a non-null rdfReader "
                        "(expression '{}')", exprName);
    }

    // Build the lookup maps the addend resolver needs (same construction as EvaluateModels'
    // corrective-to-target reconstruction). Per-call cost is acceptable for the G3/G4 callers
    // (design §16.5): G3 runs a handful of times per Calibrate; G4 a few hundred at DNA load.
    const auto modelNames = modelData->GetModelNames();
    const auto nameToRdfIndex = ExpressionNameToRdfIndexMap(modelNames, rdfReader);

    std::map<std::pair<uint16_t, int>, std::string> rdfIndexPhaseToModelName;
    for (const auto &[name, indexAndPhase] : nameToRdfIndex)
    {
        rdfIndexPhaseToModelName[{static_cast<uint16_t>(indexAndPhase.first), indexAndPhase.second}] = name;
    }

    std::map<uint16_t, uint16_t> targetToPsdDef;
    const uint16_t psdCount = rdfReader->getPSDDefinitionCount();
    for (uint16_t p = 0; p < psdCount; ++p)
    {
        targetToPsdDef[rdfReader->getPSDDefinitionTargetExpressionIndex(p)] = p;
    }

    // Mains return an empty addend list; Targets return their (Main + child-Corrective) addends,
    // addressed by owning-Target model name. Throws on any inconsistency (no silent fails).
    const auto addends = ResolveCorrectivePsdAddends(exprName, nameToRdfIndex, rdfIndexPhaseToModelName,
                                                     targetToPsdDef, rdfReader);

    for (const auto &[addendName, multiplier] : addends)
    {
        const auto &addendModel = modelData->GetModel(addendName);
        if (addendModel == nullptr)
        {
            CARBON_CRITICAL("EvaluateExpressionFullTarget: addend model '{}' (of target '{}') not found",
                            addendName, exprName);
        }

        // §24.11 — where an override map is supplied it must be complete. Substituting the PCA mean for
        // a missing addend would silently reconstruct the target against a value the rig does not hold,
        // and the exact-fit residual would absorb the difference; the caller would see a plausible
        // result rather than an error. Note the previous form tested `addendParams.size() == 0`, which
        // conflated "not in the map" with "in the map but empty".
        //
        // Callers that pass no override (the G4 average-actor mask build) legitimately want the mean:
        // there the target's own params ARE the gene-code mean, so the addends should match.
        Eigen::VectorXf addendParams;
        if (addendParamsOverride != nullptr)
        {
            const auto it = addendParamsOverride->find(addendName);
            if (it == addendParamsOverride->end())
            {
                CARBON_CRITICAL("EvaluateExpressionFullTarget: addend '{}' of target '{}' is absent from the "
                                "supplied parameter map. Reconstruction needs its actual value; falling back "
                                "to the PCA mean would silently produce a target built on a value the rig "
                                "does not hold (§24.11).",
                                addendName, exprName);
            }
            addendParams = it->second;
        }
        else
        {
            addendParams = addendModel->DefaultParameters();
        }

        const ExpressionData addendData = RigCalibrationTools::DecodeExpressionData(addendModel, addendParams, dnaReader);

        if (data.jointDeltas.size() != addendData.jointDeltas.size())
        {
            CARBON_CRITICAL("EvaluateExpressionFullTarget: joint-delta size mismatch reconstructing '{}': "
                            "target has {} elements, addend '{}' has {}",
                            exprName, (int)data.jointDeltas.size(), addendName, (int)addendData.jointDeltas.size());
        }
        data.jointDeltas += multiplier * addendData.jointDeltas;

        for (const auto &[meshName, addendBS] : addendData.blendshapeDeltas)
        {
            auto it = data.blendshapeDeltas.find(meshName);
            if (it == data.blendshapeDeltas.end())
            {
                data.blendshapeDeltas[meshName] = multiplier * addendBS;
            }
            else
            {
                if (it->second.cols() != addendBS.cols())
                {
                    CARBON_CRITICAL("EvaluateExpressionFullTarget: blendshape column mismatch for mesh '{}' "
                                    "reconstructing '{}': target {} cols, addend '{}' {} cols",
                                    meshName, exprName, (int)it->second.cols(), addendName, (int)addendBS.cols());
                }
                it->second += multiplier * addendBS;
            }
        }
    }

    return data;
}

void RigCalibration::EvaluateModels(const std::shared_ptr<const ModelData> &modelData,
                                    const std::map<std::string, Eigen::VectorXf> &expressionParameters,
                                    dna::Reader *dnaReader,
                                    std::map<std::string, Eigen::VectorXf> &jointDeltas,
                                    std::map<std::string, std::map<std::string, Eigen::Matrix3Xf>> &blendshapeDeltas,
                                    const bool forceUpdate,
                                    const bool useExternThreadPool,
                                    const std::shared_ptr<TaskThreadPool> &taskThreadPool,
                                    const bool reconstructFromCorrectives,
                                    dnac2::RigDefinitionBinaryStreamReader *rdfReader)
{
    auto modelNames = modelData->GetModelNames();

    // remove neutral and skinning models from the list of expressions as they do not work on the
    // joints deltas principle
    auto neutralIt = std::find(modelNames.begin(), modelNames.end(), modelData->GetNeutralName());
    if (neutralIt != modelNames.end())
    {
        modelNames.erase(neutralIt);
    }

    auto skinningIt = std::find(modelNames.begin(), modelNames.end(), modelData->GetSkinningName());
    if (skinningIt != modelNames.end())
    {
        modelNames.erase(skinningIt);
    }

    int numExpressionModels = static_cast<int>(modelNames.size());

    std::vector<Eigen::VectorXf> threadSafeJointDeltas(numExpressionModels);
    std::vector<std::map<std::string, Eigen::Matrix3Xf>> threadSafeBlendshapeDeltas(numExpressionModels);

    auto evaluateModels = [&](int start, int end)
    {
        for (int i = start; i < end; i++)
        {
            const auto &modelName = modelNames[i];
            const auto &existingJointDeltasIt = jointDeltas.find(modelName);
            const auto &existingBsDeltasIt = blendshapeDeltas.find(modelName);

            bool jointDeltaDoesntExist = existingJointDeltasIt == jointDeltas.end();
            bool bsDeltaDoesntExists = existingBsDeltasIt == blendshapeDeltas.end();

            if ((jointDeltaDoesntExist && bsDeltaDoesntExists) || forceUpdate)
            {
                // skininng and neutral parameters are not evaluated, they get ignored
                if ((modelName != modelData->GetNeutralName()) && (modelName != modelData->GetSkinningName()))
                {
                    auto paramsIt = expressionParameters.find(modelName);
                    if (paramsIt == expressionParameters.end())
                    {
                        // §26.20: this used to log and leave the delta default-constructed, so the
                        // expression contributed ZERO — while EvaluateExpressionFullTarget, reconstructing
                        // the same targets from the same map, substituted the PCA MEAN for the same
                        // condition (§24.11 made that one fatal). Two paths, two silent answers.
                        // All three callers — UpdateExpressions and both wrappers — run an identical
                        // cardinality check immediately before calling in, so a missing entry cannot
                        // happen; if it ever does, it must not be papered over differently in each path.
                        CARBON_CRITICAL("EvaluateModels: no PCA parameters for expression '{}'. The caller is "
                                        "expected to supply a complete map (all three call sites check the "
                                        "count first); contributing zero here would silently disagree with "
                                        "EvaluateExpressionFullTarget, which fails on the same condition.",
                                        modelName);
                    }
                    const auto &currentModel = modelData->GetModel(modelName);
                    const auto expressionData = RigCalibrationTools::DecodeExpressionData(currentModel, paramsIt->second, dnaReader);
                    threadSafeJointDeltas[i] = expressionData.jointDeltas;
                    threadSafeBlendshapeDeltas[i] = expressionData.blendshapeDeltas;
                }
            }
            else
            {
                LOG_INFO("Ignoring PCA params for expression {} since this expression state is already set.", modelName);
            }
        }
    };

    // use appropriate parallelization, depending on the exter thread pool
    if (useExternThreadPool == false)
    {
        TaskThreadPoolUtils::RunTaskRangeAndWait(numExpressionModels, evaluateModels);
    }
    else
    {
        if (taskThreadPool)
        {
            taskThreadPool->AddTaskRangeAndWait(numExpressionModels, evaluateModels);
        }
        else
        {
            evaluateModels(0, numExpressionModels);
        }
    }

    for (int i = 0; i < numExpressionModels; ++i)
    {
        jointDeltas[modelNames[i]] = threadSafeJointDeltas[i];
        blendshapeDeltas[modelNames[i]] = threadSafeBlendshapeDeltas[i];
    }

    // --- Corrective-to-target reconstruction ---
    // When models contain corrective-only deltas (built with --corrective flag), we reconstruct
    // the full target delta by adding back the main addend contributions from the PSD sum function.
    // Formula: Target_full = Corrective_evaluated + sum(Addend_i_evaluated * multiplier_i)
    // Addends come from getSumExpressionFunctionExpressionIndicesWithCorrectives(), which returns
    // Main expressions and parent Corrective expressions (but not the self-corrective).
    if (reconstructFromCorrectives)
    {
        if (!rdfReader)
        {
            CARBON_CRITICAL("reconstructFromCorrectives is true but rdfReader is null");
        }

        // Map model names to RDF expression indices (handles _phase_N suffix stripping)
        const auto nameToRdfIndex = ExpressionNameToRdfIndexMap(modelNames, rdfReader);

        // Build reverse map: (rdfIndex, phase) -> modelName.
        // Using (index, phase) pair as key avoids collisions for phased expressions where
        // multiple model names (e.g., mouth_lipsSticky_tgt, mouth_lipsSticky_tgt_phase_1)
        // share the same RDF expression index.
        std::map<std::pair<uint16_t, int>, std::string> rdfIndexPhaseToModelName;
        for (const auto &[name, indexAndPhase] : nameToRdfIndex)
        {
            auto key = std::make_pair(static_cast<uint16_t>(indexAndPhase.first), indexAndPhase.second);
            rdfIndexPhaseToModelName[key] = name;
        }

        // PSD definitions exist only for Target expressions — Main expressions will not
        // appear in this map and will be skipped during reconstruction (they don't need it).
        std::map<uint16_t, uint16_t> targetToPsdDef;
        uint16_t psdCount = rdfReader->getPSDDefinitionCount();
        for (uint16_t p = 0; p < psdCount; ++p)
        {
            targetToPsdDef[rdfReader->getPSDDefinitionTargetExpressionIndex(p)] = p;
        }

        // Save a copy of the original evaluated deltas before reconstruction.
        // We need the original (corrective) values when looking up addends, because parent
        // Corrective addends are stored under their owning Target's model name and contain
        // the corrective delta — not the reconstructed full target. Reading from the originals
        // ensures addend values are always the pre-reconstruction corrective deltas regardless
        // of processing order.
        const auto originalJointDeltas = jointDeltas;
        const auto originalBlendshapeDeltas = blendshapeDeltas;

        // --- Pre-computation (sequential): identify targets needing reconstruction and
        // validate all addend lookups upfront so the parallel section has no error checking. ---
        struct ReconstructionTarget
        {
            int modelIndex;
            std::string modelName;
            std::vector<std::pair<std::string, float>> addends; // (addendModelName, multiplier)
        };

        std::vector<ReconstructionTarget> targets;

        for (int i = 0; i < numExpressionModels; ++i)
        {
            const auto &modelName = modelNames[i];
            auto nameIt = nameToRdfIndex.find(modelName);
            if (nameIt == nameToRdfIndex.end())
            {
                CARBON_CRITICAL("Model '{}' has no RDF mapping — cannot determine if "
                    "reconstruction is needed", modelName);
            }

            uint16_t exprIndex = static_cast<uint16_t>(nameIt->second.first);

            auto psdIt = targetToPsdDef.find(exprIndex);
            if (psdIt == targetToPsdDef.end())
            {
                // Main expressions don't have PSD definitions — no reconstruction needed.
                // Target expressions must have a PSD definition; if missing, the database
                // is inconsistent.
                if (rdfReader->getExpressionType(exprIndex) == rdf::ExpressionType::Target)
                {
                    CARBON_CRITICAL("Target expression '{}' (index {}, model '{}') has no "
                        "PSD definition",
                        std::string(rdfReader->getExpressionName(exprIndex)),
                        exprIndex, modelName);
                }
                continue;
            }

            uint16_t psdDefIndex = psdIt->second;
            uint16_t complexIdx = rdfReader->getPSDDefinitionComplexExpressionIndex(psdDefIndex);
            uint16_t funcIdx = rdfReader->getExpressionFunctionIndex(complexIdx);

            auto addendIndices = rdfReader->getSumExpressionFunctionExpressionIndicesWithCorrectives(funcIdx);
            auto addendMultipliers = rdfReader->getSumExpressionFunctionMultipliersWithCorrectives(funcIdx);

            ReconstructionTarget target;
            target.modelIndex = i;
            target.modelName = modelName;

            for (uint16_t a = 0; a < addendIndices.size(); ++a)
            {
                uint16_t addendRdfIdx = addendIndices[a];
                float multiplier = addendMultipliers[a];
                auto addendType = rdfReader->getExpressionType(addendRdfIdx);
                std::string addendModelName;

                if (addendType == rdf::ExpressionType::Main)
                {
                    if (rdfReader->getExpressionPhaseCount(addendRdfIdx) > 1)
                    {
                        CARBON_CRITICAL("Phased Main expression '{}' (index {}) found as addend "
                            "while reconstructing target '{}' (index {}, model '{}') — "
                            "reconstruction with phased addends is not supported",
                            std::string(rdfReader->getExpressionName(addendRdfIdx)), addendRdfIdx,
                            std::string(rdfReader->getExpressionName(exprIndex)), exprIndex, modelName);
                    }

                    // All addends must be non-phased (phaseCount == 1); phase 0 is the only
                    // valid phase. Phased addends are caught by the guard above.
                    auto key = std::make_pair(addendRdfIdx, 0);
                    auto it = rdfIndexPhaseToModelName.find(key);
                    if (it == rdfIndexPhaseToModelName.end())
                    {
                        CARBON_CRITICAL("Main addend '{}' (index {}) not found in model database "
                            "while reconstructing target '{}' (index {}, model '{}')",
                            std::string(rdfReader->getExpressionName(addendRdfIdx)), addendRdfIdx,
                            std::string(rdfReader->getExpressionName(exprIndex)), exprIndex, modelName);
                    }
                    addendModelName = it->second;
                }
                else if (addendType == rdf::ExpressionType::Corrective)
                {
                    // Model names refer to Target expressions, not Corrective expressions.
                    // A corrective is defined as Corrective = Target - Complex (subtract function),
                    // so we trace from the corrective index to its owning Target index via the
                    // subtract function's minuend to find the corresponding model name.
                    uint16_t corrFuncIdx = rdfReader->getExpressionFunctionIndex(addendRdfIdx);
                    uint16_t corrTargetIdx = rdfReader->getSubtractExpressionFunctionMinuendExpressionIndex(corrFuncIdx);

                    if (rdfReader->getExpressionPhaseCount(corrTargetIdx) > 1)
                    {
                        CARBON_CRITICAL("Phased Target '{}' (index {}) found as corrective addend "
                            "while reconstructing target '{}' (index {}, model '{}') — "
                            "reconstruction with phased addends is not supported",
                            std::string(rdfReader->getExpressionName(corrTargetIdx)), corrTargetIdx,
                            std::string(rdfReader->getExpressionName(exprIndex)), exprIndex, modelName);
                    }

                    // Non-phased corrective addend; phase 0 is the only valid phase.
                    auto key = std::make_pair(corrTargetIdx, 0);
                    auto it = rdfIndexPhaseToModelName.find(key);
                    if (it == rdfIndexPhaseToModelName.end())
                    {
                        CARBON_CRITICAL("Corrective addend '{}' (index {}) owning target '{}' "
                            "(index {}) not found in model database while reconstructing "
                            "target '{}' (index {}, model '{}')",
                            std::string(rdfReader->getExpressionName(addendRdfIdx)), addendRdfIdx,
                            std::string(rdfReader->getExpressionName(corrTargetIdx)), corrTargetIdx,
                            std::string(rdfReader->getExpressionName(exprIndex)), exprIndex, modelName);
                    }
                    addendModelName = it->second;
                }
                else
                {
                    CARBON_CRITICAL("Unexpected addend type {} for expression '{}' (index {}) "
                        "while reconstructing target '{}' (index {}, model '{}') — "
                        "expected Main or Corrective",
                        static_cast<int>(addendType),
                        std::string(rdfReader->getExpressionName(addendRdfIdx)), addendRdfIdx,
                        std::string(rdfReader->getExpressionName(exprIndex)), exprIndex, modelName);
                }

                // Validate that the addend's evaluated deltas exist and have compatible sizes
                auto addendJointsIt = originalJointDeltas.find(addendModelName);
                if (addendJointsIt == originalJointDeltas.end())
                {
                    CARBON_CRITICAL("Addend '{}' has no evaluated joint deltas while "
                        "reconstructing target '{}' (index {}, model '{}')",
                        addendModelName,
                        std::string(rdfReader->getExpressionName(exprIndex)), exprIndex, modelName);
                }
                if (addendJointsIt->second.size() != originalJointDeltas.at(modelName).size())
                {
                    CARBON_CRITICAL("Joint delta size mismatch while reconstructing target '{}' "
                        "(index {}, model '{}'): target has {} elements, addend '{}' has {} elements",
                        std::string(rdfReader->getExpressionName(exprIndex)), exprIndex, modelName,
                        originalJointDeltas.at(modelName).size(),
                        addendModelName, addendJointsIt->second.size());
                }

                const auto &addendBS = originalBlendshapeDeltas.at(addendModelName);
                for (const auto &[meshName, addendMeshBS] : addendBS)
                {
                    auto targetBSIt = originalBlendshapeDeltas.at(modelName).find(meshName);
                    if (targetBSIt != originalBlendshapeDeltas.at(modelName).end() &&
                        targetBSIt->second.cols() != addendMeshBS.cols())
                    {
                        CARBON_CRITICAL("Blendshape delta column count mismatch for mesh '{}' "
                            "while reconstructing target '{}' (index {}, model '{}'): "
                            "target has {} cols, addend '{}' has {} cols",
                            meshName,
                            std::string(rdfReader->getExpressionName(exprIndex)), exprIndex, modelName,
                            targetBSIt->second.cols(),
                            addendModelName, addendMeshBS.cols());
                    }
                }

                target.addends.push_back({addendModelName, multiplier});
            }

            targets.push_back(std::move(target));
        }

        // --- Parallel reconstruction: compute addend sums ---
        // Each target's reconstruction reads only from originalJointDeltas/originalBlendshapeDeltas
        // (immutable copies) and writes to its own slot in thread-safe vectors.
        int numTargets = static_cast<int>(targets.size());
        std::vector<Eigen::VectorXf> reconstructedJoints(numTargets);
        std::vector<std::map<std::string, Eigen::Matrix3Xf>> reconstructedBS(numTargets);

        auto reconstructTargets = [&](int start, int end)
        {
            for (int t = start; t < end; ++t)
            {
                const auto &target = targets[t];

                // Start with the corrective delta (already evaluated)
                reconstructedJoints[t] = originalJointDeltas.at(target.modelName);
                reconstructedBS[t] = originalBlendshapeDeltas.at(target.modelName);

                for (const auto &[addendModelName, multiplier] : target.addends)
                {
                    reconstructedJoints[t] += multiplier * originalJointDeltas.at(addendModelName);

                    // For joints-only models the addend BS map is empty — this loop is a no-op
                    const auto &addendBS = originalBlendshapeDeltas.at(addendModelName);
                    for (const auto &[meshName, addendMeshBS] : addendBS)
                    {
                        auto it = reconstructedBS[t].find(meshName);
                        if (it != reconstructedBS[t].end())
                        {
                            it->second += multiplier * addendMeshBS;
                        }
                    }
                }
            }
        };

        if (useExternThreadPool == false)
        {
            TaskThreadPoolUtils::RunTaskRangeAndWait(numTargets, reconstructTargets);
        }
        else
        {
            if (taskThreadPool)
            {
                taskThreadPool->AddTaskRangeAndWait(numTargets, reconstructTargets);
            }
            else
            {
                reconstructTargets(0, numTargets);
            }
        }

        // Write reconstructed results back to the output maps
        for (int t = 0; t < numTargets; ++t)
        {
            const auto& tName = targets[t].modelName;
            jointDeltas[tName] = std::move(reconstructedJoints[t]);
            blendshapeDeltas[tName] = std::move(reconstructedBS[t]);
        }
    }
}

namespace
{

/**
 * @brief Repacks a flat joint-delta vector (9 floats per joint, layout
 *        [tx,ty,tz, rx_deg,ry_deg,rz_deg, sx,sy,sz, ...]) into the (3 x 3*jointCount) target
 *        matrix layout expected by IdentityBlendModel evaluation output and
 *        ExpressionParametersFittingOptimization::RegisterPose:
 *          cols [0 .. jointCount)              -> per-joint translations (xyz)
 *          cols [jointCount .. 2*jointCount)   -> per-joint rotations (xyz, DEGREES)
 *          cols [2*jointCount .. 3*jointCount) -> per-joint scales (xyz)
 *
 * Unit convention: dnac2::Rig::getJointsDelta returns rotations in DEGREES — the same
 * unit convention as the model output and the inverse direction used by
 * RigCalibration::ConvertJointDeltasToRigCalib2Input (which produces what
 * dnac2::Rig::setJointsDelta consumes). The IdentityBlendModel's rotation columns are
 * also in degrees (see DecodeExpressionModelData's rotation = degToRad * model_output
 * conversion at RigCalibrationTools.cpp:79-83). So we copy rotations through unchanged.
 *
 * NOTE: an earlier version of this function multiplied rotations by radToDeg under the
 * (incorrect) assumption that the DNA stores radians. That produced ~57x inflated
 * targets, which the fit then "solved" with ~57x inflated PCA params. Those
 * inflated params were invisible to non-corrective DB calibration (the legacy fit
 * path doesn't read m_expressionStates), but they corrupted G1c's per-dependent
 * propagation and any forward-evaluation of the cache (e.g. the
 * --ingest_roundtrip_save_dna diagnostic, which produced spaghetti faces).
 */
Eigen::Matrix<float, 3, -1> JointFlatToTargetMatrix(const std::vector<float> &jointsFlat, int jointCount)
{
    constexpr int dofPerJoint = 9;
    if ((int)jointsFlat.size() != dofPerJoint * jointCount)
    {
        CARBON_CRITICAL("joint delta flat-vector size {} does not match expected {} = 9 * {} jointCount",
                        jointsFlat.size(), dofPerJoint * jointCount, jointCount);
    }
    Eigen::Matrix<float, 3, -1> mat(3, 3 * jointCount);
    for (int j = 0; j < jointCount; ++j)
    {
        const int base = dofPerJoint * j;
        // translation
        mat(0, j) = jointsFlat[base + 0];
        mat(1, j) = jointsFlat[base + 1];
        mat(2, j) = jointsFlat[base + 2];
        // rotation (already in degrees in both DNA and model space)
        mat(0, jointCount + j) = jointsFlat[base + 3];
        mat(1, jointCount + j) = jointsFlat[base + 4];
        mat(2, jointCount + j) = jointsFlat[base + 5];
        // scale
        mat(0, 2 * jointCount + j) = jointsFlat[base + 6];
        mat(1, 2 * jointCount + j) = jointsFlat[base + 7];
        mat(2, 2 * jointCount + j) = jointsFlat[base + 8];
    }
    return mat;
}

/**
 * @brief Assembles a dense (3 x sum(perMeshVtxCount)) blendshape target matrix from the
 *        sparse per-mesh corrective deltas stored in `dnaCalibRig` for expression (exprIdx, phase).
 *
 * Mesh ordering follows `blendshapeMeshIndices` (the list returned by GetMeshWithBlendshapeIndices),
 * which is also the order the IdentityBlendModel was constructed against. Returns the
 * concatenated dense matrix; missing vertices are zero.
 *
 * Thread-safety: dnac2::Rig::getCorrectiveBlendShape{Deltas,VertexIndices} return views into
 * a mutable internal cache on the Rig (same race pattern as getJointsDelta, Finding #58).
 * Parallel callers on the same Rig must serialize these reads via `bsReadMutex`. Inside this
 * function we use GetCorrectiveBlendShape*Safe to copy each (deltas, indices) pair under the
 * lock so views aren't held across other threads' parallel calls. Single-threaded callers can
 * pass a per-call-site std::mutex that's never contended; the cost of the uncontended lock is
 * a few ns per call and not worth a separate code path.
 */
Eigen::Matrix<float, 3, -1> BlendshapeSparsePerMeshToTargetMatrix(
    dnac2::Rig *dnaCalibRig,
    uint16_t exprIdx,
    uint16_t phase,
    const std::vector<int> &blendshapeMeshIndices,
    const std::vector<int> &perMeshVtxCount,
    std::mutex &bsReadMutex)
{
    int totalVerts = 0;
    for (int n : perMeshVtxCount) { totalVerts += n; }
    Eigen::Matrix<float, 3, -1> bsMat = Eigen::Matrix<float, 3, -1>::Zero(3, totalVerts);

    int colOffset = 0;
    for (size_t m = 0; m < blendshapeMeshIndices.size(); ++m)
    {
        // dnac2's corrective-BS storage is keyed by the *global* mesh index that the
        // writer (RigCalibration.cpp ~line 3912 -> dnac2::Rig::setCorrectiveBlendShape)
        // passes in. The BS-list-local loop index m is only equal to the global index
        // when blendshapeMeshIndices == [0, 1, ..., n-1]. For DNAs that skip non-BS
        // meshes in the BS list (e.g. saliva, eyeshell, eyelashes) the two diverge and
        // passing m would silently read the wrong storage slot. Use the global index.
        const uint16_t meshIdx = (uint16_t)blendshapeMeshIndices[m];
        // Both calls grab the same mutex; pairing them avoids any thread reading deltas
        // and indices that come from different cached (expr, phase, mesh) state.
        const auto deltas = GetCorrectiveBlendShapeDeltasSafe(dnaCalibRig, exprIdx, phase, meshIdx, bsReadMutex);
        const auto indices = GetCorrectiveBlendShapeVertexIndicesSafe(dnaCalibRig, exprIdx, phase, meshIdx, bsReadMutex);
        if (deltas.size() != indices.size())
        {
            LOG_WARNING("BS deltas/indices size mismatch for expr={} phase={} mesh={} ({} vs {}). Skipping this mesh.",
                        exprIdx, phase, meshIdx, deltas.size(), indices.size());
            colOffset += perMeshVtxCount[m];
            continue;
        }
        const int meshVtxCount = perMeshVtxCount[m];
        int nOutOfRange = 0;
        for (size_t k = 0; k < indices.size(); ++k)
        {
            const uint32_t vIdx = indices[k];
            if ((int)vIdx >= meshVtxCount)
            {
                // After the indexing fix above this branch should be unreachable for
                // well-formed DNAs. Kept as a defensive guard: out-of-range entries are
                // skipped rather than crashing, and the projection treats the missing
                // contribution as zero (benign for ingestion accuracy).
                ++nOutOfRange;
                continue;
            }
            const tdm::fvec3 d = deltas[k];
            bsMat(0, colOffset + (int)vIdx) = d[0];
            bsMat(1, colOffset + (int)vIdx) = d[1];
            bsMat(2, colOffset + (int)vIdx) = d[2];
        }
        if (nOutOfRange > 0)
        {
            LOG_WARNING("Skipped {}/{} BS deltas with out-of-range vertex indices (expr={} phase={} mesh={}, meshVerts={}).",
                        nOutOfRange, indices.size(), exprIdx, phase, meshIdx, meshVtxCount);
        }
        colOffset += meshVtxCount;
    }
    return bsMat;
}

/**
 * @brief Build an equivalent D=3 view of a D=-1 IdentityBlendModel by deep-copying its
 *        RegionData. Used at ingestion time to bridge between the joint+BS-delta-keyed
 *        @c IdentityBlendModel<float,-1> exposed by @c ModelData and the (default-D=3)
 *        @c IdentityBlendModel<float> that @c SculptFittingOptimization::RegisterPose
 *        expects in its signature.
 *
 * The two templates store the SAME underlying data: a (3 x modelDim) Base() matrix plus
 * per-region modes/vertexIDs/weights. The difference is purely the compile-time row count
 * on the Eigen::Matrix template parameter D. Copying field-by-field is safe because
 * Eigen converts Matrix<float, -1, -1> -> Matrix<float, 3, -1> as long as the runtime
 * row count is 3 (which it always is for joint+BS-delta models).
 *
 * We COPY (not @c std::move) so the source model remains usable — calibration's existing
 * D=3 view pattern (e.g. RigCalibration.cpp:2493) destructively moves because the source
 * is discarded; we can't do that here because @c modelData owns the source model.
 *
 * The returned model is built with @c buildSparseMatrix=true because
 * @c IdentityBlendModel::Evaluate(DiffData) -- the path RegisterPose takes -- requires
 * the sparse matrix.
 */
std::shared_ptr<IdentityBlendModel<float>> BuildD3ModelViewFromMinus1(
    const IdentityBlendModel<float, -1> &src)
{
    auto dst = std::make_shared<IdentityBlendModel<float>>();
    std::vector<IdentityBlendModel<float>::RegionData> regions;
    regions.reserve(src.NumRegions());
    for (int r = 0; r < src.NumRegions(); ++r)
    {
        IdentityBlendModel<float>::RegionData rd;
        rd.regionName = src.RegionName(r);
        rd.modes      = src.RegionModes(r);
        rd.vertexIDs  = src.RegionVertexIds(r);
        rd.weights    = src.RegionWeights(r);
        rd.modeNames  = src.ModeNames(r);
        regions.push_back(std::move(rd));
    }
    Eigen::Matrix<float, 3, -1> baseCopy = src.Base();
    dst->SetModel(std::move(baseCopy), std::move(regions), /*buildSparseMatrix=*/true);
    return dst;
}

/**
 * @brief Compute target mesh vertices for EVERY blendshape-carrying mesh by running the
 *        autorig's delta-space target tensor through the rig's forward path.
 *
 * Mirrors the gather/scatter+degToRad+EvaluateWithPerMeshBlendshapes chain in
 * @c SculptFittingOptimization<T>::RegisterPose (ExpressionFitting.cpp:78-141 and
 * 1575-1646), but applied once with a constant delta tensor (no autodiff) to produce
 * the multi-mesh target the geometric fit drives against.
 *
 * IMPORTANT — keep in sync with ExpressionFitting.cpp's gather/scatter logic.
 * If the model's joint encoding (translations / rotations(deg) / scales in
 * columns [0, nJ) / [nJ, 2nJ) / [2nJ, 3nJ)) or the BS column ordering ever changes
 * in ExpressionFitting.cpp, this function must change to match or the target meshes
 * will be wrong (and the GN solver will minimise the wrong residual).
 *
 * @param deltaTarget          (3 x modelDim) target tensor matching the layout produced
 *                             by @c JointFlatToTargetMatrix concatenated with
 *                             @c BlendshapeSparsePerMeshToTargetMatrix:
 *                               cols [0,           numJoints):    joint translations
 *                               cols [numJoints,   2*numJoints):  joint rotations (DEGREES)
 *                               cols [2*numJoints, 3*numJoints):  joint scales
 *                               cols [3*numJoints, end):          per-mesh BS deltas, in the
 *                                                                 order of @p bsMeshIndices,
 *                                                                 sized by @p perBsMeshVtxCount.
 *                             modelDim must equal 3*numJoints (joints-only) OR
 *                             3*numJoints + sum(perBsMeshVtxCount) (joints + all BS meshes).
 * @param rigGeometry          Rig forward evaluator. Caller must clone before parallel use —
 *                             @c EvaluateWithPerMeshBlendshapes mutates @c RigGeometry::State.
 * @param numJoints            Number of joints in the rig.
 * @param bsMeshIndices        Mesh indices for which we want target vertices. Typically
 *                             equals @c rigGeometry->GetBlendshapeMeshIndices() (the order
 *                             also used to assemble @c deltaTarget's BS columns).
 * @param perBsMeshVtxCount    Vertex count per BS mesh, in @p bsMeshIndices order.
 * @return                     One @c (3 x numVerts) matrix per entry in @p bsMeshIndices,
 *                             in the same order. Caller is responsible for keying these by
 *                             mesh name if downstream wants a map.
 */
std::vector<Eigen::Matrix<float, 3, -1>> ComputeTargetVerticesAllMeshes(
    const Eigen::Matrix<float, 3, -1> &deltaTarget,
    const std::shared_ptr<RigGeometry<float>> &rigGeometry,
    int numJoints,
    const std::vector<int> &bsMeshIndices,
    const std::vector<int> &perBsMeshVtxCount)
{
    constexpr float degToRad = static_cast<float>(CARBON_PI) / 180.0f;
    const int jointCols = 3 * numJoints;

    // Build the flat joint vector (9 * numJoints) in column-major layout of a
    // (3, 3*numJoints) matrix with columns [trans_j, rot_j_rad, scale_j] per joint.
    Eigen::Matrix<float, -1, 1> flatJoints(9 * numJoints);
    for (int j = 0; j < numJoints; ++j)
    {
        flatJoints(9 * j + 0) = deltaTarget(0, j);
        flatJoints(9 * j + 1) = deltaTarget(1, j);
        flatJoints(9 * j + 2) = deltaTarget(2, j);
        flatJoints(9 * j + 3) = deltaTarget(0, numJoints + j) * degToRad;
        flatJoints(9 * j + 4) = deltaTarget(1, numJoints + j) * degToRad;
        flatJoints(9 * j + 5) = deltaTarget(2, numJoints + j) * degToRad;
        flatJoints(9 * j + 6) = deltaTarget(0, 2 * numJoints + j);
        flatJoints(9 * j + 7) = deltaTarget(1, 2 * numJoints + j);
        flatJoints(9 * j + 8) = deltaTarget(2, 2 * numJoints + j);
    }

    // BS deltas per mesh. Extract each mesh's column slab from deltaTarget. If the model
    // is joints-only (deltaTarget has only the 3*numJoints joint columns), pass zero BS
    // blocks — the rig forward will run with no BS contribution.
    std::vector<DiffDataMatrix<float, 3, -1>> diffBs;
    diffBs.reserve(bsMeshIndices.size());
    int bsCursor = jointCols;
    if ((int)bsMeshIndices.size() != (int)perBsMeshVtxCount.size())
    {
        CARBON_CRITICAL("ComputeTargetVerticesAllMeshes: bsMeshIndices size {} does not match perBsMeshVtxCount size {}",
                        bsMeshIndices.size(), perBsMeshVtxCount.size());
    }
    for (int i = 0; i < (int)bsMeshIndices.size(); ++i)
    {
        const int n = perBsMeshVtxCount[i];
        Eigen::Matrix<float, 3, -1> block;
        if (deltaTarget.cols() >= bsCursor + n)
        {
            block = deltaTarget.middleCols(bsCursor, n);
        }
        else
        {
            // Joints-only model (or truncated) — feed zeros. Surfaces unmodified BS deltas
            // for this mesh in the forward path.
            block = Eigen::Matrix<float, 3, -1>::Zero(3, n);
        }
        diffBs.emplace_back(3, n, DiffData<float>(block));
        bsCursor += n;
    }

    DiffData<float> diffJoints(std::move(flatJoints));
    DiffDataAffine<float, 3, 3> identityXfm;  // default ctor = identity transform

    auto state = rigGeometry->EvaluateWithPerMeshBlendshapes(
        identityXfm, diffJoints, diffBs, bsMeshIndices);

    auto vertsList = state.MoveVertices();
    if ((int)vertsList.size() != (int)bsMeshIndices.size())
    {
        CARBON_CRITICAL("ComputeTargetVerticesAllMeshes: rig forward returned {} mesh outputs for {} requested",
                        vertsList.size(), bsMeshIndices.size());
    }

    std::vector<Eigen::Matrix<float, 3, -1>> result;
    result.reserve(vertsList.size());
    for (auto &dm : vertsList)
    {
        result.emplace_back(dm.Matrix());
    }
    return result;
}

// =========================================================================================
// Phase C — corrective-DB geometric ingestion (depth-ordered).
//
// In a corrective DB, a Target's PCA model encodes only the *corrective delta* on top of
// the sum of its PSD addends (Mains + parent Correctives). The DNA's Target slot stores the
// *full* target shape (joint+BS deltas). So ingestion can't fit each expression in isolation
// like the non-corrective path: a Target's geometric fit must reconstruct its full mesh as
// (frozen addends + the corrective being optimized) through the rig, then match it to the
// full target mesh. That requires the addends to already be ingested — hence PSD-depth
// ordering (shallower first), with each Target's addends frozen at their already-ingested
// cache values.
//
// This reuses the calibration-side corrective engine
// (SculptFittingOptimization::RegisterMultiplePosesPerRegionProjectToLinearCorrective, "G1a")
// in its all-frozen-addends configuration — the same configuration FitExpressionsByPsdDepth
// uses for DOWNSTREAM-mode per-target fits. Per the 2026-06-25 design decision (§17.10 / "C1"),
// we accept that this gene-code-projects the corrective at ingestion (unlike the free-fit
// non-corrective path); revisit only if the one-scenario test shows over-constraint.
//
// Mains (PSD depth 1, no addends) are fit with the plain free geometric RegisterPose, exactly
// like the non-corrective path.
//
// Within a depth layer, fits are parallelised: every addend referenced is from a strictly
// shallower layer (already finalised in `cache`), so there are no read/write races on `cache`
// during a layer. The layer's results are merged into `cache` single-threaded between layers.
// =========================================================================================
std::map<std::string, Eigen::VectorXf> IngestCorrectiveDbDepthOrdered(
    const std::shared_ptr<const ModelData> &modelData,
    dnac2::Rig *dnaCalibRig,
    dna::Reader *dnaReader,
    dnac2::RigDefinitionBinaryStreamReader *rdfReader,
    const std::shared_ptr<const RigGeometry<float>> &rigGeometry,
    float regularization)
{
    const auto &allModelNames = modelData->GetModelNames();
    const std::string &neutralName = modelData->GetNeutralName();
    const std::string &skinningName = modelData->GetSkinningName();

    std::vector<std::string> exprNames;
    exprNames.reserve(allModelNames.size());
    for (const auto &name : allModelNames)
    {
        if (name == neutralName || name == skinningName) { continue; }
        exprNames.push_back(name);
    }

    // PSD lookup caches (mirror FitAllExpressionsJointly's setup).
    const auto nameToRdfIndex = RigCalibration::ExpressionNameToRdfIndexMap(allModelNames, rdfReader);
    std::map<std::pair<uint16_t, int>, std::string> rdfIndexPhaseToModelName;
    for (const auto &[name, ip] : nameToRdfIndex)
    {
        rdfIndexPhaseToModelName[{ static_cast<uint16_t>(ip.first), ip.second }] = name;
    }
    std::map<uint16_t, uint16_t> targetToPsdDef;
    const uint16_t psdCount = rdfReader->getPSDDefinitionCount();
    for (uint16_t p = 0; p < psdCount; ++p)
    {
        targetToPsdDef[rdfReader->getPSDDefinitionTargetExpressionIndex(p)] = p;
    }

    // Mesh metadata (same as the non-corrective geometric path).
    const std::vector<int> blendshapeMeshIndices = GetMeshWithBlendshapeIndices(dnaReader);
    std::vector<int> perMeshVtxCount;
    perMeshVtxCount.reserve(blendshapeMeshIndices.size());
    for (int meshId : blendshapeMeshIndices)
    {
        perMeshVtxCount.push_back((int)dnaReader->getVertexPositionCount((uint16_t)meshId));
    }
    int totalBsCols = 0;
    for (int n : perMeshVtxCount) { totalBsCols += n; }
    const int jointCount = (int)dnaReader->getJointCount();
    const int jointCols = 3 * jointCount;

    // Rig BS-mesh layout + targetToModelMapping (mesh name -> model column range), with the
    // same dna/rig BS-order validation the non-corrective path performs.
    const int rigJointCount = (int)rigGeometry->GetJointRig().NumJoints();
    if (jointCount != rigJointCount)
    {
        CARBON_CRITICAL("IngestCorrectiveDbDepthOrdered: dna jointCount ({}) != rig jointCount ({}).",
                        jointCount, rigJointCount);
    }
    const auto rgBsMeshIndices = rigGeometry->GetBlendshapeMeshIndices();
    if ((int)blendshapeMeshIndices.size() != (int)rgBsMeshIndices.size())
    {
        CARBON_CRITICAL("IngestCorrectiveDbDepthOrdered: dnaReader reports {} BS meshes but rigGeometry reports {}.",
                        blendshapeMeshIndices.size(), rgBsMeshIndices.size());
    }
    for (int i = 0; i < (int)blendshapeMeshIndices.size(); ++i)
    {
        if (blendshapeMeshIndices[i] != rgBsMeshIndices[i])
        {
            CARBON_CRITICAL("IngestCorrectiveDbDepthOrdered: BS mesh index mismatch at {}: dna={} rig={}.",
                            i, blendshapeMeshIndices[i], rgBsMeshIndices[i]);
        }
    }
    // The meshes the geometric fit compares against. For a model that carries blendshape columns this
    // has to be the blendshape meshes, because that is where those columns live. A joints-only model
    // has no such columns, and on a dna that carries no blendshapes at all the list is empty — which
    // would leave the fit with no geometry to look at and silently hand back the initial parameters.
    // Fall back to the meshes the database declares its identity model covers, the same set the
    // autorig fits the neutral against.
    std::vector<int> targetMeshIndices = rgBsMeshIndices;
    if (targetMeshIndices.empty())
    {
        targetMeshIndices = modelData->GetModelMeshIds();
        LOG_INFO("[ingest-corrective] the dna carries no blendshape meshes; fitting against the {} mesh(es) the database declares",
                 (int)targetMeshIndices.size());
    }
    if (targetMeshIndices.empty())
    {
        CARBON_CRITICAL("IngestCorrectiveDbDepthOrdered: nothing to fit against — the dna carries no blendshape meshes "
                        "and the database declares no mesh ids. Refusing to run a fit with no geometry.");
    }

    std::vector<int> targetMeshVtxCount;
    std::vector<std::string> targetMeshNames;
    std::map<std::string, std::pair<int, int>> targetToModelMapping;
    {
        int cursor = jointCols;
        for (int i = 0; i < (int)targetMeshIndices.size(); ++i)
        {
            const int n = (int)rigGeometry->GetMesh(targetMeshIndices[i]).NumVertices();
            const std::string name = rigGeometry->GetMeshName(targetMeshIndices[i]);
            targetMeshVtxCount.push_back(n);
            targetMeshNames.push_back(name);
            targetToModelMapping[name] = std::make_pair(cursor, n);
            cursor += n;
        }
    }

    // PSD depth per expression; group expressions by depth.
    PsdDepthMemo depthMemo;
    std::map<int, std::vector<std::string>> exprsByDepth;
    int maxDepth = 1;
    for (const auto &name : exprNames)
    {
        if (nameToRdfIndex.find(name) == nameToRdfIndex.end())
        {
            // Model exists but DNA doesn't carry the expression — falls back later.
            continue;
        }
        const int d = ComputeTargetPsdDepth(
            name, nameToRdfIndex, rdfIndexPhaseToModelName, targetToPsdDef, rdfReader, depthMemo);
        exprsByDepth[d].push_back(name);
        maxDepth = std::max(maxDepth, d);
    }

    LOG_INFO("[ingest-corrective] {} expressions across {} PSD-depth layers (maxDepth={})",
             (int)exprNames.size(), (int)exprsByDepth.size(), maxDepth);

    // Which of the two geometric routes each expression took. Worth reporting because the choice is
    // made per model rather than per run, so a database can be partly one and partly the other, and
    // nothing else in the log would say so.
    std::atomic<int> nJointsOnlyGeometric{ 0 };

    // fitBlendshapes keeps its default of true here and is overridden per expression below: a
    // joints-only model has no blendshape columns, and leaving it on would make the multi-mesh
    // overload gather columns past the end of that model's Evaluate output.
    SculptFittingParams<float> sfp;
    sfp.modelRegularization = regularization;
    sfp.p2pWeight = 1.0f;
    sfp.fitRigid = false;
    sfp.numIterations = 3;

    // Running cache, accumulated layer by layer. Read-only within a layer (addends are from
    // strictly shallower layers); written single-threaded between layers.
    std::map<std::string, Eigen::VectorXf> cache;
    std::mutex dnaRigReadMutex;

    const auto totalStart = std::chrono::steady_clock::now();

    for (int depth = 1; depth <= maxDepth; ++depth)
    {
        auto layerIt = exprsByDepth.find(depth);
        if (layerIt == exprsByDepth.end()) { continue; }
        const auto &layer = layerIt->second;
        const int layerN = (int)layer.size();

        std::vector<Eigen::VectorXf> layerParams(layerN);
        std::vector<char>            layerOk(layerN, false); // not vector<bool>: written per index from several threads

        TaskThreadPoolUtils::RunTaskRangeAndWait(layerN, [&](int start, int end)
        {
            auto localRig = rigGeometry->Clone();
            for (int li = start; li < end; ++li)
            {
                const std::string &name = layer[li];
                const auto rdfIt = nameToRdfIndex.find(name);
                const uint16_t exprIdx = (uint16_t)rdfIt->second.first;
                const uint16_t phase   = (uint16_t)rdfIt->second.second;

                const auto &model = modelData->GetModel(name);
                if (!model)
                {
                    LOG_WARNING("[ingest-corrective] no model for '{}' — skipping", name);
                    continue;
                }

                try
                {
                    const int modelDim = model->NumVertices();
                    const bool isJointsOnly = (modelDim == jointCols);
                    if (!isJointsOnly && (modelDim - jointCols) != totalBsCols)
                    {
                        LOG_WARNING("[ingest-corrective] model dim {} != assembled target {} for '{}' — skipping",
                                    modelDim, jointCols + totalBsCols, name);
                        continue;
                    }
                    // Build the full target delta tensor from the Target's stored DNA deltas,
                    // then evaluate the rig to get the target mesh for every mesh we fit against.
                    Eigen::Matrix<float, 3, -1> target(3, modelDim);
                    {
                        const std::vector<float> jointsFlat =
                            GetJointsDeltaSafe(dnaCalibRig, exprIdx, phase, dnaRigReadMutex);
                        target.leftCols(jointCols) = JointFlatToTargetMatrix(jointsFlat, jointCount);
                        if (!isJointsOnly)
                        {
                            target.rightCols(modelDim - jointCols) = BlendshapeSparsePerMeshToTargetMatrix(
                                dnaCalibRig, exprIdx, phase, blendshapeMeshIndices, perMeshVtxCount, dnaRigReadMutex);
                        }
                    }
                    const std::vector<Eigen::Matrix<float, 3, -1>> targetMeshesVec =
                        ComputeTargetVerticesAllMeshes(target, localRig, jointCount, targetMeshIndices, targetMeshVtxCount);

                    std::map<std::string, Eigen::Matrix3Xf> targetVerticesMap;
                    std::map<std::string, Eigen::VectorXf>  masksMap;
                    for (int m = 0; m < (int)targetMeshNames.size(); ++m)
                    {
                        targetVerticesMap[targetMeshNames[m]] = targetMeshesVec[m];
                        masksMap[targetMeshNames[m]] = Eigen::VectorXf::Ones(targetMeshVtxCount[m]);
                    }

                    const auto exprType = rdfReader->getExpressionType(exprIdx);

                    if (exprType == rdf::ExpressionType::Main)
                    {
                        // Main: free geometric fit, no addends (identical to the non-corrective path).
                        auto modelD3 = CloneToD3(model);
                        SculptFittingState<float> init;
                        init.toTargetTransform = Affine<float, 3, 3>();
                        init.pcaParameters = modelD3->DefaultParameters();

                        SculptFittingParams<float> exprSfp = sfp;
                        exprSfp.fitBlendshapes = !isJointsOnly;
                        if (isJointsOnly) { ++nJointsOnlyGeometric; }

                        // RegisterPoseJointsOnly asks the same mesh-space question with the joints
                        // alone, which the multi-mesh overload cannot do: it gathers blendshape
                        // columns this model does not have, and it drops any target mesh that
                        // carries no blendshapes.
                        SculptFittingState<float> res = isJointsOnly
                            ? SculptFittingOptimization<float>::RegisterPoseJointsOnly(
                                targetVerticesMap, targetToModelMapping, init, localRig, modelD3, exprSfp)
                            : SculptFittingOptimization<float>::RegisterPose(
                                targetVerticesMap, masksMap, targetToModelMapping, init, localRig, modelD3, exprSfp);
                        layerParams[li] = res.pcaParameters;
                        layerOk[li] = true;
                    }
                    else
                    {
                        // Corrective: fit corrective + frozen addends through the rig to match
                        // the full target mesh. All addends are frozen at their already-ingested
                        // (shallower-depth) cache values. A joints-only model has to come through
                        // here too rather than take the free fit above: the free fit knows nothing
                        // of the addends, so it would ask the corrective alone to explain a mesh
                        // that carries their contribution as well, and it cannot.
                        auto correctiveModel = CloneToD3(model);
                        std::vector<Eigen::MatrixXf> gcMats;
                        std::vector<Eigen::VectorXf>  gcMeans;
                        RigCalibration::GetLinearSubspacePerRegionSeparateModels(
                            modelData->GetExpressionGeneCodeModes(name), gcMats, gcMeans);

                        const auto addendList = ResolveCorrectivePsdAddends(
                            name, nameToRdfIndex, rdfIndexPhaseToModelName, targetToPsdDef, rdfReader);

                        std::vector<CorrectiveFitAddendSpec<float>> specs;
                        std::map<std::string, CorrectiveFitAddendData<float>> addendsMap;
                        bool addendMissing = false;
                        std::string missingName;
                        for (const auto &[aName, mult] : addendList)
                        {
                            specs.push_back({ aName, mult });
                            if (addendsMap.count(aName)) { continue; }

                            CorrectiveFitAddendData<float> data;
                            const auto srcModel = modelData->GetModel(aName);
                            if (!srcModel) { addendMissing = true; missingName = aName; break; }
                            data.model = CloneToD3(srcModel);
                            RigCalibration::GetLinearSubspacePerRegionSeparateModels(
                                modelData->GetExpressionGeneCodeModes(aName), data.geneCodeMatrices, data.geneCodeMeans);

                            // Addend must have been ingested at a strictly shallower depth.
                            const auto cacheIt = cache.find(aName);
                            if (cacheIt == cache.end()) { addendMissing = true; missingName = aName; break; }
                            data.freezeValue = cacheIt->second;
                            addendsMap.emplace(aName, std::move(data));
                        }
                        if (addendMissing)
                        {
                            LOG_WARNING("[ingest-corrective] target '{}' (depth {}) addend '{}' not yet ingested "
                                        "— skipping (depth ordering violated?)", name, depth, missingName);
                            continue;
                        }

                        SculptFittingState<float> init;
                        init.toTargetTransform = Affine<float, 3, 3>();
                        init.pcaParameters = correctiveModel->DefaultParameters();

                        // With fitBlendshapes off the engine keeps the meshes that carry no blendshapes
                        // instead of dropping them, and evaluates the rig through the joints alone —
                        // which is exactly what a joints-only model needs.
                        SculptFittingParams<float> exprSfp = sfp;
                        exprSfp.fitBlendshapes = !isJointsOnly;
                        if (isJointsOnly) { ++nJointsOnlyGeometric; }

                        auto results = SculptFittingOptimization<float>::RegisterMultiplePosesPerRegionProjectToLinearCorrective(
                            { targetVerticesMap }, { targetToModelMapping }, { init }, localRig,
                            { correctiveModel }, { gcMats }, { gcMeans }, { name }, { specs }, addendsMap,
                            { masksMap }, exprSfp);

                        if (results.size() != 1)
                        {
                            LOG_WARNING("[ingest-corrective] engine returned {} results for single target '{}'",
                                        results.size(), name);
                            continue;
                        }
                        layerParams[li] = results[0].correctiveState.pcaParameters;
                        layerOk[li] = true;
                    }

                }
                catch (const std::exception &e)
                {
                    LOG_WARNING("[ingest-corrective] fit failed for '{}': {}", name, e.what());
                }
            }
        });

        int nLayerOk = 0;
        for (int li = 0; li < layerN; ++li)
        {
            if (layerOk[li]) { cache[layer[li]] = std::move(layerParams[li]); ++nLayerOk; }
        }
        LOG_INFO("[ingest-corrective] depth {} complete: {}/{} fitted", depth, nLayerOk, layerN);
    }

    const auto totalEnd = std::chrono::steady_clock::now();
    const double totalMs = std::chrono::duration<double, std::milli>(totalEnd - totalStart).count();

    // Merge into the output map with DefaultParameters fallback for anything not fitted.
    std::map<std::string, Eigen::VectorXf> output;
    int nFitted = 0;
    int nFallback = 0;
    for (const auto &name : exprNames)
    {
        const auto it = cache.find(name);
        if (it != cache.end())
        {
            output.emplace(name, it->second);
            ++nFitted;
        }
        else
        {
            const auto &m = modelData->GetModel(name);
            if (m) { output.emplace(name, m->DefaultParameters()); ++nFallback; }
        }
    }
    LOG_INFO("[ingest-corrective] {} of {} expressions were fitted through the joints-only geometric route, "
             "the rest through the multi-mesh one.",
             nJointsOnlyGeometric.load(), (int)exprNames.size());

    LOG_INFO("IngestExpressionStatesFromDna (corrective): {} fitted, {} fell back to DefaultParameters; totalWall={}ms",
             nFitted, nFallback, totalMs);
    if (nFitted == 0 && !exprNames.empty())
    {
        CARBON_CRITICAL("IngestCorrectiveDbDepthOrdered: 0 of {} expressions fitted — refusing to return a "
                        "cache full of DefaultParameters.", (int)exprNames.size());
    }
    return output;
}

} // anonymous namespace

std::map<std::string, Eigen::VectorXf> RigCalibration::IngestExpressionStatesFromDna(
    const std::shared_ptr<const ModelData> &modelData,
    dnac2::Rig *dnaCalibRig,
    dna::Reader *dnaReader,
    dnac2::RigDefinitionBinaryStreamReader *rdfReader,
    const std::shared_ptr<const RigGeometry<float>> &rigGeometry,
    float regularization,
    const std::vector<std::string> &onlyTheseExpressions)
{
    if (!modelData) { CARBON_CRITICAL("IngestExpressionStatesFromDna: modelData is null"); }
    if (!dnaCalibRig) { CARBON_CRITICAL("IngestExpressionStatesFromDna: dnaCalibRig is null"); }
    if (!dnaReader) { CARBON_CRITICAL("IngestExpressionStatesFromDna: dnaReader is null"); }
    if (!rdfReader) { CARBON_CRITICAL("IngestExpressionStatesFromDna: rdfReader is null"); }
    if (!rigGeometry)
    {
        CARBON_CRITICAL("IngestExpressionStatesFromDna: rigGeometry is null. The fit is in mesh-vertex "
                        "space and needs the rig forward path; there is no delta-space alternative.");
    }
    LOG_INFO("IngestExpressionStatesFromDna: lambda={}", regularization);

    // Phase C — corrective DB takes the depth-ordered corrective ingestion path: a Target's
    // corrective model only encodes the delta on top of its addends, so each Target must be
    // fit as (frozen addends + corrective) through the rig in PSD-depth order. The subset
    // filter (selective re-ingest) is not yet wired for the corrective path — fall through to
    // the standard path in that (rare) case so the behavior is explicit rather than silently
    // wrong.
    if (modelData->IsCorrectiveDatabase() && onlyTheseExpressions.empty())
    {
        LOG_INFO("IngestExpressionStatesFromDna: corrective DB detected — using depth-ordered corrective ingestion");
        return IngestCorrectiveDbDepthOrdered(modelData, dnaCalibRig, dnaReader, rdfReader, rigGeometry, regularization);
    }
    if (modelData->IsCorrectiveDatabase() && !onlyTheseExpressions.empty())
    {
        LOG_WARNING("IngestExpressionStatesFromDna: corrective DB + subset filter (selective re-ingest) is not "
                    "yet supported on the corrective depth-ordered path; falling back to the standard per-expression "
                    "path for the {} requested expressions. (Tracked as a follow-up.)",
                    (int)onlyTheseExpressions.size());
    }

    // Collect candidate expression names (exclude neutral and skinning - they have no per-expression
    // joint/BS data to fit).
    const std::vector<std::string> &allModelNames = modelData->GetModelNames();
    const std::string &neutralName = modelData->GetNeutralName();
    const std::string &skinningName = modelData->GetSkinningName();

    std::vector<std::string> exprNames;
    exprNames.reserve(allModelNames.size());
    for (const auto &name : allModelNames)
    {
        if (name == neutralName) { continue; }
        if (name == skinningName) { continue; }
        exprNames.push_back(name);
    }

    // Subset filter: when @p onlyTheseExpressions is non-empty, restrict the fit to its
    // entries (preserving the order from @c allModelNames). Names in @p onlyTheseExpressions
    // that don't appear in modelData are reported via LOG_WARNING — never silently dropped.
    // Used by the selective post-refinement re-ingest path (see RigState::RefreshExpression-
    // StatesForRefined): only the ~47 refinement-displaced expressions get refit, not all 412.
    if (!onlyTheseExpressions.empty())
    {
        const std::set<std::string> subsetSet(onlyTheseExpressions.begin(), onlyTheseExpressions.end());
        std::vector<std::string> filtered;
        filtered.reserve(subsetSet.size());
        for (const auto &name : exprNames)
        {
            if (subsetSet.count(name) > 0) { filtered.push_back(name); }
        }
        // Surface any requested-but-unknown names so the caller knows the subset didn't fully apply.
        std::vector<std::string> unmatched;
        const std::set<std::string> exprSet(exprNames.begin(), exprNames.end());
        for (const auto &name : onlyTheseExpressions)
        {
            if (exprSet.count(name) == 0) { unmatched.push_back(name); }
        }
        if (!unmatched.empty())
        {
            std::string msg = "IngestExpressionStatesFromDna: " + std::to_string((int)unmatched.size())
                              + " requested expression(s) not in modelData; skipping:";
            for (const auto &n : unmatched) { msg += " " + n; }
            LOG_WARNING("{}", msg);
        }
        LOG_INFO("IngestExpressionStatesFromDna: subset filter active — fitting {}/{} expressions",
                 (int)filtered.size(), (int)onlyTheseExpressions.size());
        exprNames = std::move(filtered);
    }

    // Resolve each expression name to (rdfIndex, phase) up-front (single-threaded; cheap).
    const auto nameToRdfMap = RigCalibration::ExpressionNameToRdfIndexMap(exprNames, rdfReader);

    // Cache mesh metadata once: blendshape mesh indices (in the same order
    // RigCalibrationTools::DecodeExpressionData uses for the forward direction) and per-mesh
    // vertex counts.
    const std::vector<int> blendshapeMeshIndices = GetMeshWithBlendshapeIndices(dnaReader);
    std::vector<int> perMeshVtxCount;
    perMeshVtxCount.reserve(blendshapeMeshIndices.size());
    for (int meshId : blendshapeMeshIndices)
    {
        perMeshVtxCount.push_back((int)dnaReader->getVertexPositionCount((uint16_t)meshId));
    }
    int totalBsCols = 0;
    for (int n : perMeshVtxCount) { totalBsCols += n; }

    const int jointCount = (int)dnaReader->getJointCount();
    const int jointCols = 3 * jointCount;

    // Geometric-path preconditions and per-BS-mesh mapping. The multi-mesh RegisterPose
    // overload needs (a) a map<meshName, (startCol, numCols)> telling it where each BS
    // mesh's data lives in the model output, and (b) a map<meshName, targetVertices>
    // we'll fill in per expression. Validate joint-count agreement up-front — without it,
    // gather/scatter indices would silently misalign and produce garbage fits.
    std::vector<std::string>                       targetMeshNames;
    std::vector<int>                               targetMeshIndices;
    std::vector<int>                               targetMeshVtxCount;
    std::map<std::string, std::pair<int, int>>     targetToModelMapping;
    {
        const int rigJointCount = (int)rigGeometry->GetJointRig().NumJoints();
        if (jointCount != rigJointCount)
        {
            CARBON_CRITICAL("IngestExpressionStatesFromDna: dna jointCount ({}) != rig jointCount ({}); "
                            "model output column layout is keyed on dna jointCount but RegisterPose's "
                            "gather indices are keyed on rig jointCount. Refusing to silently produce a "
                            "misaligned fit.", jointCount, rigJointCount);
        }

        // Use rigGeometry's BS mesh list (the same one RegisterPose uses internally) so the
        // column ranges we compute below match the gather indices RegisterPose will build.
        const std::vector<int> rgBsMeshIndices = rigGeometry->GetBlendshapeMeshIndices();

        // Sanity-check ordering of dnaReader-derived blendshapeMeshIndices vs
        // rigGeometry-derived rgBsMeshIndices. If they disagree, the BS column layout
        // built into `target` (using dnaReader order) won't match `targetToModelMapping`
        // (using rigGeometry order). We must refuse rather than fit on misaligned data.
        if ((int)blendshapeMeshIndices.size() != (int)rgBsMeshIndices.size())
        {
            CARBON_CRITICAL("IngestExpressionStatesFromDna: dnaReader reports {} BS meshes but rigGeometry reports {}; "
                            "cannot build a consistent target-to-model mapping.",
                            blendshapeMeshIndices.size(), rgBsMeshIndices.size());
        }
        for (int i = 0; i < (int)blendshapeMeshIndices.size(); ++i)
        {
            if (blendshapeMeshIndices[i] != rgBsMeshIndices[i])
            {
                CARBON_CRITICAL("IngestExpressionStatesFromDna: BS mesh index mismatch at position {}: "
                                "dnaReader={} rigGeometry={} — refusing to silently misalign BS columns.",
                                i, blendshapeMeshIndices[i], rgBsMeshIndices[i]);
            }
        }

        // The meshes the geometric fit compares against. For a model that carries blendshape columns
        // this has to be the blendshape meshes, because that is where those columns live. A joints-only
        // model has no such columns, and on a dna that carries no blendshapes at all the list is empty —
        // which would leave the fit with no geometry to look at and silently hand back the initial
        // parameters. Fall back to the meshes the database declares its identity model covers, the same
        // set the autorig fits the neutral against.
        targetMeshIndices = rgBsMeshIndices;
        if (targetMeshIndices.empty())
        {
            targetMeshIndices = modelData->GetModelMeshIds();
            LOG_INFO("[ingest-geom] the dna carries no blendshape meshes; fitting against the {} mesh(es) the database declares",
                     (int)targetMeshIndices.size());
        }
        if (targetMeshIndices.empty())
        {
            CARBON_CRITICAL("IngestExpressionStatesFromDna: nothing to fit against — the dna carries no blendshape meshes "
                            "and the database declares no mesh ids. Refusing to run a fit with no geometry.");
        }

        targetMeshVtxCount.reserve(targetMeshIndices.size());
        for (int meshIdx : targetMeshIndices)
        {
            targetMeshVtxCount.push_back((int)rigGeometry->GetMesh(meshIdx).NumVertices());
        }

        // Build the column-range mapping the multi-mesh RegisterPose overload expects.
        // Pattern matches RigState.cpp's @c findStartingPosition lambda (line ~852).
        int cursor = jointCols;
        for (int i = 0; i < (int)targetMeshIndices.size(); ++i)
        {
            const std::string name = rigGeometry->GetMeshName(targetMeshIndices[i]);
            const int n = targetMeshVtxCount[i];
            targetMeshNames.push_back(name);
            targetToModelMapping[name] = std::make_pair(cursor, n);
            cursor += n;
        }

        LOG_INFO("[ingest-geom] dna jointCount={} rig jointCount={} BS meshes={} target meshes={} (model dim = jointCols={} + bsCols={})",
                 jointCount, rigJointCount, (int)rgBsMeshIndices.size(), (int)targetMeshIndices.size(), jointCols, totalBsCols);
    }

    // Thread-safe per-index storage; merged into the output map after parallel work completes.
    const int numExprs = (int)exprNames.size();
    std::vector<Eigen::VectorXf> threadSafeParams(numExprs);
    std::vector<char> threadSafeOk(numExprs, false); // not vector<bool> (packed bits): written per index from several threads

    // Per-expression metrics collected during the parallel loop for the end-of-ingestion
    // summary. Indexed by expression position in @c exprNames. Vectors are pre-sized so
    // writes are race-free (one thread writes index i, never overlapping with index j).
    std::vector<float>                                              metricPNorm(numExprs, 0.0f);
    std::vector<float>                                              metricDeltaRTMax(numExprs, -1.0f);
    std::vector<float>                                              metricVertRTMax(numExprs, -1.0f);   // worst across meshes
    std::vector<float>                                              metricVertRTRms(numExprs, -1.0f);
    std::vector<double>                                             metricFitMillis(numExprs, 0.0);
    std::vector<std::map<std::string, std::pair<float, float>>>     metricPerMeshVertRT(numExprs);      // mesh -> (max, rms)

    // Item 6: precompute D=3 IdentityBlendModel views ONCE per expression, outside the
    // parallel loop. The conversion (deep-copy of region data + sparse-matrix rebuild via
    // SetModel) costs ~100ms+ per expression for large models; doing it per thread per
    // expression instead of once amortises ~412 conversions * thread count. Each entry is
    // a separate object, so threads can call its methods concurrently from different
    // GN-solver instances without synchronisation.
    std::vector<std::shared_ptr<IdentityBlendModel<float>>> modelD3Cache;
    {
        modelD3Cache.resize(numExprs);
        TaskThreadPoolUtils::RunTaskRangeAndWait(numExprs, [&](int start, int end) {
            for (int i = start; i < end; ++i)
            {
                const auto &m = modelData->GetModel(exprNames[i]);
                if (m)
                {
                    modelD3Cache[i] = BuildD3ModelViewFromMinus1(*m);
                }
            }
        });
    }

    // dnac2::Rig::getJointsDelta AND getCorrectiveBlendShape{Deltas,VertexIndices} all use
    // mutable internal caches that are not thread-safe (Finding #58 for joints; the BS
    // siblings have the same race pattern, confirmed 2026-06-09 — see §17.6 in
    // design-rig-calibration-corrective.md). Both joint and BS reads share this single
    // mutex; the dnac2::Rig instance is the same object so its cache state is contended
    // across both APIs and we need one lock to fully serialize all reads from it.
    std::mutex dnaRigReadMutex;

    auto fitOneExpression = [&](int start, int end)
    {
        // RigGeometry::EvaluateWithPerMeshBlendshapes mutates an internal @c State cache that's
        // not safe to share across threads. Clone the geometry once per thread (per task range
        // dispatched by the thread pool) — cheaper than per-expression cloning and still safe.
        std::shared_ptr<RigGeometry<float>> localRigGeometry = rigGeometry->Clone();

        for (int i = start; i < end; ++i)
        {
            const std::string &exprName = exprNames[i];
            const auto rdfIt = nameToRdfMap.find(exprName);
            if (rdfIt == nameToRdfMap.end())
            {
                // Expression not present in the RDF (e.g., model exists but DNA doesn't carry it).
                // Skip without populating - downstream callers fall back to DefaultParameters.
                continue;
            }
            const uint16_t exprIdx = (uint16_t)rdfIt->second.first;
            const uint16_t phase = (uint16_t)rdfIt->second.second;

            const auto &model = modelData->GetModel(exprName);
            if (!model)
            {
                LOG_WARNING("IngestExpressionStatesFromDna: no model for expression '{}' - skipping", exprName);
                continue;
            }

            try
            {
                // Determine the target shape required by this expression's model.
                const int modelDim = model->NumVertices();
                const bool isJointsOnly = (modelDim == jointCols);
                if (!isJointsOnly && (modelDim - jointCols) != totalBsCols)
                {
                    LOG_WARNING("IngestExpressionStatesFromDna: model dimension {} does not match assembled target size {} for '{}'. Skipping.",
                                modelDim, jointCols + totalBsCols, exprName);
                    continue;
                }

                // Build the full (3 x modelDim) target matrix the model's Evaluate output matches:
                //   columns [0, jointCols)            -> joint translations / rotations(deg) / scales
                //   columns [jointCols, jointCols+sumBSVerts) -> per-mesh BS deltas, in
                //                                                blendshapeMeshIndices order.
                Eigen::Matrix<float, 3, -1> target(3, modelDim);

                // Read joint deltas thread-safely (flat: 9 floats per joint, rotations in degrees —
                // dnac2::Rig::getJointsDelta uses the same unit convention as setJointsDelta).
                const std::vector<float> jointsFlat = GetJointsDeltaSafe(dnaCalibRig, exprIdx, phase, dnaRigReadMutex);
                const Eigen::Matrix<float, 3, -1> targetJointMat = JointFlatToTargetMatrix(jointsFlat, jointCount);
                target.leftCols(jointCols) = targetJointMat;

                if (!isJointsOnly)
                {
                    const Eigen::Matrix<float, 3, -1> targetBsMat = BlendshapeSparsePerMeshToTargetMatrix(
                        dnaCalibRig, exprIdx, phase, blendshapeMeshIndices, perMeshVtxCount, dnaRigReadMutex);
                    target.rightCols(modelDim - jointCols) = targetBsMat;
                }

                Eigen::VectorXf pFinal;
                float deltaRT_max = 0.0f;   // delta-space residual (target - model.Evaluate(p))
                float vertRT_max  = -1.0f;  // worst-of-all-meshes max-abs vertex residual
                float vertRT_rms  = -1.0f;  // worst-of-all-meshes RMS vertex residual
                std::map<std::string, std::pair<float, float>> perMeshVertRT;  // mesh -> (max, rms)

                const auto fitStart = std::chrono::steady_clock::now();

                // The D=3 view is built from the same model that was just checked for null, so an
                // absent one means the conversion itself failed. Skipping leaves DefaultParameters,
                // which is reported; there is deliberately no delta-space fit to fall back to.
                if (!modelD3Cache[i])
                {
                    LOG_WARNING("IngestExpressionStatesFromDna: no D=3 model view for expression '{}' - skipping",
                                exprName);
                    continue;
                }

                {
                    // Vertex-space iterative Gauss-Newton fit (multi-mesh RegisterPose).
                    // Asks "what p produces a *mesh* closest to the autorig's stored mesh,
                    // across every mesh we fit against?" — same question calibration asks of
                    // artist sculpts. Resolves the refinement-displacement bug because the
                    // autorig's refined mesh is on the PCA model's reachable mesh-subspace
                    // even when the autorig's refined joint configuration is off-manifold
                    // in delta space.

                    // 1. Compute target vertices for every target mesh by running the
                    //    autorig's joint+BS deltas through the rig forward path.
                    const std::vector<Eigen::Matrix<float, 3, -1>> targetMeshesVec =
                        ComputeTargetVerticesAllMeshes(target, localRigGeometry, jointCount,
                                                       targetMeshIndices, targetMeshVtxCount);

                    // 2. Build the maps the multi-mesh RegisterPose overload expects.
                    //    Mask = all-ones (no per-vertex weighting at ingestion).
                    std::map<std::string, Eigen::Matrix<float, 3, -1>> targetVerticesMap;
                    std::map<std::string, Eigen::VectorXf>             masksMap;
                    for (int m = 0; m < (int)targetMeshNames.size(); ++m)
                    {
                        targetVerticesMap[targetMeshNames[m]] = targetMeshesVec[m];
                        masksMap[targetMeshNames[m]] = Eigen::VectorXf::Ones(targetMeshVtxCount[m]);
                    }

                    // 3. Use the D=3 model view we precomputed before the parallel loop.
                    //    Each thread gets a distinct shared_ptr but they all reference
                    //    different model objects (modelD3Cache[i] is unique per i).
                    const auto &modelD3 = modelD3Cache[i];

                    // 4. Initial state: identity transform, mean shape (p = 0).
                    SculptFittingState<float> initState;
                    initState.toTargetTransform = Affine<float, 3, 3>();  // identity
                    initState.pcaParameters = modelD3->DefaultParameters();

                    // 5. Fitting params: numIterations=3 matches the calibration default for
                    //    user sculpts. modelRegularization mirrors the closed-form lambda so
                    //    the two paths produce comparable pNorms on well-modelled expressions.
                    SculptFittingParams<float> sfp;
                    sfp.modelRegularization = regularization;
                    sfp.p2pWeight = 1.0f;
                    sfp.fitRigid = false;
                    sfp.fitBlendshapes = !isJointsOnly;
                    sfp.numIterations = 3;

                    // A joints-only model has no blendshape columns to gather, so the multi-mesh
                    // overload would read past the end of its Evaluate output. RegisterPoseJointsOnly
                    // asks the same mesh-space question using the joints alone, and unlike the
                    // multi-mesh overload it does not drop targets that carry no blendshapes.
                    SculptFittingState<float> result = isJointsOnly
                        ? SculptFittingOptimization<float>::RegisterPoseJointsOnly(
                            targetVerticesMap, targetToModelMapping,
                            initState, localRigGeometry, modelD3, sfp)
                        : SculptFittingOptimization<float>::RegisterPose(
                            targetVerticesMap, masksMap, targetToModelMapping,
                            initState, localRigGeometry, modelD3, sfp);
                    pFinal = result.pcaParameters;

                    // 6. Per-mesh vertex residuals for the [ingest-fit] log line and the
                    //    end-of-ingestion summary. Re-run the rig forward with the fitted p
                    //    so we can compare against the autorig target meshes computed in step 1.
                    const Eigen::Matrix<float, 3, -1> predDeltas = modelD3->Evaluate(pFinal);
                    const std::vector<Eigen::Matrix<float, 3, -1>> predMeshesVec =
                        ComputeTargetVerticesAllMeshes(predDeltas, localRigGeometry, jointCount,
                                                       targetMeshIndices, targetMeshVtxCount);

                    for (int m = 0; m < (int)targetMeshNames.size(); ++m)
                    {
                        const Eigen::Matrix<float, 3, -1> diff = targetMeshesVec[m] - predMeshesVec[m];
                        const float mMax = diff.cwiseAbs().maxCoeff();
                        const float mRms = std::sqrt(diff.squaredNorm() / static_cast<float>(diff.size()));
                        perMeshVertRT[targetMeshNames[m]] = std::make_pair(mMax, mRms);
                        if (mMax > vertRT_max) { vertRT_max = mMax; }
                        if (mRms > vertRT_rms) { vertRT_rms = mRms; }
                    }
                }

                const auto fitEnd = std::chrono::steady_clock::now();
                const double fitMillis = std::chrono::duration<double, std::milli>(fitEnd - fitStart).count();

                threadSafeParams[i] = pFinal;
                threadSafeOk[i] = true;

                // Delta-space residual, useful for spotting off-manifold expressions. The fit
                // leaves it free, so it tracks how far the geometric solution diverged from the
                // autorig's stored joint+BS deltas.
                {
                    const Eigen::Matrix<float, -1, -1> reconstructed = model->Evaluate(pFinal);
                    const Eigen::Matrix<float, -1, -1> diffRaw = target - reconstructed;
                    deltaRT_max = diffRaw.cwiseAbs().maxCoeff();
                }

                // Save metrics for the end-of-ingestion summary. Each thread writes its own
                // index i; no synchronisation needed.
                metricPNorm[i]        = pFinal.norm();
                metricDeltaRTMax[i]   = deltaRT_max;
                metricVertRTMax[i]    = vertRT_max;
                metricVertRTRms[i]    = vertRT_rms;
                metricFitMillis[i]    = fitMillis;
                metricPerMeshVertRT[i] = perMeshVertRT;

                // ============================================================
                // [ingest-fit] DIAGNOSTIC (temporary; can be stripped once we
                // are confident in the geometric-fit ingestion). One CSV-style
                // INFO line per expression.
                //
                // Terminology:
                //   - pNorm     = L2 norm of recovered PCA params ||p||_2.
                //                 Small ≈ population-mean shape; large ≈ heavily
                //                 actor-specific. Bounded by `regularization`.
                //   - deltaRT   = max |target_deltas − model.Evaluate(p)|. Measures
                //                 fidelity in the joint+BS-delta space the model
                //                 was trained on. It can be large for refinement-
                //                 displaced expressions and still produce a correct
                //                 *mesh*, which is the point of fitting in mesh space.
                //   - vertRT    = worst-of-all-meshes max|target_verts − rigForward(p)|.
                //                 The geometric residual we actually care about for
                //                 downstream mesh quality.
                //   - perMesh   = vertRT broken down per target mesh.
                //   - fit_ms    = wall-clock time spent inside the GN iterations.
                // ============================================================
                {
                    std::string perMeshStr;
                    for (const auto &[meshName, rt] : perMeshVertRT)
                    {
                        perMeshStr += fmt::format(" {}=[max={} rms={}]", meshName, rt.first, rt.second);
                    }
                    LOG_INFO("[ingest-fit] expr={} numParams={} pNorm={} | deltaRT_max={} | vertRT max={} rms={} |{} | fit_ms={} | route={}",
                             exprName, (int)pFinal.size(), pFinal.norm(),
                             deltaRT_max, vertRT_max, vertRT_rms, perMeshStr, fitMillis,
                             isJointsOnly ? "joints-only" : "multi-mesh");
                }
            }
            catch (const std::exception &e)
            {
                LOG_WARNING("IngestExpressionStatesFromDna: ingestion failed for '{}': {} - falling back to DefaultParameters",
                            exprName, e.what());
                // Leave threadSafeOk[i] = false; we'll fall back to DefaultParameters on merge.
            }
        }
    };

    const auto totalIngestStart = std::chrono::steady_clock::now();
    TaskThreadPoolUtils::RunTaskRangeAndWait(numExprs, fitOneExpression);
    const auto totalIngestEnd = std::chrono::steady_clock::now();
    const double totalIngestMillis =
        std::chrono::duration<double, std::milli>(totalIngestEnd - totalIngestStart).count();

    // Merge thread-safe per-index results into the output map.
    std::map<std::string, Eigen::VectorXf> output;
    int nFitted = 0;
    int nFallback = 0;
    for (int i = 0; i < numExprs; ++i)
    {
        if (threadSafeOk[i])
        {
            output.emplace(exprNames[i], std::move(threadSafeParams[i]));
            ++nFitted;
        }
        else
        {
            const auto &model = modelData->GetModel(exprNames[i]);
            if (model)
            {
                output.emplace(exprNames[i], model->DefaultParameters());
                ++nFallback;
            }
        }
    }

    LOG_INFO("IngestExpressionStatesFromDna: {} expressions fitted, {} fell back to DefaultParameters",
             nFitted, nFallback);

    // CARBON_CRITICAL on the catastrophic case: every single expression's fit threw and
    // we'd otherwise silently hand calibration a cache full of DefaultParameters (= zero
    // PCA params = population-mean shapes). Calibration cannot do anything useful with
    // that — its constraint sets would all be zero. Refuse loudly so the operator sees
    // the failure instead of getting a silently-broken DNA.
    if (nFitted == 0 && numExprs > 0)
    {
        CARBON_CRITICAL("IngestExpressionStatesFromDna: 0 of {} expressions fitted successfully — "
                        "every per-expression call threw. Refusing to return a cache full of "
                        "DefaultParameters. Check the per-expression LOG_WARNING lines above.",
                        numExprs);
    }

    // End-of-ingestion summary: distribution stats over the per-expression metrics so the
    // operator can see "how well did the fit do overall" without re-parsing the per-expression log.
    if (nFitted > 0)
    {
        // Helper: collect only the entries where the fit succeeded.
        std::vector<float>  pNormVec;
        std::vector<float>  deltaRtVec;
        std::vector<float>  vertRtMaxVec;
        std::vector<float>  vertRtRmsVec;
        std::vector<double> fitMsVec;
        pNormVec.reserve(nFitted);
        deltaRtVec.reserve(nFitted);
        vertRtMaxVec.reserve(nFitted);
        vertRtRmsVec.reserve(nFitted);
        fitMsVec.reserve(nFitted);
        for (int i = 0; i < numExprs; ++i)
        {
            if (!threadSafeOk[i]) { continue; }
            pNormVec.push_back(metricPNorm[i]);
            deltaRtVec.push_back(metricDeltaRTMax[i]);
            vertRtMaxVec.push_back(metricVertRTMax[i]);
            vertRtRmsVec.push_back(metricVertRTRms[i]);
            fitMsVec.push_back(metricFitMillis[i]);
        }

        // Percentile helper: returns the @p p-th percentile (0..100) of a vector. Sorts a
        // copy so the caller's vector is preserved. Template-deduced numeric type.
        auto pct = [](auto v, double p) {
            using ValT = typename decltype(v)::value_type;
            if (v.empty()) { return ValT(0); }
            std::sort(v.begin(), v.end());
            const double idx = (p / 100.0) * (v.size() - 1);
            const int    lo  = (int)std::floor(idx);
            const int    hi  = (int)std::ceil(idx);
            const double frac = idx - lo;
            return (ValT)(v[lo] * (1.0 - frac) + v[hi] * frac);
        };

        // Format strings in this codebase's fmt::format (TITAN_NAMESPACE::fmt::format) fall
        // back to a BasicFormat impl that only understands @c {} as a placeholder — the
        // specifier syntax @c {:.3f} is treated as literal text and the argument count
        // explodes. So we stick to plain @c {} placeholders. Full-precision floats are
        // acceptable here (this is a debug summary, not user-facing output).
        LOG_INFO("[ingest-summary] N={} totalWall_ms={} avgPerExpr_ms={} "
                 "| pNorm       p50={} p90={} p99={} max={} "
                 "| deltaRT_max p50={} p90={} p99={} max={} "
                 "| vertRT_max  p50={} p90={} p99={} max={} "
                 "| vertRT_rms  p50={} p90={} p99={} max={} "
                 "| fit_ms      p50={} p90={} p99={} max={}",
                 nFitted,
                 totalIngestMillis,
                 totalIngestMillis / std::max(1, nFitted),
                 pct(pNormVec,     50.0), pct(pNormVec,     90.0), pct(pNormVec,     99.0), pct(pNormVec,     100.0),
                 pct(deltaRtVec,   50.0), pct(deltaRtVec,   90.0), pct(deltaRtVec,   99.0), pct(deltaRtVec,   100.0),
                 pct(vertRtMaxVec, 50.0), pct(vertRtMaxVec, 90.0), pct(vertRtMaxVec, 99.0), pct(vertRtMaxVec, 100.0),
                 pct(vertRtRmsVec, 50.0), pct(vertRtRmsVec, 90.0), pct(vertRtRmsVec, 99.0), pct(vertRtRmsVec, 100.0),
                 pct(fitMsVec,     50.0), pct(fitMsVec,     90.0), pct(fitMsVec,     99.0), pct(fitMsVec,     100.0));

        // Worst-N list: which expressions have the largest vertex residual? These are the
        // candidates for "persistent off-manifold even after geometric fit" — visual review
        // targets if anything in the output DNA still looks broken.
        std::vector<std::pair<float, int>> worst;
        worst.reserve(nFitted);
        for (int i = 0; i < numExprs; ++i)
        {
            if (threadSafeOk[i]) { worst.emplace_back(metricVertRTMax[i], i); }
        }
        const int worstN = (int)std::min<size_t>(10, worst.size());
        std::partial_sort(worst.begin(),
                          worst.begin() + worstN,
                          worst.end(),
                          [](auto &a, auto &b) { return a.first > b.first; });
        std::string worstLine;
        for (int k = 0; k < worstN; ++k)
        {
            // Plain {} placeholders only — same BasicFormat caveat as above.
            worstLine += fmt::format("\n    {}. {}  vertRT_max={}  pNorm={}  deltaRT_max={}",
                                     k + 1,
                                     exprNames[worst[k].second],
                                     worst[k].first,
                                     metricPNorm[worst[k].second],
                                     metricDeltaRTMax[worst[k].second]);
        }
        LOG_INFO("[ingest-summary] Top-{} worst vertRT_max:{}", worstN, worstLine);
    }

    return output;
}

void RigCalibration::CalculateJointsDeltasAndCBSWithSculptDeltas(JointsAndCBSCalculationInputs &inputs, JointsAndCBSCalculationOutputs &outputs)
{
    // create aliases
    const auto &expressionName = inputs.expressionName;
    const auto &jointDeltas = inputs.jointDeltas;
    const auto &sculptDeltas = inputs.sculptDeltas;
    const auto &parents = inputs.parents;
    const auto &parentsDeltasMultipliers = inputs.parentsDeltasMultipliers;
    const auto &expressionMaskParentsPairs = inputs.expressionMaskParentsPairs;
    const auto *allTargetFittingMasks = inputs.allTargetFittingMasks;
    auto expressionRefinementSettings = std::make_shared<ExpressionRefinementSettings>(
        *inputs.expressionRefinementSettings.get()); // make a copy for local manipulation
    const auto *refineFittedExpressions = inputs.refineFittedExpressions;
    const auto &refinementTemplate = inputs.refinementTemplate;
    const auto &rigGeometry = inputs.rigGeometry;
    const auto &dnaCalibRig = inputs.dnaCalibRig;
    const auto &jointScaleMultipler = inputs.jointScaleMultipler;
    const auto &blendshapeScaleMultiplier = inputs.blendshapeScaleMultiplier;
    const bool useParentSculptDeltas = inputs.useParentSculptDeltas;
    static const ClosureOverrides noClosureOverrides;
    const ClosureOverrides &closureOverrides = inputs.closureOverrides ? *inputs.closureOverrides : noClosureOverrides;
    const bool fixRotationForJointsFitting = inputs.fixRotationForJointsFitting;
    auto rdfReader = inputs.rdfReader;

    outputs.jointDeltas = ApplyScaleToJoints(outputs.jointDeltas, rigGeometry->GetJointRig().NumJoints(), jointScaleMultipler);
    for (auto& [name, bs] : outputs.blendshapeDeltas)
    {
        auto meshId = rigGeometry->GetMeshIndex(name);
        if (blendshapeScaleMultiplier.find(meshId) == blendshapeScaleMultiplier.end())
        {
            CARBON_CRITICAL("Missing scale multiplier for mesh index {}", meshId);
        }
        const auto &scaleMultiplier = blendshapeScaleMultiplier.at(meshId);
        bs = (bs.array().rowwise() * scaleMultiplier.transpose().array()).matrix();
    }

    // take fixed joints for later refinement
    std::pair<std::vector<std::string>, Eigen::VectorXf> fixedJointsAndSourceDeltas;

    // Expressions that are marked for refinement and the ones that have sculpt deltas will be refined
    bool hasDeltas = false;
    hasDeltas = sculptDeltas.find(expressionName) != sculptDeltas.end();

    bool parentHasDeltas = false;

    const auto& parentsIt = parents.find(expressionName);
    if (parentsIt != parents.end())
    {
        const auto &expressionParents = parentsIt->second;
        for (const auto &parentName : expressionParents)
        {
            const auto& sculptIt = sculptDeltas.find(parentName);
            if (sculptIt != sculptDeltas.end())
            {
                parentHasDeltas = true;
                break;
            }
        }
    }

    if (expressionRefinementSettings->IsForRefinement() || hasDeltas || (parentHasDeltas && useParentSculptDeltas))
    {
        // determine which joints need to be fixed and the deltas for them
        fixedJointsAndSourceDeltas = RigCalibration::DetermineFixedJoints(expressionName, jointDeltas, rdfReader, rigGeometry, dnaCalibRig, 9);

        std::map<std::string, Eigen::Matrix<float, 3, -1>> sculptDeltasToBeUsed;
        bool applyRefinement = true; // if the refinement was manually turned off do not do anything except sculpt deltas
        if (parentHasDeltas && useParentSculptDeltas)
        {
            const auto &expressionParents = parentsIt->second;

            for (const auto &parentName : expressionParents)
            {
                float sculptDeltaMultiplierPerParent = parentsDeltasMultipliers.at(expressionName).at(parentName);

                const auto& sculptIt = sculptDeltas.find(parentName);
                if (sculptIt != sculptDeltas.end())
                {
                    const auto& sculptDeltasForParent = sculptIt->second;
                    if (sculptDeltasToBeUsed.empty())
                    {
                        for (auto sIt = sculptDeltasForParent.begin(); sIt != sculptDeltasForParent.end(); ++sIt)
                        {
                            const auto &meshName = sIt->first;
                            auto &meshSculptDelta = sIt->second;

                            sculptDeltasToBeUsed[meshName] = Eigen::Matrix3Xf::Zero(3, meshSculptDelta.cols());
                        }
                    }

                    for (auto sIt = sculptDeltasToBeUsed.begin(); sIt != sculptDeltasToBeUsed.end(); ++sIt)
                    {
                        const auto &meshName = sIt->first;
                        auto &meshSculptDelta = sIt->second;

                        const auto& sculptMeshIt = sculptDeltasForParent.find(meshName);
                        if (sculptMeshIt != sculptDeltasForParent.end())
                        {
                            const auto &deltas = sculptMeshIt->second;

                            // §21.2 fail-loud: every donated sculpt delta MUST resolve to a mask. The
                            // previous sentinel was `(-1.0f) * VectorXf::Zero(1)` == [-0.0], and
                            // `-0.0f >= 0` is true under IEEE-754, so the "no mask" branch was
                            // unreachable: a missing mask entered the masked path holding a 1-element
                            // vector and then indexed mask(c) across every vertex column — an
                            // out-of-bounds read once Eigen assertions are compiled out. Rather than
                            // restore the unmasked fallback (which would apply a full-strength delta
                            // over the whole face), an unresolvable mask is now a hard error: the
                            // inputs are underspecified and the result would not be reproducible.
                            const Eigen::VectorXf *maskPtr = nullptr;
                            std::string maskParentName;

                            if (allTargetFittingMasks != nullptr)
                            {
                                const auto &expressionMaskParentsPairsIt = expressionMaskParentsPairs.find(expressionName);
                                if (expressionMaskParentsPairsIt != expressionMaskParentsPairs.end())
                                {
                                    const auto &expressionMaskParentsPairValues = expressionMaskParentsPairsIt->second;
                                    for (const auto &maskParentPair : expressionMaskParentsPairValues)
                                    {
                                        if (maskParentPair.second == parentName)
                                        {
                                            maskParentName = maskParentPair.first;
                                            const auto targetFittingMaskIt = allTargetFittingMasks->find(maskParentName);
                                            if (targetFittingMaskIt != allTargetFittingMasks->end())
                                            {
                                                maskPtr = &targetFittingMaskIt->second;
                                                break;
                                            }

                                        }
                                    }
                                }

                            }

                            if (maskPtr == nullptr)
                            {
                                CARBON_CRITICAL("RIG CALIBRATION: no fitting mask for sculpt-delta transfer into '{}' from donor '{}' "
                                                "(mask parent '{}', mesh '{}'). Every sculpt-delta donor must resolve to a mask in "
                                                "allTargetFittingMasks; masksSupplied={}. See design §21.2.",
                                                expressionName,
                                                parentName,
                                                maskParentName.empty() ? std::string("<no {maskParent,deltaParent} pair matched>") : maskParentName,
                                                meshName,
                                                (allTargetFittingMasks != nullptr));
                            }

                            const Eigen::VectorXf &mask = *maskPtr;
                            if ((int)mask.size() != (int)deltas.cols())
                            {
                                CARBON_CRITICAL("RIG CALIBRATION: fitting mask '{}' has {} weights but the sculpt delta for '{}' on mesh '{}' "
                                                "has {} vertices — mask and mesh must agree. See design §21.2.",
                                                maskParentName, (int)mask.size(), expressionName, meshName, (int)deltas.cols());
                            }

                            for (int c = 0; c < (int)deltas.cols(); ++c)
                            {
                                meshSculptDelta.col(c) += sculptDeltaMultiplierPerParent * mask(c) * deltas.col(c);
                            }
                        }
                    }
                }

            }

            // §17.13.15 unified self-gate. A propagated recipient (downstream OR upstream) is refined by
            // its OWN config and is NOT gated by any sculpt-parent's refine_specific — the old
            // `applyRefinement &= refineFittedExpressions[parentName]` let a parent that opted out
            // suppress a child that intrinsically needs refinement (corner pull inheriting
            // McornerPull_Jopen_tgt's refine_specific=false left its mouth open in 02k).
            //
            // But if THIS expression is itself a fitted expression, its own refine_specific still
            // decides. That matters because GetPredefinedUpstreamDownstreamParents gives every fitted
            // expression a self-parent, so a fitted expression carrying its own exact sculpt delta
            // reaches this branch; refining it would break the exact fit (mouth_cornerPull_tgt drifted
            // ~2.3 mm in the DOWN_UP/ALL modes while plain DOWN, which has no self-parent and takes the
            // else branch, stayed exact). Non-config recipients remain no-ops below
            // (their closure and collision lists are cleared when applyRefinement is false).
            if (refineFittedExpressions != nullptr)
            {
                const auto &refineSelfIt = refineFittedExpressions->find(expressionName);
                if (refineSelfIt != refineFittedExpressions->end())
                {
                    applyRefinement = refineSelfIt->second;
                }
            }
        }
        else
        {
            if (hasDeltas == true)
            {
                const auto& sculptIt = sculptDeltas.find(expressionName);
                if (sculptIt != sculptDeltas.end())
                {
                    sculptDeltasToBeUsed = sculptIt->second;
                    for (auto sIt = sculptDeltasToBeUsed.begin(); sIt != sculptDeltasToBeUsed.end(); ++sIt)
                    {
                        auto &meshSculptDelta = sIt->second;

                        Eigen::Matrix3Xf startingDeltas = meshSculptDelta;

                        // B33: the null test must PRECEDE the lookup it guards. The previous order
                        // called allTargetFittingMasks->find() and only then asked whether the pointer
                        // was null, so the guard - clearly written on purpose - could never do its job.
                        // No behaviour changes while every caller supplies the map, which they all do
                        // today; this only makes the intended protection actually protect.
                        const Eigen::VectorXf *maskPtr = nullptr;
                        if (allTargetFittingMasks != nullptr)
                        {
                            const auto maskIt = allTargetFittingMasks->find(expressionName);
                            if (maskIt != allTargetFittingMasks->end()) { maskPtr = &maskIt->second; }
                        }

                        // B32: the sentinel here was `(-1.0f) * Eigen::VectorXf::Zero(1)`, which is
                        // [-0.0], and `-0.0f >= 0` is TRUE under IEEE-754 - so `if (mask[0] >= 0)` was
                        // always taken, the no-mask path was unreachable, and a missing mask entered the
                        // masked loop holding a ONE-ELEMENT vector before evaluating mask[c] for every
                        // vertex column. That is an out-of-bounds read once Eigen's assertions are
                        // compiled out. It is the same defect 0ff1b6e3c fixed for the parent-transfer
                        // branch twenty lines above (design §21.2); the author fixed one instance and
                        // left its twin.
                        //
                        // The two branches resolve a missing mask DIFFERENTLY, on purpose. A donated
                        // delta with no mask would smear another expression's sculpt across the whole
                        // face, so §21.2 stops. An expression's OWN sculpt with no mask means "apply the
                        // sculpt as authored", which is well defined and is exactly what this branch was
                        // written to do before the sentinel made that path unreachable - so it stays
                        // unmasked. A mask that EXISTS but does not match the mesh is not well defined,
                        // and is fatal as in §21.2.
                        if (maskPtr != nullptr)
                        {
                            const Eigen::VectorXf &mask = *maskPtr;
                            if ((int)mask.size() != (int)startingDeltas.cols())
                            {
                                CARBON_CRITICAL("RIG CALIBRATION: fitting mask for '{}' has {} weights but its own "
                                                "sculpt delta on mesh '{}' has {} vertices - mask and mesh must "
                                                "agree. See design §21.2.",
                                                expressionName,
                                                (int)mask.size(),
                                                sIt->first,
                                                (int)startingDeltas.cols());
                            }

                            for (int c = 0; c < (int)startingDeltas.cols(); ++c)
                            {
                                meshSculptDelta.col(c) = startingDeltas.col(c) * mask[c];
                            }
                        }
                    }
                }
            }

            if (refineFittedExpressions != nullptr)
            {
                const auto& refineFittedIt = refineFittedExpressions->find(expressionName);
                if (refineFittedIt != refineFittedExpressions->end())
                {
                    applyRefinement = refineFittedIt->second;
                }
            }

            // §17.13.15 unified self-gate: the parent gate that used to live here
            // (`applyRefinement &= refineFittedExpressions[parentName]`) is removed, so this branch now
            // follows the same rule as the parent-delta branch above — only the expression's OWN
            // refine_specific (set just above) may gate its refinement. The parent gate suppressed an
            // in-scope refinement-config expression whenever its fitted parent opted out: Mpurse_Jopen
            // (a lip-closure member downstream of jaw_open, refine_specific=false) kept the autorig
            // OPEN mouth in non-exact DOWN/DOWN_UP, while it was correctly closed in ALL and in the
            // exact modes.
        }

        // mask is already used to multiply the deltas, thus not needed later
        Eigen::VectorXf *sculptDeltaMask = nullptr;
        /*if (allTargetFittingMasks != nullptr)
        {
            sculptDeltaMask = &(*allTargetFittingMasks)[expressionName];
        }*/

        // change refinement setting with respect to user input
        if (!applyRefinement)
        {
            expressionRefinementSettings->closures.clear();
            expressionRefinementSettings->collisions.clear();
            expressionRefinementSettings->applyTemplateConstraints = false;
            expressionRefinementSettings->SyncDeprecatedFlags();
        }

        ExpressionRefinement::Refine(rigGeometry,
                                     fixedJointsAndSourceDeltas,
                                     expressionRefinementSettings,
                                     refinementTemplate,
                                     outputs.jointDeltas,
                                     outputs.blendshapeDeltas,
                                     sculptDeltasToBeUsed,
                                     closureOverrides,
                                     sculptDeltaMask,
                                     fixRotationForJointsFitting);
    }


    auto [meshIndices, diffBlendshapes] = BlendshapeDeltasToDiffDataMat(outputs.blendshapeDeltas, rigGeometry);
    
    // Meshes returned in outputs.meshes: the requested ones, else the rig-type defaults.
    std::vector<int> outputMeshIndices;
    if (inputs.meshNames)
    {
        for (const auto &meshName : *inputs.meshNames)
        {
            const int meshIndex = rigGeometry->GetMeshIndex(meshName);
            if (meshIndex == -1)
            {
                CARBON_CRITICAL("Joint and CBS calibration: the rig has no mesh \"{}\".", meshName);
            }
            outputMeshIndices.push_back(meshIndex);
        }
    }
    // metahuman: 3 = left eye, 4 = right eye, 0 = head, 1 = teeth (those the rig has)
    else if (rigGeometry->GetMeshIndex("head_lod0_mesh") != -1)
    {
        for (const int meshIndex : { 3, 4, 0, 1 })
        {
            if (meshIndex < rigGeometry->NumMeshes())
            {
                outputMeshIndices.push_back(meshIndex);
            }
        }
    }
    // fortnite: the first min(3, NumMeshes) meshes (FN v1 head, teeth, eyes; FN v2 head, eyes_teeth)
    else if (rigGeometry->GetMeshIndex("head_mesh") != -1)
    {
        for (int meshIndex = 0; meshIndex < std::min(3, rigGeometry->NumMeshes()); ++meshIndex)
        {
            outputMeshIndices.push_back(meshIndex);
        }
    }
    else
    {
        CARBON_CRITICAL("Head mesh index not found");
    }

    RigGeometry<float>::State localRigState;
    if (meshIndices.empty())
    {
        localRigState = rigGeometry->EvaluateWithPerMeshBlendshapes(DiffDataAffine<float, 3, 3> {},
                                                                    DiffData<float>(outputs.jointDeltas),
                                                                    {},
                                                                    outputMeshIndices);
    }
    else
    {
        localRigState = rigGeometry->EvaluateWithPerMeshBlendshapes(DiffDataAffine<float, 3, 3> {},
                                                                    DiffData<float>(outputs.jointDeltas),
                                                                    diffBlendshapes,
                                                                    meshIndices);
    }

    outputs.jointDeltasForDnaCalib = ConvertJointDeltasToRigCalib2Input(outputs.jointDeltas,
                                                                        rigGeometry->GetJointRig().NumJoints());

    for (int i = 0; i < (int)meshIndices.size(); ++i)
    {
        std::vector<tdm::fvec3> deltas;
        std::vector<uint32_t> indices;
        Eigen::Matrix3Xf blendshape = diffBlendshapes[i].Matrix();
        for (int c = 0; (int)c < blendshape.cols(); ++c)
        {
            Eigen::Vector3f bsCol = blendshape.col(c);
            if (bsCol.norm() > 0.f)
            {
                indices.push_back(uint32_t(c));
                deltas.push_back(tdm::fvec3(bsCol[0], bsCol[1], bsCol[2]));
            }
        }

        outputs.CBSForDnaCalib.push_back(CBSTuple { (uint16_t)meshIndices[i], indices, deltas });
    }

    // check if we need to put all the expressions in the output, or only the fitted ones
    const auto rigStateMeshIds = localRigState.MeshIndices();
    std::map<std::string, Eigen::Matrix3Xf> currentMeshes;
    int rigStateId = 0;
    for (auto meshId : rigStateMeshIds)
    {
        if (std::find(outputMeshIndices.begin(), outputMeshIndices.end(), meshId) != outputMeshIndices.end())
        {
            currentMeshes[rigGeometry->GetMeshName(meshId)] = localRigState.Vertices()[rigStateId].Matrix();
        }

        rigStateId++;
    }
    // With blendshape deltas, only the meshes that have them were evaluated. A requested mesh without any is
    // still returned, deformed by the joints alone (the rig-type defaults keep returning only the evaluated ones).
    if (inputs.meshNames)
    {
        std::vector<int> jointsOnlyMeshIndices;
        for (const int meshIndex : outputMeshIndices)
        {
            if (currentMeshes.find(rigGeometry->GetMeshName(meshIndex)) == currentMeshes.end())
            {
                jointsOnlyMeshIndices.push_back(meshIndex);
            }
        }
        if (!jointsOnlyMeshIndices.empty())
        {
            const auto jointsOnlyState = rigGeometry->EvaluateWithPerMeshBlendshapes(DiffDataAffine<float, 3, 3> {},
                                                                                     DiffData<float>(outputs.jointDeltas),
                                                                                     {},
                                                                                     jointsOnlyMeshIndices);
            for (int i = 0; i < (int)jointsOnlyState.MeshIndices().size(); ++i)
            {
                currentMeshes[rigGeometry->GetMeshName(jointsOnlyState.MeshIndices()[i])] = jointsOnlyState.Vertices()[i].Matrix();
            }
        }
    }
    outputs.meshes = currentMeshes;
};

std::pair<std::vector<std::string>, Eigen::VectorXf> RigCalibration::DetermineFixedJoints(
    const std::string &inputExpressionName,
    const std::map<std::string, Eigen::VectorXf> &allExpressionsJointDeltas,
    dnac2::RigDefinitionBinaryStreamReader *rdfReader,
    const std::shared_ptr<RigGeometry<float>> &rigGeometry,
    const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
    const int dof)
{

    // map the name to expression index
    auto dnaCalibMapping = RigCalibration::ExpressionNameToRdfIndexMap({ inputExpressionName }, rdfReader);

    const uint16_t currentExpressionIndex = (uint16_t)dnaCalibMapping.at(inputExpressionName).first;
    // const uint16_t currentExpressionPhase = (uint16_t)dnaCalibMapping.at(expressionName).second;

    // if we get an expression that is going to be split, we should get the affected joints from the expressions to which it is going to be split
    std::map<uint16_t, std::vector<uint16_t>> mappingOfSurceToSplitExpressions;

    for (uint16_t expressionIndex = 0; expressionIndex < rdfReader->getExpressionCount(); ++expressionIndex)
    {
        const auto &functionIndex = rdfReader->getExpressionFunctionIndex(expressionIndex);

        if (rdfReader->getExpressionFunctionType(expressionIndex) == rdf::ExpressionFunctionType::Split)
        {
            const auto &sourceExpression = rdfReader->getSplitExpressionFunctionSourceExpressionIndex(functionIndex);

            if (mappingOfSurceToSplitExpressions.find(sourceExpression) == mappingOfSurceToSplitExpressions.end())
            {
                mappingOfSurceToSplitExpressions[sourceExpression] = { expressionIndex };
            }
            else
            {
                mappingOfSurceToSplitExpressions[sourceExpression].push_back(expressionIndex);
            }
        }
    }

    // lambda used to get the expression that is going to be used as parent for the joint
    auto findRelevantParent = [&](const uint16_t poseIndex, const uint16_t inputJointIndex)
    {
        // Pose can be main or corrective
        // if the expression is not main, it is corrective
        if (rdfReader->getExpressionType((uint16_t)poseIndex) != rdf::ExpressionType::Main)
        {
            if (rdfReader->getExpressionType((uint16_t)poseIndex) != rdf::ExpressionType::Corrective)
            {
                CARBON_CRITICAL("Expression {} is not corrective", rdfReader->getExpressionName(poseIndex).c_str());
            }

            // we will get the expression function, then get the expressions that are in the function to get the target one (which we will return
            // as parent)
            uint16_t expressionFunctionIndex = rdfReader->getExpressionFunctionIndex(poseIndex);

            // minuend is the target pose
            const auto &targetPoseIndex = rdfReader->getSubtractExpressionFunctionMinuendExpressionIndex(expressionFunctionIndex);

            if (rdfReader->getExpressionType((uint16_t)targetPoseIndex) != rdf::ExpressionType::Target)
            {
                CARBON_CRITICAL("Pose {} is the munuend for {} and it is not target expression",
                                rdfReader->getExpressionName(targetPoseIndex).c_str(),
                                rdfReader->getExpressionName(poseIndex).c_str());
            }

            std::set<uint16_t> jointsAffected;
            if (rdfReader->getExpressionExportedToRig(poseIndex) == true)
            {
                const auto &jointsAffectedByExpression = rdfReader->getJointIndicesAffectedByExpression(poseIndex);

                jointsAffected.insert(jointsAffectedByExpression.begin(), jointsAffectedByExpression.end());
            }
            else
            {
                // if the expression is not assembled to rig, we take the affected joints for its splited versions
                const auto &splitExpressions = mappingOfSurceToSplitExpressions[poseIndex];

                for (const auto &splitExpression : splitExpressions)
                {
                    const auto &jointsAffectedBySplitExpression = rdfReader->getJointIndicesAffectedByExpression(splitExpression);

                    jointsAffected.insert(jointsAffectedBySplitExpression.begin(), jointsAffectedBySplitExpression.end());
                }
            }

            for (const auto &index : jointsAffected)
            {
                if (index == inputJointIndex)
                {
                    // return target pose for the corrective as the joint parent
                    return (int)targetPoseIndex;
                }
            }
        }
        else
        {
            // expression is main, we consider joints that are affected by the expression, not its split versions (even if they exist)

            std::set<uint16_t> jointsAffected;
            const auto &jointsAffectedByExpression = rdfReader->getJointIndicesAffectedByExpression(poseIndex);
            jointsAffected.insert(jointsAffectedByExpression.begin(), jointsAffectedByExpression.end());

            for (const auto &index : jointsAffected)
            {
                if (index == inputJointIndex)
                {
                    return (int)poseIndex;
                }
            }
        }

        // -1 means that we have not found the parent
        return -1;
    };

    // For the current expression index, we need to determine which PSD definition it uses. From this definition,
    // we can find the corrective expression and see which joints it can change (this joints we do not fix).
    // Additionally, from the expression definition we can get the complex pose which we can use to see which expresisons
    // are used to create it (this will be main and corrective expressions, I will call them addends as the function is sum).
    // From this expressions, we can check which joint can be affected by them (starting from highest PSD layers) to find which joints can be moved by them.
    // If a joint is affected by any of the addends, it will be fixed to the value that cooresponds to the complex expression. 
    // If no addends are affecting the joint, its value will be fixed to bind pose value (bind pose joint deltas)

    // get psd definition index for current expression index
    uint16_t psdDefinitionIndex = 0;
    for (uint16_t i = 0; i < rdfReader->getPSDDefinitionCount(); i++)
    {
        uint16_t targetPoseIndex = (uint16_t)rdfReader->getPSDDefinitionTargetExpressionIndex(i);

        if (targetPoseIndex == currentExpressionIndex)
        {
            psdDefinitionIndex = i;
            break;
        }
    }

    // get the joints affected by current expression
    std::set<uint16_t> jointsAffectedByCurrentExpression;

    // for target expressions, we get information from the complex pose
    if (rdfReader->getExpressionType(currentExpressionIndex) != rdf::ExpressionType::Main)
    {
        if (rdfReader->getExpressionPhaseCount(currentExpressionIndex) == 1)
        {
            // get joints affected by corrective expression (they can be changed)
            const auto &correctiveExpressionIndex = rdfReader->getPSDDefinitionCorrectiveExpressionIndex(psdDefinitionIndex);

            if (rdfReader->getExpressionExportedToRig(correctiveExpressionIndex) == true)
            {
                const auto &jointsAffectedByExpression = rdfReader->getJointIndicesAffectedByExpression(correctiveExpressionIndex);

                jointsAffectedByCurrentExpression.insert(jointsAffectedByExpression.begin(), jointsAffectedByExpression.end());
            }
            else
            {
                // if the expression is not assembled to rig, we take the affected joints for its splited versions
                const auto &splitExpressions = mappingOfSurceToSplitExpressions[correctiveExpressionIndex];

                for (const auto &splitExpression : splitExpressions)
                {
                    const auto &jointsAffectedBySplitExpression = rdfReader->getJointIndicesAffectedByExpression(splitExpression);

                    jointsAffectedByCurrentExpression.insert(jointsAffectedBySplitExpression.begin(), jointsAffectedBySplitExpression.end());
                }
            }
        }
        else
        {
            // for expression with phases, we need to find the expressions that have the function phase, as they dictate which joints can really move
            const auto &correctiveExpressionIndex = rdfReader->getPSDDefinitionCorrectiveExpressionIndex(psdDefinitionIndex);

            // we need to find to which expressions is the corrective split (we know that they are splitted in this case, as this is tof mouth_lipsSticky)
            const auto &splitExpressions = mappingOfSurceToSplitExpressions[correctiveExpressionIndex];

            for (const auto &splitExpression : splitExpressions)
            {
                for (uint16_t phaseIndex = 0; phaseIndex < rdfReader->getExpressionPhaseCount(splitExpression); ++phaseIndex)
                {
                    for (uint16_t expressionIndexLocal = 0; expressionIndexLocal < rdfReader->getExpressionCount(); ++expressionIndexLocal)
                    {
                        if (rdfReader->getExpressionFunctionType(expressionIndexLocal) == rdf::ExpressionFunctionType::Phase)
                        {
                            const auto &functionIndex = rdfReader->getExpressionFunctionIndex(expressionIndexLocal);

                            if (rdfReader->getPhaseExpressionFunctionSourceExpressionIndex(functionIndex) == splitExpression
                                && rdfReader->getPhaseExpressionFunctionSourceExpressionPhase(functionIndex) == phaseIndex)
                            {
                                /*LOG_INFO("expression for which we took the function: {}",
                                         std::string(rdfReader->getExpressionName(expressionIndexLocal).c_str()));

                                LOG_INFO("splitExpression: {}", std::string(rdfReader->getExpressionName(splitExpression).c_str()));*/

                                const auto &jointsAffectedBySplitExpression = rdfReader->getJointIndicesAffectedByExpression(expressionIndexLocal);

                                jointsAffectedByCurrentExpression.insert(jointsAffectedBySplitExpression.begin(),
                                                                         jointsAffectedBySplitExpression.end());
                            }
                        }
                    }
                }
            }
        }  
    }
    else
    {
        // if the expression is main, we directly take the indices of the affected joints
        const auto &jointsAffectedByExpression = rdfReader->getJointIndicesAffectedByExpression(currentExpressionIndex);

        jointsAffectedByCurrentExpression.insert(jointsAffectedByExpression.begin(), jointsAffectedByExpression.end());
    }

    // we save which joint was affected by which parent (expression that is source for this joint)
    std::vector<std::pair<uint16_t, int>> jointIndexAndParentExpressionIndexPairs;
    for (const auto &jointIndex : jointsAffectedByCurrentExpression)
    {
        jointIndexAndParentExpressionIndexPairs.push_back({ jointIndex, (int)currentExpressionIndex });
    }

    // now we get the joints that are going to be taken from parent expressions. this is important as we need to know is there
    // a parent for a joint, because if there is not, we will take the joint deltas from the bind pose (this is at the end of the function)

    // if the expression is not main, we take look at the complex expressions and analize the addends of the sum
    // function. For main expressions, we know that the parent for unaffected joints is the bind pose
    std::vector<std::pair<uint16_t, int>> potentialParentIndexPSDLayerPair;
    if (rdfReader->getExpressionType(currentExpressionIndex) != rdf::ExpressionType::Main)
    {
        // get complex pose index
        uint16_t complexPoseIndex = rdfReader->getPSDDefinitionComplexExpressionIndex(psdDefinitionIndex);

        // get complex pose function index
        uint16_t complexPoseFunctionIndex = rdfReader->getExpressionFunctionIndex(complexPoseIndex);

        // get addends that are used to create the complex expression
        const auto &addendIndices = rdfReader->getSumExpressionFunctionExpressionIndicesWithCorrectives(complexPoseFunctionIndex);

        for (int i = 0; i < (int)addendIndices.size(); ++i)
        {
            uint16_t index = addendIndices.at(i);

            if (rdfReader->getExpressionType((uint16_t)index) != rdf::ExpressionType::Main)
            {
                // if the addend is not main, it has to be corrective
                if (rdfReader->getExpressionType((uint16_t)index) != rdf::ExpressionType::Corrective)
                {
                    CARBON_CRITICAL("Expression {} is not corrective", rdfReader->getExpressionName(index).c_str());
                }

                // we will get the expression function, then get the expressions that are in the function to get the target one
                uint16_t expressionFunctionIndex = rdfReader->getExpressionFunctionIndex(index);

                // minuend is the target pose
                const auto &targetPoseIndex = rdfReader->getSubtractExpressionFunctionMinuendExpressionIndex(expressionFunctionIndex);

                if (rdfReader->getExpressionType((uint16_t)targetPoseIndex) != rdf::ExpressionType::Target)
                {
                    CARBON_CRITICAL("Target pose {} is the munuend for {}",
                                    rdfReader->getExpressionName(targetPoseIndex).c_str(),
                                    rdfReader->getExpressionName(index).c_str());
                }

                for (uint16_t definitionIndex = 0; definitionIndex < rdfReader->getPSDDefinitionCount(); ++definitionIndex)
                {
                    uint16_t targetPoseIndexCurrent = (uint16_t)rdfReader->getPSDDefinitionTargetExpressionIndex(definitionIndex);

                    if (targetPoseIndexCurrent == targetPoseIndex)
                    {
                        potentialParentIndexPSDLayerPair.push_back({ index, (int)rdfReader->getPSDDefinitionLayer(definitionIndex) });
                        break;
                    }
                }
            }
            else
            {
                // expression is main
                potentialParentIndexPSDLayerPair.push_back({ index, 0 });
            }
        }

        // sort addends by PSD layer, lower first
        auto compare = [](const std::pair<uint16_t, int> &a, const std::pair<uint16_t, int> &b) { return a.second < b.second; };

        std::sort(potentialParentIndexPSDLayerPair.begin(), potentialParentIndexPSDLayerPair.end(), compare);
    }

    // now determine which joints are taken from parents by excluding the ones that are affected by current expression
    std::vector<uint16_t> jointsTakenFromParents;
    for (uint16_t i = 0; i < rdfReader->getJointCount(); ++i)
    {
        if (std::find(jointsAffectedByCurrentExpression.begin(), jointsAffectedByCurrentExpression.end(), i)
            == jointsAffectedByCurrentExpression.end())
        {
            jointsTakenFromParents.push_back(i);
        }
    }

    // for each joint taken from parent expressions (or bind pose), we will search for the expression that is the parent
    for (const auto &jointIndex : jointsTakenFromParents)
    {
        bool parentFound = false;

        // for expressions that are not main, we iterate over parents to find which is relevant for the joint
        if (rdfReader->getExpressionType(currentExpressionIndex) != rdf::ExpressionType::Main)
        {
            // iterate over parents, starting from the last (highest PSD layer)
            for (auto it = potentialParentIndexPSDLayerPair.rbegin(); it != potentialParentIndexPSDLayerPair.rend(); ++it)
            {
                const auto &potentialParentIndex = it->first;

                auto parentIndex = findRelevantParent(potentialParentIndex, jointIndex);

                // parent index -1 means that the parent was not found
                if (parentIndex != -1)
                {
                    jointIndexAndParentExpressionIndexPairs.push_back({ jointIndex, (int)parentIndex });
                    parentFound = true;
                    break;
                }
            }
        }

        // parent was not found or the current exression is not main
        if (parentFound == false)
        {
            jointIndexAndParentExpressionIndexPairs.push_back({ jointIndex, -1 });
        }
    }

    // sort so that the joint indices are in assending order, as we need this later to fill out the joint deltas values (we return deltas for
    // all joints, respective to their indices in assending order)
    std::sort(jointIndexAndParentExpressionIndexPairs.begin(),
              jointIndexAndParentExpressionIndexPairs.end(),
              [](const std::pair<uint16_t, int> &a, const std::pair<uint16_t, int> &b) { return a.first < b.first; });

    // extract the names of all joints that are not affected by the current expression (fixed joints as they are not allowed to be moved) as this is
    // one of the outputs
    std::vector<std::string> fixedJointsNames;

    // iterate over joints and take values from respective parents
    for (auto it = jointIndexAndParentExpressionIndexPairs.begin(); it != jointIndexAndParentExpressionIndexPairs.end(); ++it)
    {
        auto jointIndex = it->first;
        auto parentIndex = it->second;

        // joints that are affected by the current expression are ignored
        if (parentIndex != currentExpressionIndex)
        {
            std::string jointName = rdfReader->getJointName(jointIndex).c_str();
            fixedJointsNames.push_back(jointName);
        }
    }

    // Calculate world joints for current expression
    std::vector<Affine<float, 3, 3>> currentExpressionJointWorldTransform = CalculateJointsWorldTransformForExpression(
        allExpressionsJointDeltas.at(inputExpressionName),
        rigGeometry);



    // Calculate world joints fro the complex expression
    Eigen::VectorXf complexExpressionJointDeltas = Eigen::VectorXf::Zero(rdfReader->getJointCount() * dof);

    // ovde sam promenio da se hvataju svi izrazi koji se koriste, ovo je relevantan deo
    if (rdfReader->getExpressionType(currentExpressionIndex) != rdf::ExpressionType::Main)
    {
        // get complex pose index
        uint16_t complexPoseIndex = rdfReader->getPSDDefinitionComplexExpressionIndex(psdDefinitionIndex);

        // get complex pose function index
        uint16_t complexPoseFunctionIndex = rdfReader->getExpressionFunctionIndex(complexPoseIndex);

        // get addends that are used to create the complex expression
        const auto &addendIndices = rdfReader->getSumExpressionFunctionExpressionIndicesWithCorrectives(complexPoseFunctionIndex);

        for (const auto& addendIndex : addendIndices)
        {
            //auto complexPoseExpressionMultipliers = rdfReader->getSumExpressionFunctionMultipliers((uint16_t)complexPoseFunctionIndex);
            auto complexPoseExpressionMultipliers = rdfReader->getSumExpressionFunctionMultipliersWithCorrectives((uint16_t)complexPoseFunctionIndex);

            float multiplier = 1.0;
            for (uint16_t i = 0; i < addendIndices.size(); ++i)
            {
                if (addendIndex == addendIndices.at(i))
                {
                    multiplier = complexPoseExpressionMultipliers.at(i);
                    break;
                }
            }

            // §17.13.16: the phase-0 read below assumes the addend is UNPHASED. That invariant holds for
            // def6 — verified that no phased expression appears in ANY Sum function's addend list (neither
            // the plain nor the WithCorrectives variant) — and ResolveCorrectivePsdAddends /
            // EvaluateModels already CARBON_CRITICAL on phased addends. Guard here too so all three sites
            // fail loudly instead of silently reading phase 0 if that invariant is ever broken.
            if (rdfReader->getExpressionPhaseCount(addendIndex) > 1)
            {
                CARBON_CRITICAL("DetermineFixedJoints: phased addend '{}' (index {}, {} phases) of expression "
                                "'{}' — phased addends are not supported (the phase-0 read would be silently wrong)",
                                std::string(rdfReader->getExpressionName(addendIndex)),
                                (int)addendIndex,
                                (int)rdfReader->getExpressionPhaseCount(addendIndex),
                                inputExpressionName);
            }

            // Serialize access to dnaCalibRig->getJointsDelta across all callers of
            // DetermineFixedJoints. See GetJointsDeltaSafe for the race description.
            static std::mutex jointsDeltaCacheMutex;
            const std::vector<float> addendJointDeltasFromDnaCalib =
                GetJointsDeltaSafe(dnaCalibRig.get(), addendIndex, 0, jointsDeltaCacheMutex);

            Eigen::VectorXf addendJointDeltas = Eigen::VectorXf::Zero(static_cast<Eigen::Index>(addendJointDeltasFromDnaCalib.size()));

            // convert to radians
            constexpr float deg2rad = float(CARBON_PI / 180.0);
            for (uint16_t jointIndex = 0; jointIndex < rdfReader->getJointCount(); ++jointIndex)
            {
                // translation
                addendJointDeltas[dof * jointIndex + 0] = addendJointDeltasFromDnaCalib[dof * jointIndex + 0];
                addendJointDeltas[dof * jointIndex + 1] = addendJointDeltasFromDnaCalib[dof * jointIndex + 1];
                addendJointDeltas[dof * jointIndex + 2] = addendJointDeltasFromDnaCalib[dof * jointIndex + 2];

                // rotation
                addendJointDeltas[dof * jointIndex + 3] = deg2rad * addendJointDeltasFromDnaCalib[dof * jointIndex + 3];
                addendJointDeltas[dof * jointIndex + 4] = deg2rad * addendJointDeltasFromDnaCalib[dof * jointIndex + 4];
                addendJointDeltas[dof * jointIndex + 5] = deg2rad * addendJointDeltasFromDnaCalib[dof * jointIndex + 5];

                // scale
                addendJointDeltas[dof * jointIndex + 6] = addendJointDeltasFromDnaCalib[dof * jointIndex + 6];
                addendJointDeltas[dof * jointIndex + 7] = addendJointDeltasFromDnaCalib[dof * jointIndex + 7];
                addendJointDeltas[dof * jointIndex + 8] = addendJointDeltasFromDnaCalib[dof * jointIndex + 8];
            }

            complexExpressionJointDeltas += addendJointDeltas * multiplier;
        }
    }
    else
    {
        // expression is main, joint deltas for joints taken from parents are zero (as there are no parents)
    }

    auto complexExpressionJointsWorldTransform = CalculateJointsWorldTransformForExpression(complexExpressionJointDeltas, rigGeometry);



    // now take world transforms for each joint from corresponding parent expression (current or complex)
    std::vector<Affine<float, 3, 3>> jointsWoldTransforms(rdfReader->getJointCount());
    for (auto it = jointIndexAndParentExpressionIndexPairs.begin(); it != jointIndexAndParentExpressionIndexPairs.end(); ++it)
    {
        const auto &jointIndex = it->first;
        const auto &parentIndex = it->second;

        if (parentIndex == currentExpressionIndex)
        {
            jointsWoldTransforms[jointIndex] = currentExpressionJointWorldTransform[jointIndex];
        }
        else
        {
            jointsWoldTransforms[jointIndex] = complexExpressionJointsWorldTransform[jointIndex];
        }
    }

    // calculate the local transforms and repack them to rigGeometry joints format
    auto jointsLocalTransforms = CalculateJointsLocalTransformFromWorld(jointsWoldTransforms, rigGeometry);

    // calculate local tranfsorms for bind pose
    auto jointsLocalTransformsBind = CalculateJointsLocalTransformFromBindPose(rigGeometry);

    // take local transforms from bind pose for joints that have no parent expression
    for (auto it = jointIndexAndParentExpressionIndexPairs.begin(); it != jointIndexAndParentExpressionIndexPairs.end(); ++it)
    {
        const auto &jointIndex = it->first;
        const auto &parentIndex = it->second;

        if (parentIndex == -1)
        {
            jointsLocalTransforms[jointIndex] = jointsLocalTransformsBind[jointIndex];
        }
    }

    auto outputJointDeltas = RepackJointsLocalTransformToRigGeometryVector(jointsLocalTransforms, rigGeometry);

    return { fixedJointsNames, outputJointDeltas };
}

// NOTE: joitn deltas are in the format that is used by RigGeometry (angles in rad), not in the format of dnaRigCalib (angles in deg)
std::vector<Affine<float, 3, 3>> RigCalibration::CalculateJointsWorldTransformForExpression(const Eigen::VectorXf &jointDeltas,
                                                                                            const std::shared_ptr<RigGeometry<float>> &rigGeometry)
{
    const int numJoints = rigGeometry->GetJointRig().NumJoints();
    int dofPerJoint = (int)jointDeltas.size() / numJoints;

    // create local joint transforms
    std::vector<Affine<float, 3, 3>> jointsLocalTransforms(numJoints);
    for (int jointIndex = 0; jointIndex < numJoints; ++jointIndex)
    {
        const auto &restPose = rigGeometry->GetRestPose(jointIndex);
        const auto &restTrans = restPose.translation();
        const auto &restRot = restPose.rotation();

        Eigen::Vector3f translation;
        translation(0) = restTrans(0) + jointDeltas[dofPerJoint * jointIndex + 0];
        translation(1) = restTrans(1) + jointDeltas[dofPerJoint * jointIndex + 1];
        translation(2) = restTrans(2) + jointDeltas[dofPerJoint * jointIndex + 2];

        const float &drx = jointDeltas[dofPerJoint * jointIndex + 3];
        const float &dry = jointDeltas[dofPerJoint * jointIndex + 4];
        const float &drz = jointDeltas[dofPerJoint * jointIndex + 5];

        const float &dsx = jointDeltas[dofPerJoint * jointIndex + 6];
        const float &dsy = jointDeltas[dofPerJoint * jointIndex + 7];
        const float &dsz = jointDeltas[dofPerJoint * jointIndex + 8];

        Eigen::Matrix3f rotation = restRot * EulerXYZAndScale(drx, dry, drz, float(1) + dsx, float(1) + dsy, float(1) + dsz);

        jointsLocalTransforms[jointIndex].SetTranslation(translation);
        jointsLocalTransforms[jointIndex].SetLinear(rotation);
    }

    // calculate world positions
    const JointRig2<float> &jointRig = rigGeometry->GetJointRig();

    std::vector<Affine<float, 3, 3>> jointsWorldTransforms(numJoints);
    for (std::uint16_t jointIndex = 0; jointIndex < numJoints; jointIndex++)
    {
        const int parentJointIndex = jointRig.GetParentIndex(jointIndex);
        if (parentJointIndex >= 0)
        {
            const Affine<float, 3, 3> &parentWorldTransform = jointsWorldTransforms[parentJointIndex];
            jointsWorldTransforms[jointIndex] = parentWorldTransform * jointsLocalTransforms[jointIndex];
        }
        else
        {
            // for root the local is the world
            jointsWorldTransforms[jointIndex] = jointsLocalTransforms[jointIndex];
        }
    }

    return jointsWorldTransforms;
}

std::vector<Affine<float, 3, 3>> RigCalibration::CalculateJointsWorldTransformForExpression(const int expressionId,
                                                                                             const int phase,
                                                                                             const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
                                                                                             const std::shared_ptr<RigGeometry<float>> &rigGeometry)
{
    constexpr float deg2rad = float(CARBON_PI / 180.0);

    const int numJoints = rigGeometry->GetJointRig().NumJoints();

    // Serialize access to dnaCalibRig->getJointsDelta across all callers of this
    // overload. See GetJointsDeltaSafe for the race description.
    static std::mutex jointsDeltaCacheMutex;
    const std::vector<float> jointDeltas =
        GetJointsDeltaSafe(dnaCalibRig.get(), (uint16_t)expressionId, (uint16_t)phase, jointsDeltaCacheMutex);

    int dofPerJoint = (int)jointDeltas.size() / numJoints;

    // create local joint transforms
    std::vector<Affine<float, 3, 3>> jointsLocalTransforms(numJoints);
    for (int jointIndex = 0; jointIndex < numJoints; ++jointIndex)
    {
        const auto &restPose = rigGeometry->GetRestPose(jointIndex);
        const auto &restTrans = restPose.translation();
        const auto &restRot = restPose.rotation();

        Eigen::Vector3f translation;
        translation(0) = restTrans(0) + jointDeltas[dofPerJoint * jointIndex + 0];
        translation(1) = restTrans(1) + jointDeltas[dofPerJoint * jointIndex + 1];
        translation(2) = restTrans(2) + jointDeltas[dofPerJoint * jointIndex + 2];

        const float &drx = deg2rad * jointDeltas[dofPerJoint * jointIndex + 3];
        const float &dry = deg2rad * jointDeltas[dofPerJoint * jointIndex + 4];
        const float &drz = deg2rad * jointDeltas[dofPerJoint * jointIndex + 5];

        const float &dsx = jointDeltas[dofPerJoint * jointIndex + 6];
        const float &dsy = jointDeltas[dofPerJoint * jointIndex + 7];
        const float &dsz = jointDeltas[dofPerJoint * jointIndex + 8];

        Eigen::Matrix3f rotation = restRot * EulerXYZAndScale(drx, dry, drz, float(1) + dsx, float(1) + dsy, float(1) + dsz);

        jointsLocalTransforms[jointIndex].SetTranslation(translation);
        jointsLocalTransforms[jointIndex].SetLinear(rotation);
    }

    // calculate world positions
    const JointRig2<float> &jointRig = rigGeometry->GetJointRig();

    std::vector<Affine<float, 3, 3>> jointsWorldTransforms(numJoints);
    for (std::uint16_t jointIndex = 0; jointIndex < numJoints; jointIndex++)
    {
        const int parentJointIndex = jointRig.GetParentIndex(jointIndex);
        if (parentJointIndex >= 0)
        {
            const Affine<float, 3, 3> &parentWorldTransform = jointsWorldTransforms[parentJointIndex];
            jointsWorldTransforms[jointIndex] = parentWorldTransform * jointsLocalTransforms[jointIndex];
        }
        else
        {
            // for root the local is the world
            jointsWorldTransforms[jointIndex] = jointsLocalTransforms[jointIndex];
        }
    }

    return jointsWorldTransforms;
}

std::vector<Affine<float, 3, 3>> RigCalibration::CalculateJointsLocalTransformFromWorld(const std::vector<Affine<float, 3, 3>> &jointsWorldTransforms,
                                                                                        const std::shared_ptr<RigGeometry<float>> &rigGeometry)
{
    const int numJoints = rigGeometry->GetJointRig().NumJoints();
    const JointRig2<float> &jointRig = rigGeometry->GetJointRig();

    std::vector<Affine<float, 3, 3>> jointsLocalTransforms(numJoints);
    for (std::uint16_t jointIndex = 0; jointIndex < numJoints; jointIndex++)
    {
        const int parentJointIndex = jointRig.GetParentIndex(jointIndex);
        if (parentJointIndex >= 0)
        {
            const Affine<float, 3, 3> &parentWorldTransform = jointsWorldTransforms[parentJointIndex];
            jointsLocalTransforms[jointIndex] = parentWorldTransform.Inverse() * jointsWorldTransforms[jointIndex];
        }
        else
        {
            // for root the local is the world
            jointsLocalTransforms[jointIndex] = jointsWorldTransforms[jointIndex];
        }
    }

    return jointsLocalTransforms;
}

std::vector<Affine<float, 3, 3>> RigCalibration::CalculateJointsLocalTransformFromBindPose(const std::shared_ptr<RigGeometry<float>> &rigGeometry)
{
    const int numJoints = rigGeometry->GetJointRig().NumJoints();
    const JointRig2<float> &jointRig = rigGeometry->GetJointRig();

    std::vector<Affine<float, 3, 3>> jointsLocalTransforms(numJoints);
    for (std::uint16_t jointIndex = 0; jointIndex < numJoints; jointIndex++)
    {
        const int parentJointIndex = jointRig.GetParentIndex(jointIndex);
        if (parentJointIndex >= 0)
        {
            const Affine<float, 3, 3> &parentWorldTransform = rigGeometry->GetBindMatrix(parentJointIndex);
            jointsLocalTransforms[jointIndex] = parentWorldTransform.Inverse() * rigGeometry->GetBindMatrix(jointIndex);
        }
        else
        {
            // for root the local is the world
            jointsLocalTransforms[jointIndex] = rigGeometry->GetBindMatrix(jointIndex);
        }
    }

    return jointsLocalTransforms;
}

Eigen::VectorXf RigCalibration::RepackJointsLocalTransformToDnaCalibVector(const std::vector<Affine<float, 3, 3>> &jointsLocalTransforms,
                                                                           const std::shared_ptr<RigGeometry<float>> &rigGeometry)
{
    constexpr float rad2deg = float(180.0 / CARBON_PI);

    const int numJoints = rigGeometry->GetJointRig().NumJoints();
    const int dofPerJoint = 9;

    Eigen::VectorXf modifiedJointDeltas = Eigen::VectorXf::Zero(numJoints * dofPerJoint);

    for (int jointIndex = 0; jointIndex < numJoints; ++jointIndex)
    {
        const Affine<float, 3, 3> &jointLocalTransform = jointsLocalTransforms[jointIndex];

        // use rest pose with fixed joints as they will be saved in the DNA (thus we need the delta w.r.t. to them)
        const auto &restPose = rigGeometry->GetRestPose(jointIndex);
        const auto &restTrans = restPose.translation();
        const auto &restRot = restPose.rotation();

        Eigen::Vector3f deltaTranslation;
        deltaTranslation(0) = jointLocalTransform.Translation()(0) - restTrans(0);
        deltaTranslation(1) = jointLocalTransform.Translation()(1) - restTrans(1);
        deltaTranslation(2) = jointLocalTransform.Translation()(2) - restTrans(2);

        Eigen::Matrix3f deltaRotationMat = restRot.transpose() * jointLocalTransform.Linear();

        // read the scale as the norm of the columns of the rotation matrix
        Eigen::Vector3f scale;
        scale(0) = deltaRotationMat.col(0).norm();
        scale(1) = deltaRotationMat.col(1).norm();
        scale(2) = deltaRotationMat.col(2).norm();

        Eigen::Vector3f deltaScale;
        deltaScale(0) = scale(0) - (float)1.0;
        deltaScale(1) = scale(1) - (float)1.0;
        deltaScale(2) = scale(2) - (float)1.0;

        // remove the scale from the rotation matrix
        deltaRotationMat.col(0) /= scale(0);
        deltaRotationMat.col(1) /= scale(1);
        deltaRotationMat.col(2) /= scale(2);

        Eigen::Vector3f deltaRotation = rad2deg * RotationMatrixToEulerXYZ(deltaRotationMat);

        // save result
        modifiedJointDeltas(jointIndex * dofPerJoint + 0) = deltaTranslation(0);
        modifiedJointDeltas(jointIndex * dofPerJoint + 1) = deltaTranslation(1);
        modifiedJointDeltas(jointIndex * dofPerJoint + 2) = deltaTranslation(2);

        modifiedJointDeltas(jointIndex * dofPerJoint + 3) = deltaRotation(0);
        modifiedJointDeltas(jointIndex * dofPerJoint + 4) = deltaRotation(1);
        modifiedJointDeltas(jointIndex * dofPerJoint + 5) = deltaRotation(2);

        modifiedJointDeltas(jointIndex * dofPerJoint + 6) = deltaScale(0);
        modifiedJointDeltas(jointIndex * dofPerJoint + 7) = deltaScale(1);
        modifiedJointDeltas(jointIndex * dofPerJoint + 8) = deltaScale(2);
    }

    return modifiedJointDeltas;
}

Eigen::VectorXf RigCalibration::RepackJointsLocalTransformToRigGeometryVector(const std::vector<Affine<float, 3, 3>> &jointsLocalTransforms,
                                                                              const std::shared_ptr<RigGeometry<float>> &rigGeometry)
{
    const int numJoints = rigGeometry->GetJointRig().NumJoints();
    const int dofPerJoint = 9;

    Eigen::VectorXf modifiedJointDeltas = Eigen::VectorXf::Zero(numJoints * dofPerJoint);

    for (int jointIndex = 0; jointIndex < numJoints; ++jointIndex)
    {
        const Affine<float, 3, 3> &jointLocalTransform = jointsLocalTransforms[jointIndex];

        // use rest pose with fixed joints as they will be saved in the DNA (thus we need the delta w.r.t. to them)
        const auto &restPose = rigGeometry->GetRestPose(jointIndex);
        const auto &restTrans = restPose.translation();
        const auto &restRot = restPose.rotation();

        Eigen::Vector3f deltaTranslation;
        deltaTranslation(0) = jointLocalTransform.Translation()(0) - restTrans(0);
        deltaTranslation(1) = jointLocalTransform.Translation()(1) - restTrans(1);
        deltaTranslation(2) = jointLocalTransform.Translation()(2) - restTrans(2);

        Eigen::Matrix3f deltaRotationMat = restRot.transpose() * jointLocalTransform.Linear();

        // read the scale as the norm of the columns of the rotation matrix
        Eigen::Vector3f scale;
        scale(0) = deltaRotationMat.col(0).norm();
        scale(1) = deltaRotationMat.col(1).norm();
        scale(2) = deltaRotationMat.col(2).norm();

        Eigen::Vector3f deltaScale;
        deltaScale(0) = scale(0) - (float)1.0;
        deltaScale(1) = scale(1) - (float)1.0;
        deltaScale(2) = scale(2) - (float)1.0;

        // remove the scale from the rotation matrix
        deltaRotationMat.col(0) /= scale(0);
        deltaRotationMat.col(1) /= scale(1);
        deltaRotationMat.col(2) /= scale(2);

        Eigen::Vector3f deltaRotation = RotationMatrixToEulerXYZ(deltaRotationMat);

        // save result
        modifiedJointDeltas(jointIndex * dofPerJoint + 0) = deltaTranslation(0);
        modifiedJointDeltas(jointIndex * dofPerJoint + 1) = deltaTranslation(1);
        modifiedJointDeltas(jointIndex * dofPerJoint + 2) = deltaTranslation(2);

        modifiedJointDeltas(jointIndex * dofPerJoint + 3) = deltaRotation(0);
        modifiedJointDeltas(jointIndex * dofPerJoint + 4) = deltaRotation(1);
        modifiedJointDeltas(jointIndex * dofPerJoint + 5) = deltaRotation(2);

        modifiedJointDeltas(jointIndex * dofPerJoint + 6) = deltaScale(0);
        modifiedJointDeltas(jointIndex * dofPerJoint + 7) = deltaScale(1);
        modifiedJointDeltas(jointIndex * dofPerJoint + 8) = deltaScale(2);
    }

    return modifiedJointDeltas;
}

VertexWeights<float> RigCalibration::GetDefaultFittingMask(const std::string &expressionName,
                                                           const VertexWeights<float> &defultNeutralFittingMask,
                                                           const std::shared_ptr<ModelData> &modelData,
                                                           const std::vector<std::vector<int>> &m_vertexNeighbours,
                                                           const std::shared_ptr<const RigGeometry<float>> &rigGeometryArchetype,
                                                           dna::BinaryStreamReader *dnaReader,
                                                           dnac2::RigDefinitionBinaryStreamReader *rdfReader,
                                                           bool withBlendshapes)
{
    if (expressionName == modelData->GetNeutralName())
    {
        return defultNeutralFittingMask;
    }

    auto dilate = [&](const Eigen::VectorXf &vertexWeights)
    {
        Eigen::VectorXf newVertexWeights = vertexWeights;
        for (int i = 0; i < (int)newVertexWeights.size(); ++i)
        {
            float w = vertexWeights[i];
            for (int vID : m_vertexNeighbours[i])
            {
                w = std::max<float>(w, vertexWeights[vID]);
            }
            newVertexWeights[i] = w;
        }

        return newVertexWeights;
    };

    auto erode = [&](const Eigen::VectorXf &vertexWeights)
    {
        Eigen::VectorXf newVertexWeights = vertexWeights;
        for (int i = 0; i < (int)newVertexWeights.size(); ++i)
        {
            float w = vertexWeights[i];
            for (int vID : m_vertexNeighbours[i])
            {
                w = std::min<float>(w, vertexWeights[vID]);
            }
            newVertexWeights[i] = w;
        }

        return newVertexWeights;
    };

    auto smoothMask = [&](const Eigen::VectorXf &vertexWeights)
    {
        Eigen::VectorXf newVertexWeights = vertexWeights;
        for (int i = 0; i < (int)newVertexWeights.size(); ++i)
        {
            float w = vertexWeights[i];
            int count = 1;
            for (int vID : m_vertexNeighbours[i])
            {
                w += vertexWeights[vID];
                count++;
            }
            w /= float(count);
            newVertexWeights[i] = w;
        }
        return newVertexWeights;
    };

    // Calculate the fitting mask by comparing archetype neutral with archetype expression (mean params for the expression)

    const auto &expressionModel = modelData->GetModel(expressionName);

    if (expressionModel == nullptr)
    {
        return defultNeutralFittingMask;
    }

    std::vector<Eigen::MatrixXf> linearModelModes;
    std::vector<Eigen::VectorXf> linearModelMean;

    RigCalibration::GetLinearSubspacePerRegionSeparateModels(modelData->GetExpressionGeneCodeModes(expressionName),
                                                             linearModelModes,
                                                             linearModelMean);

    int numParams = 0;
    for (int r = 0; r < (int)linearModelMean.size(); ++r)
    {
        numParams += (int)linearModelMean[r].size();
    }

    int iter = 0;
    Eigen::VectorXf pcaCoeffs = Eigen::VectorXf::Zero(numParams);
    for (int r = 0; r < (int)linearModelMean.size(); ++r)
    {
        const auto &mean = linearModelMean[r];
        pcaCoeffs.segment(iter, mean.size()) = mean;
        iter += (int)mean.size();
    }

    // G4: corrective DB stores only the corrective delta; the "average actor" mask must be built
    // from the FULL target. Addends fall back to DefaultParameters() (no override) — appropriate
    // because pcaCoeffs here is itself the gene-code-mean ("average actor") param set. For a
    // non-corrective DB this reduces to DecodeExpressionData (unchanged behavior).
    auto expressionData = RigCalibration::EvaluateExpressionFullTarget(modelData, expressionName, pcaCoeffs, dnaReader, rdfReader);

    auto jointDeltas = expressionData.jointDeltas;
    auto blendshapeDeltas = expressionData.blendshapeDeltas;

    // const std::shared_ptr<const RigGeometry<float>> rigGeometryArchetype = m_archetypeRig->GetRigGeometry();
    RigGeometry<float>::State archetypeRigState;

    std::pair<std::vector<int>, std::vector<DiffDataMatrix<float, 3, -1>>> outputBs;
    for (const auto &[name, deltas] : expressionData.blendshapeDeltas)
    {
        outputBs.second.push_back(DiffDataMatrix<float, 3, -1>(deltas));
        outputBs.first.push_back(rigGeometryArchetype->GetMeshIndex(name));
    }

    if (withBlendshapes)
    {
        archetypeRigState = rigGeometryArchetype->EvaluateWithPerMeshBlendshapes(DiffDataAffine<float, 3, 3> {},
                                                                                 DiffData<float>(jointDeltas),
                                                                                 outputBs.second,
                                                                                 outputBs.first);
    }
    else
    {
        const int numMeshes = rigGeometryArchetype->NumMeshes();
        std::vector<int> meshIndices(numMeshes);
        std::iota(meshIndices.begin(), meshIndices.end(), 0);

        archetypeRigState = rigGeometryArchetype->EvaluateWithPerMeshBlendshapes(DiffDataAffine<float, 3, 3> {},
                                                                                 DiffData<float>(jointDeltas),
                                                                                 {},
                                                                                 meshIndices);
    }


    int numVertices = (int)rigGeometryArchetype->GetMesh(0).Vertices().cols();
    Eigen::VectorXf binarized(numVertices);

    // get adequate index for the head mesh
    const auto rigStateMeshIndices = archetypeRigState.MeshIndices();

    Eigen::Matrix3Xf expressionMesh;
    for (int i = 0; i < (int)rigStateMeshIndices.size(); ++i)
    {
        if (rigStateMeshIndices[i] != 0)
        {
            continue;
        }

        expressionMesh = archetypeRigState.Vertices()[i].Matrix();
    }
    Eigen::Matrix3Xf changesToNeutral = expressionMesh - rigGeometryArchetype->GetMesh(0).Vertices();

    for (int i = 0; i < numVertices; i++)
    {
        float mean = changesToNeutral.col(i).cwiseAbs().mean();
        if (std::abs(mean) < 1e-2)
        {
            binarized(i) = 0;
        }
        else
        {
            // combine with DNA estimator to get rid of the neck
            binarized(i) = 1 && defultNeutralFittingMask.Weights()[i];
        }
    }

    for (int i = 0; i < 3; ++i)
    {
        binarized = dilate(binarized);
    }

    for (int i = 0; i < 3; ++i)
    {
        binarized = erode(binarized);
    }


    for (int i = 0; i < 5; i++)
    {
        binarized = smoothMask(binarized);
    }

    return binarized;
}

std::map<std::string, std::map<std::string, Eigen::Matrix3Xf>> RigCalibration::CalculateExpressionsAddSculptDeltasAndRefine(
    const std::map<std::string, Eigen::VectorXf> &jointDeltas,
    const std::map<std::string, std::map<std::string, Eigen::Matrix3Xf>> &blendshapeDeltas,
    const std::map<std::string, std::map<std::string, Eigen::Matrix<float, 3, -1>>> &sculptDeltas,
    const std::vector<std::string> &fittedExpressions,
    const std::shared_ptr<ModelData> &modelData,
    pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
    dnac2::RigDefinitionBinaryStreamReader *rdfReader,
    std::map<std::string, std::vector<std::string>> *predefinedInfluencedExpressionsUpstream,
    std::map<std::string, std::vector<std::string>> *predefinedInfluencedExpressionsDownstream,
    const RigCalibration::RigCalibrationMode &rigCalibrationMode,
    const std::map<std::string, std::shared_ptr<ExpressionRefinementSettings>> &perExpressionRefinementSettings,
    const float lipsCloserLowerMovementPercentage,
    const float eyesCloserLowerMovementPercentage,
    const int lipsCloserJointsFittingIterations,
    std::map<std::string, Eigen::VectorXf> *allTargetFittingMasks,
    std::map<std::string, bool> *refineFittedExpressions,
    const std::shared_ptr<ExpressionRefinementTemplate> &refinementTemplate,
    const std::shared_ptr<RigGeometry<float>> &rigGeometry,
    const Eigen::VectorXf &jointScaleMultipler,
    const std::map<int, Eigen::VectorXf> &blendshapeScaleMultiplier,
    std::map<std::string, Eigen::VectorXf> &jointDeltasForDnaCalib,
    std::map<std::string, std::vector<RigCalibration::CBSTuple>> &CBSForDnaCalib,
    const bool useExternalThreadPool,
    const std::shared_ptr<TaskThreadPool> &threadPool,
    const std::vector<std::string> *meshNames)
{
    // The lips/eyes values are the caller's built-in defaults: they fill in only what the closures do not configure.
    ClosureOverrides closureDefaults;
    closureDefaults["lips"].lowerZipperMovementPercentage = lipsCloserLowerMovementPercentage;
    closureDefaults["eyes"].lowerZipperMovementPercentage = eyesCloserLowerMovementPercentage;
    if (lipsCloserJointsFittingIterations > 0)
    {
        closureDefaults["lips"].jointFittingIterations = lipsCloserJointsFittingIterations;
    }
    const ClosureOverrides closureOverrides =
        refinementTemplate ? ClosureDefaultsFor(*refinementTemplate, closureDefaults) : ClosureOverrides {};
    return CalculateExpressionsAddSculptDeltasAndRefine(jointDeltas,
                                                        blendshapeDeltas,
                                                        sculptDeltas,
                                                        fittedExpressions,
                                                        modelData,
                                                        dnaCalibRig,
                                                        rdfReader,
                                                        predefinedInfluencedExpressionsUpstream,
                                                        predefinedInfluencedExpressionsDownstream,
                                                        rigCalibrationMode,
                                                        perExpressionRefinementSettings,
                                                        closureOverrides,
                                                        allTargetFittingMasks,
                                                        refineFittedExpressions,
                                                        refinementTemplate,
                                                        rigGeometry,
                                                        jointScaleMultipler,
                                                        blendshapeScaleMultiplier,
                                                        jointDeltasForDnaCalib,
                                                        CBSForDnaCalib,
                                                        useExternalThreadPool,
                                                        threadPool,
                                                        meshNames);
}

std::map<std::string, std::map<std::string, Eigen::Matrix3Xf>> RigCalibration::CalculateExpressionsAddSculptDeltasAndRefine(
    const std::map<std::string, Eigen::VectorXf> &jointDeltas,
    const std::map<std::string, std::map<std::string, Eigen::Matrix3Xf>> &blendshapeDeltas,
    const std::map<std::string, std::map<std::string, Eigen::Matrix<float, 3, -1>>> &sculptDeltas,
    const std::vector<std::string> &fittedExpressions,
    const std::shared_ptr<ModelData> &modelData,
    pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
    dnac2::RigDefinitionBinaryStreamReader *rdfReader,
    std::map<std::string, std::vector<std::string>> *predefinedInfluencedExpressionsUpstream,
    std::map<std::string, std::vector<std::string>> *predefinedInfluencedExpressionsDownstream,
    const RigCalibration::RigCalibrationMode &rigCalibrationMode,
    const std::map<std::string, std::shared_ptr<ExpressionRefinementSettings>> &perExpressionRefinementSettings,
    const ClosureOverrides &closureOverrides,
    std::map<std::string, Eigen::VectorXf> *allTargetFittingMasks,
    std::map<std::string, bool> *refineFittedExpressions,
    const std::shared_ptr<ExpressionRefinementTemplate> &refinementTemplate,
    const std::shared_ptr<RigGeometry<float>> &rigGeometry,
    const Eigen::VectorXf &jointScaleMultipler,
    const std::map<int, Eigen::VectorXf> &blendshapeScaleMultiplier,
    std::map<std::string, Eigen::VectorXf> &jointDeltasForDnaCalib,
    std::map<std::string, std::vector<RigCalibration::CBSTuple>> &CBSForDnaCalib,
    const bool useExternalThreadPool,
    const std::shared_ptr<TaskThreadPool> &threadPool,
    const std::vector<std::string> *meshNames)
{
    // A refit after another closure would undo it; fail once here, with the expression's name, rather than per
    // expression inside the refinement tasks.
    if (refinementTemplate)
    {
        CheckClosureRefitOrder(*refinementTemplate, perExpressionRefinementSettings, closureOverrides);
    }

    // Determine which expressions to change, add sculpt deltas and refine

    // Create local copy of joints and CBS for manipulation
    std::map<std::string, Eigen::VectorXf> localJointDeltas = jointDeltas;
    std::map<std::string, std::map<std::string, Eigen::Matrix3Xf>> localBlendshapeDeltas = blendshapeDeltas;

    // init outputs
    for (auto it = localJointDeltas.begin(); it != localJointDeltas.end(); ++it)
    {
        jointDeltasForDnaCalib[it->first] = {};
        CBSForDnaCalib[it->first] = {};
    }

    // create local copy of sculpt deltas for manipulation
    std::map<std::string, std::map<std::string, Eigen::Matrix<float, 3, -1>>> localSculptDeltas = sculptDeltas;

    std::vector<std::string> expressionModelNames = modelData->GetModelNames();
    auto neutralIt = std::find(expressionModelNames.begin(), expressionModelNames.end(), modelData->GetNeutralName());
    if (neutralIt != expressionModelNames.end())
    {
        expressionModelNames.erase(neutralIt);
    }

    auto skinningIt = std::find(expressionModelNames.begin(), expressionModelNames.end(), modelData->GetSkinningName());
    if (skinningIt != expressionModelNames.end())
    {
        expressionModelNames.erase(skinningIt);
    }

    // get expressions for update, their parents and mapping which mask to use with which parent deltas
    auto [allNonFittedExpressions, parents, expressionMaskParentsPairs, parentsDeltasMultipliers] = RigCalibration::DetermineExpressionsForUpdate(
        fittedExpressions,
        expressionModelNames,
        dnaCalibRig,
        rdfReader,
        predefinedInfluencedExpressionsUpstream,
        predefinedInfluencedExpressionsDownstream,
        rigCalibrationMode,
        /*isCorrectiveDb = */ modelData->IsCorrectiveDatabase());

    // [calib-ledger] (reusable debugging aid): classify every non-fitted expression in the write set by
    // its *sculpt* parentage — who donates blendshape deltas to it on this write path:
    //   - sculptParented  : has a donor in `parents`, so it receives that donor's sculpt delta.
    //   - noSculptParent  : in the write set with NO donor -> it is merely RE-EVALUATED from its PCA
    //                       params, and will show PCA reconstruction error vs the pristine autorig
    //                       shape. This is the category that explains "X changed even though nothing
    //                       fit it" (e.g. an upstream pulled in via the rig-walk fallback above).
    //
    // §23.8: this says NOTHING about whether an expression's PCA parameters were re-derived. Sculpt
    // parentage and PCA parentage are different relations, and reading one as the other cost a wrong
    // hypothesis during the §17.13.20 investigation. For PCA truth read `[prop-derived]` /
    // `[prop-skip]`, emitted by PropagateDependents itself, which is the only place that knows.
    //
    // Emitted once per calibration; the noSculptParent list is the high-signal part for sweep debugging.
    {
        std::set<std::string> fittedSet(fittedExpressions.begin(), fittedExpressions.end());
        int sculptParentedCount = 0, noSculptParentCount = 0;
        std::string noSculptParent;
        for (const auto &e : allNonFittedExpressions)
        {
            if (fittedSet.count(e) != 0) { continue; }
            const auto pit = parents.find(e);
            if (pit != parents.end() && !pit->second.empty()) { ++sculptParentedCount; }
            else { ++noSculptParentCount; noSculptParent += (noSculptParent.empty() ? "" : ",") + e; }
        }
        LOG_INFO("[calib-ledger] mode={} corrDb={} fitted={} sculptParented={} noSculptParent={}",
                 static_cast<int>(rigCalibrationMode), modelData->IsCorrectiveDatabase(),
                 fittedSet.size(), sculptParentedCount, noSculptParentCount);
        LOG_INFO("[calib-ledger-nosculptparent] {}", noSculptParent);

        // [cross-sculpt] (reusable debugging aid): a sculpt-delta transfer where the DELTA source
        // differs from the MASK source ({maskParent, deltaParent} with maskParent != deltaParent) is
        // the unambiguous signature of the upstream/cross wiring built by
        // GetPredefinedUpstreamDownstreamParents (an expression receiving a delta from an expression
        // that is NOT its ancestor — i.e. upward/lateral propagation). The else-branch (plain
        // DOWN/DOWN_UP/ALL) only ever emits {p, p} pairs, so it will print nothing here. For each such
        // pair we also report whether the delta source actually carries a sculpt delta (exact-fit), i.e.
        // whether a residual really propagates. This empirically answers "does upward sculpt transfer
        // happen, and in which mode?" straight from a sweep log.
        int crossCount = 0;
        for (const auto &[expr, pairs] : expressionMaskParentsPairs)
        {
            for (const auto &mp : pairs)
            {
                if (mp.first != mp.second)
                {
                    const bool srcHasSculpt = sculptDeltas.find(mp.second) != sculptDeltas.end();
                    LOG_INFO("[cross-sculpt] recipient='{}' maskFrom='{}' deltaFrom='{}' deltaSrcHasSculpt={}",
                             expr, mp.first, mp.second, srcHasSculpt);
                    ++crossCount;
                }
            }
        }
        LOG_INFO("[cross-sculpt-summary] mode={} crossTransfers={}", static_cast<int>(rigCalibrationMode), crossCount);
    }

    // collect all expressions (parents + dependent)
    std::vector<std::string> expressionNames;
    expressionNames.insert(expressionNames.begin(), fittedExpressions.begin(), fittedExpressions.end());
    expressionNames.insert(expressionNames.begin(), allNonFittedExpressions.begin(), allNonFittedExpressions.end());

    std::map<std::string, std::map<std::string, Eigen::Matrix3Xf>> output;
    for (const auto &name : expressionNames)
    {
        output[name] = {};
    }

    // Create expressions hierarchy based on PSD layers
    auto dnaCalibMapping = RigCalibration::ExpressionNameToRdfIndexMap(expressionNames, rdfReader);

    std::map<int, std::vector<std::pair<std::string, uint16_t>>> expressionsHierarchy;
    int mainExpressionsLayer = 0;
    for (const auto &name : expressionNames)
    {
        auto it = dnaCalibMapping.find(name);
        if ((it != dnaCalibMapping.end()) && (name != modelData->GetNeutralName()) && (name != modelData->GetSkinningName()))
        {
            const auto &index = it->second.first;

            // add main expressions
            if (rdfReader->getExpressionType((uint16_t)index) == rdf::ExpressionType::Main)
            {
                // check if this is the first expression in this layer
                if (expressionsHierarchy.find(mainExpressionsLayer) == expressionsHierarchy.end())
                {
                    expressionsHierarchy[mainExpressionsLayer] = {};
                }

                expressionsHierarchy[mainExpressionsLayer].push_back({ name, (uint16_t)index });
            }

            // add target expressions
            for (uint16_t i = 0; i < rdfReader->getPSDDefinitionCount(); i++)
            {
                uint16_t targetPoseIndex = (uint16_t)rdfReader->getPSDDefinitionTargetExpressionIndex(i);

                if (targetPoseIndex == index)
                {
                    std::string targetPoseName = rdfReader->getExpressionName(targetPoseIndex).c_str();

                    int targetPosePSDLayer = static_cast<int>(rdfReader->getPSDDefinitionLayer(i));

                    // check if this is the first expression in this layer
                    if (expressionsHierarchy.find(targetPosePSDLayer) == expressionsHierarchy.end())
                    {
                        expressionsHierarchy[targetPosePSDLayer] = {};
                    }

                    expressionsHierarchy[targetPosePSDLayer].push_back({ name, targetPoseIndex });
                }
            }
        }
    }

    // save layers indices for later use
    std::set<int> layersSet;
    for (auto it = expressionsHierarchy.begin(); it != expressionsHierarchy.end(); ++it)
    {
        layersSet.insert(it->first);
    }

    std::vector<int> layersVec(layersSet.begin(), layersSet.end());
    std::sort(layersVec.begin(), layersVec.end());

    // create lambda that calculates the joints and CBS
    auto calculateJointsDeltasAndCBS = [&](int iter, const std::vector<std::string> &inputExpressionNames, bool useParentSculptDeltas)
    {
        auto expressionName = inputExpressionNames[iter];

        auto it = dnaCalibMapping.find(expressionName);
        if (it != dnaCalibMapping.end() && expressionName != modelData->GetNeutralName())
        {
            auto refinementIt = perExpressionRefinementSettings.find(expressionName);

            std::shared_ptr<ExpressionRefinementSettings> expressionRefinementSettings;
            if (refinementIt != perExpressionRefinementSettings.end() && refinementIt->second)
            {
                // Shared, not copied: nothing writes into the settings. The runtime closure values travel as
                // closureOverrides instead (this code used to write them into the caller's settings objects).
                expressionRefinementSettings = refinementIt->second;
            }
            else
            {
                // make dummy expression setting to be used in refinement as the refinement
                // is used for sculpt deltas transfer
                // TODO: decouple sculpt deltas and refinement
                expressionRefinementSettings = std::make_shared<ExpressionRefinementSettings>();
            }

            RigCalibration::JointsAndCBSCalculationInputs jointsAndCBSCalculationInputs { expressionName,
                                                                                          // jointDeltas,
                                                                                          localJointDeltas,
                                                                                          localSculptDeltas,
                                                                                          parents,
                                                                                          parentsDeltasMultipliers,
                                                                                          expressionMaskParentsPairs,
                                                                                          allTargetFittingMasks,
                                                                                          expressionRefinementSettings,
                                                                                          refineFittedExpressions,
                                                                                          refinementTemplate,
                                                                                          rigGeometry,
                                                                                          dnaCalibRig,
                                                                                          jointScaleMultipler,
                                                                                          blendshapeScaleMultiplier,
                                                                                          useParentSculptDeltas,
                                                                                          &closureOverrides,
                                                                                          /*fixRotationForJointsFitting = */ false,
                                                                                          rdfReader,
                                                                                          meshNames };

            auto jointDeltaIt = localJointDeltas.find(expressionName);
            auto blendshapeDeltaIt = localBlendshapeDeltas.find(expressionName);
            auto jointDeltaForCalibIt = jointDeltasForDnaCalib.find(expressionName);
            auto cbsForDnaCalibIt = CBSForDnaCalib.find(expressionName);
            auto outputIt = output.find(expressionName);

            bool hasJointDelta = jointDeltaIt != localJointDeltas.end();
            bool hasBlendshapeDelta = blendshapeDeltaIt != localBlendshapeDeltas.end();
            bool hasJointDeltaForCalib = jointDeltaForCalibIt != jointDeltasForDnaCalib.end();
            bool hasCbsForDna = cbsForDnaCalibIt != CBSForDnaCalib.end();
            bool hasOutput = outputIt != output.end();

            if (hasJointDelta && hasBlendshapeDelta && hasJointDeltaForCalib && hasCbsForDna && hasOutput)
            {
                RigCalibration::JointsAndCBSCalculationOutputs jointsAndCBSCalculationOutputs { jointDeltaIt->second,
                                                                                                blendshapeDeltaIt->second,
                                                                                                jointDeltaForCalibIt->second,
                                                                                                cbsForDnaCalibIt->second,
                                                                                                outputIt->second };


                RigCalibration::CalculateJointsDeltasAndCBSWithSculptDeltas(jointsAndCBSCalculationInputs, jointsAndCBSCalculationOutputs);
            }
            else
            {
                CARBON_CRITICAL("Missing data for expression {}", expressionName);
            }
        }
        else
        {
            LOG_INFO("Joint and CBS calibration: Expressions {} not found in rig definition", expressionName);
        }
    };

    // create lambda that sets the expressions to the dnaCalibRig
    auto setExpressionToDnaCalibRig = [&](std::string expressionName)
    {
        auto it = dnaCalibMapping.find(expressionName);
        if ((it != dnaCalibMapping.end()) && (expressionName != modelData->GetNeutralName()))
        {

            int dnaCalibId = it->second.first;
            int dnaCalibPhase = it->second.second;

            auto jdIt = jointDeltasForDnaCalib.find(expressionName);
            if (jdIt != jointDeltasForDnaCalib.end())
            {
                dnaCalibRig->setJointsDelta((uint16_t)dnaCalibId, (uint16_t)dnaCalibPhase, dnac2::ConstArrayView<float>(jdIt->second));
            }
            else
            {
                CARBON_CRITICAL("Missing expression in dna calib rig {}.", expressionName);
            }

            auto cbsIt = CBSForDnaCalib.find(expressionName);
            if (cbsIt != CBSForDnaCalib.end())
            {
                for (const auto &cbsTuple : cbsIt->second)
                {
                    const auto &[meshIndex, cbsIndices, deltas] = cbsTuple;
                    dnaCalibRig->setCorrectiveBlendShape((uint16_t)dnaCalibId,
                                                         (uint16_t)dnaCalibPhase,
                                                         (uint16_t)meshIndex,
                                                         dnac2::ConstArrayView<std::uint32_t>(cbsIndices),
                                                         dnac2::ConstArrayView<tdm::fvec3>(deltas));
                }
            }
            else
            {
                CARBON_CRITICAL("Missing expression in dna calib rig {}.", expressionName);
            }
        }
        else
        {
            LOG_INFO("Expressions update in dnaCalib: Expressions {} not found in rig definition", expressionName);
        }
    };


    // expression joint and CBS deltas are calculated starting from the first affected layer to the last. This is because we
    // need to have the corrective expressions calculated for all layers before the current one as we use therm in the calculation
    for (const auto &layer : layersVec)
    {
        const auto &currentLayerExpressions = expressionsHierarchy[layer];

        std::vector<std::string> currentLayerDependentExpressions;

        for (const auto &currentLayerExpression : currentLayerExpressions)
        {
            currentLayerDependentExpressions.push_back(currentLayerExpression.first);
        }

        // AddTaskRangeAndWait splits the range into contiguous per-thread blocks, so a run of
        // refined expressions all lands on one thread while the rest idle. Deal the refined ones
        // out evenly. Expressions within a layer are independent, so their order does not affect
        // the result.
        auto isRefined = [&](const std::string &name)
            {
                const auto rit = perExpressionRefinementSettings.find(name);
                if ((rit != perExpressionRefinementSettings.end()) && rit->second && rit->second->IsForRefinement())
                {
                    return true;
                }
                if (localSculptDeltas.find(name) != localSculptDeltas.end())
                {
                    return true;
                }
                const auto pit = parents.find(name);
                if (pit != parents.end())
                {
                    for (const auto &parentName : pit->second)
                    {
                        if (localSculptDeltas.find(parentName) != localSculptDeltas.end())
                        {
                            return true;
                        }
                    }
                }
                return false;
            };

        std::vector<std::string> refinedExpressions;
        std::vector<std::string> plainExpressions;
        for (const auto &name : currentLayerDependentExpressions)
        {
            (isRefined(name) ? refinedExpressions : plainExpressions).push_back(name);
        }

        if (!refinedExpressions.empty() && !plainExpressions.empty())
        {
            const size_t total = currentLayerDependentExpressions.size();
            std::vector<std::string> balanced;
            balanced.reserve(total);
            size_t ri = 0;
            size_t pi = 0;
            for (size_t i = 0; i < total; ++i)
            {
                const size_t wanted = (refinedExpressions.size() * (i + 1) + total - 1) / total;
                if ((ri < refinedExpressions.size()) && (ri < wanted))
                {
                    balanced.push_back(refinedExpressions[ri++]);
                }
                else if (pi < plainExpressions.size())
                {
                    balanced.push_back(plainExpressions[pi++]);
                }
                else
                {
                    balanced.push_back(refinedExpressions[ri++]);
                }
            }
            currentLayerDependentExpressions = balanced;
        }

        auto calculateJointsDeltasAndCBSForDependent = [&](int start, int end)
        {
            for (int i = start; i < end; ++i)
            {
                calculateJointsDeltasAndCBS(i, currentLayerDependentExpressions, /*useParentSculptDeltas = */ true);
            }
        };

        if (useExternalThreadPool)
        {
            if (threadPool)
            {
                threadPool->AddTaskRangeAndWait((int)currentLayerDependentExpressions.size(), calculateJointsDeltasAndCBSForDependent);
            }
            else
            {
                calculateJointsDeltasAndCBSForDependent(0, (int)currentLayerDependentExpressions.size());
            }
        }
        else
        {
            TITAN_NAMESPACE::TaskThreadPoolUtils::RunTaskRangeAndWait((int)currentLayerDependentExpressions.size(),
                                                                      calculateJointsDeltasAndCBSForDependent);
        }


        auto updateDependentExpressionsDnaCalib = [&](int start, int end)
        {
            for (int j = start; j < end; j++)
            {
                setExpressionToDnaCalibRig(currentLayerDependentExpressions[j]);
            }
        };

        if (useExternalThreadPool)
        {
            if (threadPool)
            {
                threadPool->AddTaskRangeAndWait((int)currentLayerDependentExpressions.size(), updateDependentExpressionsDnaCalib);
            }
            else
            {
                updateDependentExpressionsDnaCalib(0, (int)currentLayerDependentExpressions.size());
            }
        }
        else
        {
            TITAN_NAMESPACE::TaskThreadPoolUtils::RunTaskRangeAndWait((int)currentLayerDependentExpressions.size(),
                                                                      updateDependentExpressionsDnaCalib);
        }

        dnac2::ExpressionCalculationFilter filter;
        filter.setExpressionCalculationType(dnac2::ExpressionCalculationType::Sculpt);
        filter.setMaxPSDLevel((uint16_t)layer);
        dnaCalibRig->calculateExpressions(filter);

        filter.setExpressionCalculationType(dnac2::ExpressionCalculationType::JointAndCBS);
        filter.setMaxPSDLevel((uint16_t)layer);
        dnaCalibRig->calculateExpressions(filter);
    }

    return output;
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)

#endif // TITAN_WITH_AUTORIGGING
