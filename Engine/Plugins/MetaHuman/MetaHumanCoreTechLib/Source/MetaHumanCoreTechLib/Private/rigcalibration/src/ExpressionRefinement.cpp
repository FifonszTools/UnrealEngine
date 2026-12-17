// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if defined(TITAN_WITH_AUTORIGGING) && TITAN_WITH_AUTORIGGING

#include <rigcalibration/ExpressionRefinement.h>
#include <nrr/PatchBlendModel.h>
#include <nrr/VertexWeights.h>
#include <nls/geometry/BarycentricCoordinates.h>
#include <carbon/common/Log.h>
#include <carbon/utils/TaskThreadPoolUtils.h>
#include <carbon/io/Utils.h>
#include <resourceloader/MetaHumanFileResourceLoader.h>

#include "RigCalibrationUtils.h"

#include <algorithm>
#include <numeric>
#include <filesystem>
#include <mutex>
#include <set>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

//! True the first time @p key is passed in this process.
static bool FirstReport(const std::string& key)
{
    static std::mutex mutex;
    static std::set<std::string> reported;
    std::lock_guard<std::mutex> lock(mutex);
    return reported.insert(key).second;
}

//! The old format's closure section in @p file: the bare "Zipper Closure Configuration", as on the main branch. Without it
//! (or without a file) the closure runs on the ZipperClosureParams defaults. The old format does not read a section
//! named for the closure ("Zipper Closure Configuration" followed by @p sectionSuffix, e.g. " Lips Closure"); one
//! that is present is reported once per process and file, so that it is not taken for a setting in effect.
static std::optional<ConfigurationSectionDescription> LegacyZipperClosureSection(const std::string& file, const std::string& sectionSuffix)
{
    if (file.empty())
    {
        return std::nullopt;
    }
    const std::string bareSection = ZipperClosureParams {}.ToConfiguration().Name();
    const std::string namedSection = bareSection + sectionSuffix;
    const JsonElement json = ReadJson(FMetaHumanFileResourceLoader::ReadTextFile(file));
    const bool hasBareSection = json.Contains(bareSection);
    if (json.Contains(namedSection) && FirstReport(file + "|" + namedSection))
    {
        LOG_WARNING("Configuration file {} has \"{}\", which the old refinement format does not read; the closure uses {}. "
                    "Name the section in a \"closures\" entry of the refinement description to use it.",
                    file, namedSection, hasBareSection ? "\"" + bareSection + "\"" : std::string("the default parameters"));
    }
    if (hasBareSection)
    {
        return ConfigurationSectionDescription { file, bareSection };
    }
    return std::nullopt;
}

static bool Contains(const std::vector<std::string>& names, const std::string& name)
{
    return std::find(names.begin(), names.end(), name) != names.end();
}

static void AddUnique(std::vector<std::string>& names, const std::string& name)
{
    if (!Contains(names, name))
    {
        names.push_back(name);
    }
}

//! Vertex list @p key from zippers file @p file, parsing each file once (@p cache).
static std::vector<int> ReadZipperKey(std::map<std::string, std::shared_ptr<const JsonElement>>& cache,
                               const std::string& file,
                               const std::string& key,
                               const std::string& closureName)
{
    auto it = cache.find(file);
    if (it == cache.end())
    {
        it = cache.emplace(file, std::make_shared<const JsonElement>(ReadJson(FMetaHumanFileResourceLoader::ReadTextFile(file)))).first;
    }
    const JsonElement& json = *it->second;
    if (!json.Contains(key))
    {
        CARBON_CRITICAL("Refinement closure '{}': zippers file {} has no key \"{}\".", closureName, file, key);
    }
    std::vector<int> indices;
    for (const auto& item : json[key].Array())
    {
        indices.push_back(item.Get<int>());
    }
    return indices;
}

//! Parameters from a named configuration section (strict: the section must exist), or @p defaults.
//! Keys in @p optionalKeys may be left out of the section without a warning.
template <class Params>
static Params ParamsFromSection(const std::optional<ConfigurationSectionDescription>& section, const Params& defaults,
                                const std::vector<std::string>& optionalKeys = {})
{
    Params params = defaults;
    if (section)
    {
        auto config = params.ToConfiguration();
        LoadConfigurationSection(section->file, section->section, config, optionalKeys);
        params.SetFromConfiguration(config);
    }
    return params;
}

//! Zipper closure parameters from @p section (see ParamsFromSection); sets @p closure's params and whether the
//! section configures lowerZipperMovementPercentage. strainWeight, lowerZipperMovementPercentage and the stability
//! options are optional: configuration files written before they were read leave them out.
static void SetZipperClosureParams(const std::optional<ConfigurationSectionDescription>& section, ClosureDefinition& closure)
{
    closure.params = ZipperClosureParams {};
    closure.configuresLowerZipperMovementPercentage = false;
    if (section)
    {
        auto config = closure.params.ToConfiguration();
        const std::vector<std::string> unspecified =
            LoadConfigurationSection(section->file,
                                     section->section,
                                     config,
                                     { "strainWeight", "lowerZipperMovementPercentage", "interpolateTargetLine", "penetrationRamp", "tangentWeight" });
        closure.params.SetFromConfiguration(config);
        closure.configuresLowerZipperMovementPercentage = !Contains(unspecified, "lowerZipperMovementPercentage");
    }
}

//! Warns about expressions whose closures share vertices: the later closure starts from the earlier one's
//! result, so the order of the closures list matters for them.
static void WarnAboutOverlappingClosures(const std::vector<ClosureDefinition>& closures,
                                  const std::map<std::string, std::shared_ptr<ExpressionRefinementSettings>>& expressionSettings)
{
    std::map<std::string, std::set<int>> verticesPerClosure;
    for (const auto& closure : closures)
    {
        auto& vertices = verticesPerClosure[closure.name];
        for (const auto& zipper : closure.zippers)
        {
            vertices.insert(zipper.lower.begin(), zipper.lower.end());
            vertices.insert(zipper.upper.begin(), zipper.upper.end());
        }
    }
    std::set<std::pair<std::string, std::string>> reported;
    for (const auto& [expressionName, settings] : expressionSettings)
    {
        for (size_t i = 0; i < settings->closures.size(); ++i)
        {
            for (size_t j = i + 1; j < settings->closures.size(); ++j)
            {
                const auto a = verticesPerClosure.find(settings->closures[i]);
                const auto b = verticesPerClosure.find(settings->closures[j]);
                if (a == verticesPerClosure.end() || b == verticesPerClosure.end())
                {
                    continue;
                }
                const bool shared = std::any_of(a->second.begin(), a->second.end(), [&](int v) { return b->second.count(v) > 0; });
                if (shared && reported.insert({ a->first, b->first }).second)
                {
                    LOG_WARNING("Refinement closures '{}' and '{}' share vertices and are both applied to '{}' (and possibly others); "
                                "the later one in the closures list starts from the earlier one's result.",
                                a->first, b->first, expressionName);
                }
            }
        }
    }
}

//! The first of @p closures (template order) that is in @p applied, or nullptr.
static const ClosureDefinition* FirstAppliedClosure(const std::vector<ClosureDefinition>& closures, const std::vector<std::string>& applied)
{
    for (const auto& closure : closures)
    {
        if (Contains(applied, closure.name))
        {
            return &closure;
        }
    }
    return nullptr;
}

//! A joint refit re-closes from rig-evaluated vertices, which undoes every closure applied before it, so only
//! the first of the closures applied to an expression (@p applied, run in template order) may refit.
//! @p refitIterations gives a closure's refits with any runtime override applied.
template <class RefitIterations>
static void CheckRefitOrder(const std::vector<ClosureDefinition>& closures,
                     const std::vector<std::string>& applied,
                     const std::string& expressionName,
                     RefitIterations&& refitIterations)
{
    const ClosureDefinition* first = FirstAppliedClosure(closures, applied);
    for (const auto& closure : closures)
    {
        if (&closure == first || !Contains(applied, closure.name))
        {
            continue;
        }
        if (refitIterations(closure) > 0)
        {
            CARBON_CRITICAL("Refinement closure '{}' refits joints (joint_fitting_iterations, a runtime override or a caller default) but runs after '{}' "
                            "on {}; the refit would undo '{}'. Move '{}' first in the closures list, or set its refits to 0 "
                            "(\"joint_fitting_iterations\": 0 in its closure entry, or the zipper_{}_jointFittingIterations parameter).",
                            closure.name, first->name, expressionName, first->name, closure.name, closure.name);
        }
    }
}

//! Refits after @p closure, with a runtime override from @p closureOverrides replacing the configured count.
static int RefitIterations(const ClosureDefinition& closure, const ClosureOverrides& closureOverrides)
{
    const auto overrideIt = closureOverrides.find(closure.name);
    if (overrideIt != closureOverrides.end() && overrideIt->second.jointFittingIterations)
    {
        return *overrideIt->second.jointFittingIterations;
    }
    return closure.jointFittingIterations;
}

JointFittingDescription JointFittingFor(const ExpressionRefinementTemplate& refinementTemplate,
                                        const std::vector<std::string>& appliedClosures,
                                        const std::string& expressionName)
{
    JointFittingDescription result = refinementTemplate.jointFitting;
    // The closure that set each field, so that a second closure setting it differently can be named.
    std::map<std::string, std::string> setBy;
    auto apply = [&](auto& field, const auto& closureField, const char* key, const std::string& closureName)
        {
            if (!closureField)
            {
                return;
            }
            const auto it = setBy.find(key);
            if (it != setBy.end() && *field != *closureField)
            {
                CARBON_CRITICAL("Refinement closures '{}' and '{}' are both applied to '{}' and set joint_fitting \"{}\" differently.",
                                it->second, closureName, expressionName, key);
            }
            field = closureField;
            setBy[key] = closureName;
        };
    for (const auto& closure : refinementTemplate.closures)
    {
        if (!Contains(appliedClosures, closure.name))
        {
            continue;
        }
        const auto& jointFitting = closure.jointFitting;
        apply(result.fixRotation, jointFitting.fixRotation, "fix_rotation", closure.name);
        apply(result.fixTranslation, jointFitting.fixTranslation, "fix_translation", closure.name);
        apply(result.rotationRegularization, jointFitting.rotationRegularization, "rotation_regularization", closure.name);
        apply(result.translationRegularization, jointFitting.translationRegularization, "translation_regularization", closure.name);
        apply(result.iterations, jointFitting.iterations, "iterations", closure.name);
        apply(result.strainWeight, jointFitting.strainWeight, "strain_weight", closure.name);
        apply(result.bendingWeight, jointFitting.bendingWeight, "bending_weight", closure.name);
    }
    return result;
}

void CheckClosureRefitOrder(const ExpressionRefinementTemplate& refinementTemplate,
                            const std::map<std::string, std::shared_ptr<ExpressionRefinementSettings>>& expressionSettings,
                            const ClosureOverrides& closureOverrides)
{
    for (const auto& [expressionName, settings] : expressionSettings)
    {
        if (settings)
        {
            CheckRefitOrder(refinementTemplate.closures, settings->closures, expressionName,
                            [&](const ClosureDefinition& closure) { return RefitIterations(closure, closureOverrides); });
        }
    }
}

ClosureOverrides ClosureDefaultsFor(const ExpressionRefinementTemplate& refinementTemplate, const ClosureOverrides& defaults)
{
    ClosureOverrides result;
    for (const auto& closure : refinementTemplate.closures)
    {
        const auto it = defaults.find(closure.name);
        if (it == defaults.end())
        {
            continue;
        }
        ClosureOverride value;
        if (!closure.configuresLowerZipperMovementPercentage)
        {
            value.lowerZipperMovementPercentage = it->second.lowerZipperMovementPercentage;
        }
        else if (it->second.lowerZipperMovementPercentage && *it->second.lowerZipperMovementPercentage != closure.params.lowerZipperMovementPercentage)
        {
            LOG_INFO("Refinement closure '{}': the configured lowerZipperMovementPercentage {} is used instead of the caller default {}.",
                     closure.name, closure.params.lowerZipperMovementPercentage, *it->second.lowerZipperMovementPercentage);
        }
        if (!closure.configuresJointFittingIterations)
        {
            value.jointFittingIterations = it->second.jointFittingIterations;
        }
        else if (it->second.jointFittingIterations && *it->second.jointFittingIterations != closure.jointFittingIterations)
        {
            LOG_INFO("Refinement closure '{}': the configured joint_fitting_iterations {} is used instead of the caller default {}.",
                     closure.name, closure.jointFittingIterations, *it->second.jointFittingIterations);
        }
        if (value.lowerZipperMovementPercentage || value.jointFittingIterations)
        {
            result[closure.name] = value;
        }
    }
    return result;
}

//! Checks every zipper line of the @p closures named in @p applied against the head mesh. Closures nothing applies are
//! not checked: their zippers have no effect.
static void ValidateClosures(const std::vector<ClosureDefinition>& closures, const std::set<std::string>& applied, int numHeadVertices)
{
    for (const auto& closure : closures)
    {
        if (applied.count(closure.name) == 0)
        {
            continue;
        }
        for (const auto& zipper : closure.zippers)
        {
            for (const auto* line : { &zipper.lower, &zipper.upper })
            {
                if ((int)line->size() < 2)
                {
                    CARBON_CRITICAL("Refinement closure '{}', zipper '{}': a zipper line needs at least 2 vertices, got {}.",
                                    closure.name, zipper.name, (int)line->size());
                }
                for (const int index : *line)
                {
                    if (index < 0 || index >= numHeadVertices)
                    {
                        CARBON_CRITICAL("Refinement closure '{}', zipper '{}': vertex index {} is outside the head mesh ({} vertices).",
                                        closure.name, zipper.name, index, numHeadVertices);
                    }
                }
            }
        }
    }
}

void LoadExpressionDependenciesFromJson(const std::string& jsonFilename,
                                        std::vector<std::string>& lipsClosureExpressions,
                                        std::vector<std::string>& eyeClosureExpressions,
                                        std::vector<std::string>& collisionExpressions,
                                        std::vector<std::string>& templateExpressions)
{
    if (jsonFilename.empty())
    {
        CARBON_CRITICAL("Missing file {}. Check your database.", jsonFilename);
    }

    lipsClosureExpressions.clear();
    eyeClosureExpressions.clear();
    collisionExpressions.clear();
    templateExpressions.clear();

    std::string jsonFile = FMetaHumanFileResourceLoader::ReadTextFile(jsonFilename);
    const TITAN_NAMESPACE::JsonElement j = TITAN_NAMESPACE::ReadJson(jsonFile);

    if (j.Contains("Collision_expressions"))
    {
        for (const auto& exprName : j["Collision_expressions"].Array())
        {
            auto expressionName = exprName.Get<std::string>();
            collisionExpressions.push_back(expressionName);
        }
    }

    if (j.Contains("Template_expressions"))
    {
        for (const auto& exprName : j["Template_expressions"].Array())
        {
            auto expressionName = exprName.Get<std::string>();
            templateExpressions.push_back(expressionName);
        }
    }

    if (j.Contains("EyeClosure_expressions"))
    {
        for (const auto& exprName : j["EyeClosure_expressions"].Array())
        {
            auto expressionName = exprName.Get<std::string>();
            eyeClosureExpressions.push_back(expressionName);
        }
    }

    if (j.Contains("LipsClosure_expressions"))
    {
        for (const auto& exprName : j["LipsClosure_expressions"].Array())
        {
            auto expressionName = exprName.Get<std::string>();
            lipsClosureExpressions.push_back(expressionName);
        }
    }

    return;
}

std::vector<std::string> JointsToOptimize(const Eigen::Matrix3Xf& sourceGeo, const Eigen::Matrix3Xf& targetGeo, const RigGeometry<float>& rigGeometry)
{
    std::vector<std::string> output;
    auto deltaGeo = targetGeo - sourceGeo;

    Eigen::MatrixXf skinningMatrix = rigGeometry.VertexInfluenceWeights(rigGeometry.GetMeshName(0)).toDense();
    float threshold = 0.005f;

    for (int i = 0; i < (int)deltaGeo.cols(); i++)
    {
        if (deltaGeo.col(i).norm() > threshold)
        {
            Eigen::VectorXf influencesForVertex = skinningMatrix.row(i);
            for (int j = 0; j < (int)influencesForVertex.size(); ++j)
            {
                if (influencesForVertex[j] > 0.1f)
                {
                    auto jointName = rigGeometry.GetJointRig().GetJointNames()[j];
                    output.push_back(jointName);
                }
            }
        }
    }
    std::sort(output.begin(), output.end());
    auto it = std::unique(output.begin(), output.end());
    output.erase(it, output.end());

    return output;
}

//! Remove joints the caller has already fixed from a candidate optimisation set.
//!
//! A joint named in @p fixedJointNames must not be optimised: the caller has declared it held, and
//! optimising it moves geometry the caller expects to stay put.
//!
//! This exists as one function because the filter is needed at all three JointsToOptimize call sites
//! in Refine(), and it was previously an eleven-line loop copy-pasted at two of them and simply
//! missing at the third - the one inside the additional-lips-closer block, where fixedJointNames is
//! in scope and populated. Three copies of a filter is three chances for them to disagree, which is
//! the same reasoning that replaced three proxy tests with one in the corrective fit
//! (design-rig-calibration-corrective.md 24.5).
inline std::vector<std::string> ExcludeFixedJoints(const std::vector<std::string>& candidates,
                                                   const std::vector<std::string>& fixedJointNames)
{
    std::vector<std::string> output;
    output.reserve(candidates.size());
    for (const auto& candidate : candidates)
    {
        if (std::find(fixedJointNames.begin(), fixedJointNames.end(), candidate) == fixedJointNames.end())
        {
            output.push_back(candidate);
        }
    }

    return output;
}

std::vector<std::string> JointsToFix(const std::vector<std::string>& jointsToOptimize, const RigGeometry<float>& rigGeometry)
{
    std::vector<std::string> output;

    auto allJoints = rigGeometry.GetJointRig().GetJointNames();

    for (const auto& name : allJoints)
    {
        auto it = std::find(jointsToOptimize.begin(), jointsToOptimize.end(), name);
        if (it == jointsToOptimize.end())
        {
            output.push_back(name);
        }
    }
    return output;
}

Eigen::VectorXf OptimizeJoints(const Eigen::Matrix<float, 3, -1>& target,
                               const Eigen::VectorXf& sourceJointDeltas,
                               const std::vector<std::string>& fixedJointNames,
                               const std::shared_ptr<RigGeometry<float>>& rigGeometry,
                               RigGeometry<float>::State &currentRigState,
                               const Eigen::VectorXf &fittingMask,
                               const bool fixRotation = true,
                               const JointFittingDescription *jointFittingConfig = nullptr)
{
    JointRigFitting<float> jointFitting;
    JointsFittingParams localParams;
    std::vector<int> fixedJointIndices;
    for (auto jointName : fixedJointNames)
    {
        fixedJointIndices.push_back(rigGeometry->GetJointRig().GetJointIndex(jointName));
        localParams.m_individualJointDegreesOfFreedom[jointName] = std::pair<int, int>(false, false);
    }

    if (sourceJointDeltas.size() > 0)
    {
        auto sourceRigState = rigGeometry->EvaluateWithPerMeshBlendshapes(DiffDataAffine<float, 3, 3> {},
                                                                          DiffData<float>(sourceJointDeltas),
                                                                          std::vector<DiffDataMatrix<float, 3, -1>>(),
                                                                          std::vector<int> { 0 });

        for (int i = 0; i < (int)fixedJointIndices.size(); ++i)
        {
            currentRigState.SetLocalMatrix(fixedJointIndices[i],
                                           sourceRigState.GetLocalMatrix(fixedJointIndices[i]));
        }
    }

    localParams.m_fixRotation = fixRotation;
    if (jointFittingConfig)
    {
        // Configured values replace the defaults (and the caller's rotation choice) field by field.
        if (jointFittingConfig->fixRotation) { localParams.m_fixRotation = *jointFittingConfig->fixRotation; }
        if (jointFittingConfig->fixTranslation) { localParams.m_fixTranslation = *jointFittingConfig->fixTranslation; }
        if (jointFittingConfig->rotationRegularization) { localParams.m_rotationRegularization = *jointFittingConfig->rotationRegularization; }
        if (jointFittingConfig->translationRegularization) { localParams.m_translationRegularization = *jointFittingConfig->translationRegularization; }
        if (jointFittingConfig->iterations) { localParams.m_numIterations = *jointFittingConfig->iterations; }
        if (jointFittingConfig->strainWeight) { localParams.m_strainWeight = *jointFittingConfig->strainWeight; }
        if (jointFittingConfig->bendingWeight) { localParams.m_bendingWeight = *jointFittingConfig->bendingWeight; }
    }
    jointFitting.Setup(rigGeometry, currentRigState);
    Eigen::VectorXf jointDeltas = jointFitting.Optimize(target,
                                                        fittingMask,
                                                        localParams,
                                                        /*dofPerJoint=*/9);
    return jointDeltas;
}

Eigen::Matrix3Xf ApplyDeltaTransfer(const Eigen::Matrix3Xf& baseDeltas, const Mesh<float>& baseMesh, const std::vector<int>& triangleIndices,
                                    const std::vector<std::vector<float>>& barycentric)
{
    Eigen::Matrix<float, 3, -1> outputDeltas = Eigen::Matrix<float, 3, -1>::Zero(3,
                                                                                 triangleIndices.size());
    for (int i = 0; i < (int)triangleIndices.size(); ++i)
    {
        if ((int)barycentric[i].size() != 3)
        {
            CARBON_CRITICAL("Barycentric coordinate must have 3 dimensions.");
        }

        Eigen::Matrix<float, 3, -1> vertices = Eigen::Matrix<float, 3, -1>(3, 3);
        BarycentricCoordinates<float> bcOut(Eigen::Vector3i(0, 1, 2), Eigen::Vector3f(barycentric[i][0], barycentric[i][1], barycentric[i][2]));

        vertices.col(0) = baseDeltas.col(baseMesh.Triangles()(0, triangleIndices[i]));
                                         vertices.col(1) = baseDeltas.col(baseMesh.Triangles()(1, triangleIndices[i]));
                                                                          vertices.col(2) = baseDeltas.col(baseMesh.Triangles()(2, triangleIndices[i]));
                                                                                                           outputDeltas.col(i) = bcOut.template Evaluate<3>(
            vertices);
    }

    return outputDeltas;
}

const std::pair<std::shared_ptr<ExpressionRefinementTemplate>, std::map<std::string, std::shared_ptr<ExpressionRefinementSettings>>> ExpressionRefinementData::Load(
    const ExpressionRefinementDataDescription& refinementDataDescription)
{
    std::shared_ptr<ExpressionRefinementTemplate> expressionRefinementTemplate = std::make_shared<ExpressionRefinementTemplate>();
    std::map<std::string, std::shared_ptr<ExpressionRefinementSettings>> expressionSettings;

    const auto& newClosures = refinementDataDescription.GetClosures();
    const auto& newCollisions = refinementDataDescription.GetCollisions();
    const auto& newTemplateConstraints = refinementDataDescription.GetTemplateConstraints();

    // Old-format membership, needed for every list the description does not give in the new format.
    std::vector<std::string> lipsClosureExpressions;
    std::vector<std::string> eyeClosureExpressions;
    std::vector<std::string> collisionExpressions;
    std::vector<std::string> templateExpressions;
    if (!(newClosures && newCollisions && newTemplateConstraints))
    {
        LoadExpressionDependenciesFromJson(refinementDataDescription.GetExpressionDependencyConfigPath(),
                                           lipsClosureExpressions,
                                           eyeClosureExpressions,
                                           collisionExpressions,
                                           templateExpressions);
    }

    const auto fixedJoints = refinementDataDescription.GetFixedJoints();

    expressionRefinementTemplate->ignoreBlendshapes = refinementDataDescription.GetIgnoreBlendshapes();
    expressionRefinementTemplate->jointFitting = refinementDataDescription.GetJointFitting();

    auto settingsFor = [&](const std::string& expressionName) -> ExpressionRefinementSettings&
        {
            auto& settings = expressionSettings[expressionName];
            if (!settings)
            {
                settings = std::make_shared<ExpressionRefinementSettings>();
                const auto fixedJointsIt = fixedJoints.find(expressionName);
                if (fixedJointsIt != fixedJoints.end())
                {
                    settings->fixedJoints = fixedJointsIt->second;
                }
            }
            return *settings;
        };

    if (newClosures)
    {
        std::map<std::string, std::shared_ptr<const JsonElement>> zipperFiles;
        for (const auto& closureDescription : *newClosures)
        {
            for (const auto& existing : expressionRefinementTemplate->closures)
            {
                if (existing.name == closureDescription.name)
                {
                    CARBON_CRITICAL("Refinement closure name '{}' is used more than once.", closureDescription.name);
                }
            }
            ClosureDefinition closure;
            closure.name = closureDescription.name;
            SetZipperClosureParams(closureDescription.configuration, closure);
            closure.jointFittingIterations = closureDescription.jointFittingIterations.value_or(0);
            closure.jointFitting = closureDescription.jointFitting;
            closure.configuresJointFittingIterations = closureDescription.jointFittingIterations.has_value();
            for (const auto& zipperDescription : closureDescription.zippers)
            {
                for (const auto& existing : closure.zippers)
                {
                    if (existing.name == zipperDescription.name)
                    {
                        CARBON_CRITICAL("Refinement closure '{}': zipper name '{}' is used more than once.", closure.name, zipperDescription.name);
                    }
                }
                closure.zippers.push_back({ zipperDescription.name,
                                            ReadZipperKey(zipperFiles, closureDescription.zippersFile, zipperDescription.lowerKey, closure.name),
                                            ReadZipperKey(zipperFiles, closureDescription.zippersFile, zipperDescription.upperKey, closure.name) });
            }
            expressionRefinementTemplate->closures.push_back(closure);
            for (const auto& expressionName : closureDescription.expressions)
            {
                AddUnique(settingsFor(expressionName).closures, closure.name);
            }
        }

        for (const auto& [expressionName, settings] : expressionSettings)
        {
            CheckRefitOrder(expressionRefinementTemplate->closures, settings->closures, expressionName,
                            [](const ClosureDefinition& closure) { return closure.jointFittingIterations; });
            // fails here, at load, when two closures of the expression set a joint_fitting field differently
            JointFittingFor(*expressionRefinementTemplate, settings->closures, expressionName);
        }
    }
    else
    {
        // The old format has two fixed closures: "lips", then "eyes" (both eyes in one solve, right first).
        const std::string& zippersFile = refinementDataDescription.GetEyeLipsClosureConfigPath();
        auto legacyClosure = [](const std::string& name, std::vector<ZipperDefinition> zippers, const std::string& configurationFile,
                                const std::string& sectionSuffix)
            {
                const auto section = LegacyZipperClosureSection(configurationFile, sectionSuffix);
                ClosureDefinition closure;
                closure.name = name;
                closure.zippers = std::move(zippers);
                SetZipperClosureParams(section, closure);
                return closure;
            };
        expressionRefinementTemplate->closures = {
            legacyClosure("lips",
                          { { "lips_zipper",
                              ReadZipperFromJson(zippersFile, "lip_lower_zipper_indices"),
                              ReadZipperFromJson(zippersFile, "lip_upper_zipper_indices") } },
                          refinementDataDescription.GetLipsClosureConfigurationFile(), " Lips Closure"),
            legacyClosure("eyes",
                          { { "right_eye_zipper",
                              ReadZipperFromJson(zippersFile, "right_eye_lower_zipper_indices"),
                              ReadZipperFromJson(zippersFile, "right_eye_upper_zipper_indices") },
                            { "left_eye_zipper",
                              ReadZipperFromJson(zippersFile, "left_eye_lower_zipper_indices"),
                              ReadZipperFromJson(zippersFile, "left_eye_upper_zipper_indices") } },
                          refinementDataDescription.GetEyeClosureConfigurationFile(), " Eye Closure")
        };
        for (const auto& expressionName : lipsClosureExpressions)
        {
            AddUnique(settingsFor(expressionName).closures, "lips");
        }
        for (const auto& expressionName : eyeClosureExpressions)
        {
            AddUnique(settingsFor(expressionName).closures, "eyes");
        }
    }

    if (newCollisions)
    {
        std::set<std::string> collisionNames;
        for (const auto& collisionDescription : *newCollisions)
        {
            if (!collisionNames.insert(collisionDescription.name).second)
            {
                CARBON_CRITICAL("Refinement collision name '{}' is used more than once.", collisionDescription.name);
            }
            for (const auto& expressionName : collisionDescription.expressions)
            {
                AddUnique(settingsFor(expressionName).collisions, collisionDescription.name);
            }
        }
    }
    else
    {
        // The old format has one collision set, "collision".
        for (const auto& expressionName : collisionExpressions)
        {
            AddUnique(settingsFor(expressionName).collisions, "collision");
        }
    }

    const auto& templateMembers = newTemplateConstraints ? newTemplateConstraints->expressions : templateExpressions;
    for (const auto& expressionName : templateMembers)
    {
        settingsFor(expressionName).applyTemplateConstraints = true;
    }

    // add expressions that only have the fixed joints
    for (const auto& pair : fixedJoints)
    {
        settingsFor(pair.first);
    }

    for (auto& [expressionName, settings] : expressionSettings)
    {
        settings->SyncDeprecatedFlags();
    }

    WarnAboutOverlappingClosures(expressionRefinementTemplate->closures, expressionSettings);

    std::vector<CollisionMetadata> collisionPairs;

    const auto& [x, y, z] = refinementDataDescription.GetUpVector();
    expressionRefinementTemplate->upVector = Eigen::Vector3f(x, y, z);

    if (!refinementDataDescription.GetTemplateDnaPath().empty())
    {
        auto inputDnaStream = FMetaHumanFileResourceLoader::GetBoundedIOStreamFromFile(refinementDataDescription.GetTemplateDnaPath());
        if (!inputDnaStream)
        {
            CARBON_CRITICAL("failed to open refinement template DNA {}", refinementDataDescription.GetTemplateDnaPath());
        }

        pma::ScopedPtr<dna::BinaryStreamReader> dnaReader = pma::makeScoped<dna::BinaryStreamReader>(inputDnaStream.get(), (dna::DataLayer::All));
        dnaReader->read();
        // a truncated resource or an LFS pointer opens fine and reads as nothing
        if (!dna::Status::isOk())
        {
            CARBON_CRITICAL("failed to read refinement template DNA {}: {}", refinementDataDescription.GetTemplateDnaPath(), dna::Status::get().message);
        }

        auto dnaMeshIdByName = [&](const std::string& meshName)
            {
                for (int m = 0; m < (int)dnaReader->getMeshCount(); ++m)
                {
                    const std::string dnaMeshName = static_cast<std::string>(dnaReader->getMeshName((uint16_t)m));
                    if (dnaMeshName == meshName)
                    {
                        return m;
                    }
                }
                return -1;
            };


        expressionRefinementTemplate->templateDnaRigGeometry = std::make_shared<RigGeometry<float>>();
        expressionRefinementTemplate->templateDnaRigGeometry->Init(dnaReader.get());
        std::set<std::string> appliedClosures;
        for (const auto& [expressionName, settings] : expressionSettings)
        {
            appliedClosures.insert(settings->closures.begin(), settings->closures.end());
        }
        ValidateClosures(expressionRefinementTemplate->closures, appliedClosures,
                         expressionRefinementTemplate->templateDnaRigGeometry->GetMesh(0).NumVertices());

        std::map<std::string, std::map<std::string, VertexWeights<float>>> masksPerMesh;
        const auto refMasks = refinementDataDescription.GetRefinementMasks();

        for (const auto& [meshName, maskPath] : refMasks)
        {
            // the mesh is looked up only for masks that exist, as before
            auto numVertices = [&]() {
                const int meshIndex = dnaMeshIdByName(meshName);
                if (meshIndex < 0)
                {
                    CARBON_CRITICAL("refinement masks {} are for mesh {}, which the refinement template DNA does not have", maskPath, meshName);
                }
                return (int)dnaReader->getVertexPositionCount((uint16_t)meshIndex);
            };
            if (std::filesystem::is_directory(maskPath))
            {
                // csv masks
                masksPerMesh[meshName] = VertexWeights<float>::LoadAllVertexWeights(maskPath, numVertices());
            }
            else if (FMetaHumanFileResourceLoader::ResourceExists(maskPath))
            {
                masksPerMesh[meshName] = VertexWeights<float>::LoadAllVertexWeights(ReadJson(FMetaHumanFileResourceLoader::ReadTextFile(maskPath)), numVertices());
            }
            else
            {
                // e.g. a directory of csv masks in a UE pak, which the resource loader cannot list
                LOG_WARNING("refinement masks {} of mesh {} do not exist; the mesh is refined without them", maskPath, meshName);
            }
        }

        expressionRefinementTemplate->collisionWeights = masksPerMesh;
        expressionRefinementTemplate->templateWeights = masksPerMesh;

        const auto &[joMaskName, joMeshName] = refinementDataDescription.GetJointOptimizationMaskAndMeshName();
        auto joMeshNameIt = masksPerMesh.find(joMeshName);
        if (joMeshNameIt != masksPerMesh.end())
        {
            auto joMaskNameIt = masksPerMesh.at(joMeshName).find(joMaskName);
            if (joMaskNameIt != masksPerMesh.at(joMeshName).end())
            {
                expressionRefinementTemplate->jointOptimizationWeights = masksPerMesh[joMeshName][joMaskName].Weights();
            }
        }

        if (expressionRefinementTemplate->jointOptimizationWeights.size() == 0)
        {
            expressionRefinementTemplate->jointOptimizationWeights = Eigen::VectorXf::Ones(dnaReader->getVertexPositionCount((uint16_t)dnaMeshIdByName(joMeshName)));
        }

        const auto& loadedCollisionData = refinementDataDescription.GetCollisionData();
        if (loadedCollisionData.empty())
        {
            collisionPairs = CollisionMetadata::DefaultCollisionMetadata();
        }
        else
        {
            std::vector<CollisionMetadata> refinementCollisionData;
            for (const auto& [srcMeshName, tgtMeshName, srcMaskName, tgtMaskName, isSelf] : loadedCollisionData)
            {
                refinementCollisionData.push_back({ srcMeshName,
                                                    tgtMeshName,
                                                    srcMaskName,
                                                    tgtMaskName,
                                                    isSelf ? CollisionType::SELF : CollisionType::STATIC });
            }
            collisionPairs = refinementCollisionData;
        }

        const auto& loadedTemplateData = refinementDataDescription.GetTemplateData();
        if (!loadedTemplateData.empty())
        {
            std::vector<TemplateConstraintsMetadata> templateMetadata;
            for (const auto& [srcMeshName, tgtMeshName, srcMaskName, tgtMaskName] : loadedTemplateData)
            {
                templateMetadata.push_back({ srcMeshName,
                                             tgtMeshName,
                                             srcMaskName,
                                             tgtMaskName });
            }

            expressionRefinementTemplate->templateData = templateMetadata;
        }
    }

    if (newCollisions)
    {
        const std::string headMeshName = expressionRefinementTemplate->templateDnaRigGeometry
                                             ? expressionRefinementTemplate->templateDnaRigGeometry->GetMeshName(0)
                                             : std::string {};
        for (const auto& collisionDescription : *newCollisions)
        {
            CollisionDefinition collision { collisionDescription.name, {}, std::nullopt };
            for (const auto& [srcMeshName, tgtMeshName, srcMaskName, tgtMaskName, isSelf] : collisionDescription.pairs)
            {
                // CollisionRemover deforms the head only, so every pair has to start from it.
                if (!headMeshName.empty() && srcMeshName != headMeshName)
                {
                    CARBON_CRITICAL("Refinement collision '{}': pair source mesh '{}' is not the head mesh '{}'.",
                                    collision.name, srcMeshName, headMeshName);
                }
                collision.pairs.push_back({ srcMeshName, tgtMeshName, srcMaskName, tgtMaskName, isSelf ? CollisionType::SELF : CollisionType::STATIC });
            }
            if (collisionDescription.configuration)
            {
                // the stability options are optional, configurations without them keep the original behaviour
                collision.params = ParamsFromSection(collisionDescription.configuration,
                                                     CollisionRemoverParams<float> {},
                                                     { "disjointSelfCollisionMasks", "fixedCollisionSets" });
            }
            expressionRefinementTemplate->collisions.push_back(collision);
        }
    }
    else
    {
        CollisionDefinition collision { "collision", collisionPairs, std::nullopt };
        if (!refinementDataDescription.GetCollisionConfigurationFile().empty())
        {
            const auto &file = refinementDataDescription.GetCollisionConfigurationFile();
            CollisionRemoverParams<float> collisionParams;
            auto currentCollisionConfig = collisionParams.ToConfiguration();
            // as in the new format, configurations without the stability options keep the original behaviour
            LoadConfiguration(file, std::string {}, currentCollisionConfig, { "disjointSelfCollisionMasks", "fixedCollisionSets" });
            collisionParams.SetFromConfiguration(currentCollisionConfig);
            collision.params = collisionParams;
        }
        expressionRefinementTemplate->collisions = { collision };
    }

    if (newTemplateConstraints)
    {
        if (newTemplateConstraints->configuration)
        {
            expressionRefinementTemplate->templateParams = ParamsFromSection(newTemplateConstraints->configuration, TemplateConstraintsParams<float> {});
        }
    }
    else if (!refinementDataDescription.GetTemplateConfigurationFile().empty())
    {
        const auto &file = refinementDataDescription.GetTemplateConfigurationFile();
        TemplateConstraintsParams<float> templateParams;
        auto currentTemplateConfig = templateParams.ToConfiguration();
        LoadConfiguration(file, std::string {}, currentTemplateConfig);
        templateParams.SetFromConfiguration(currentTemplateConfig);
        expressionRefinementTemplate->templateParams = templateParams;
    }

    return std::make_pair(expressionRefinementTemplate, expressionSettings);
}

void ExpressionRefinement::Refine(const std::shared_ptr<RigGeometry<float>>& rigGeometry,
                                  const std::pair<std::vector<std::string>, Eigen::VectorXf>& sourceJointsInput,
                                  const std::shared_ptr<ExpressionRefinementSettings>& settings,
                                  const std::shared_ptr<ExpressionRefinementTemplate>& templateData,
                                  Eigen::VectorXf& jointDeltas,
                                  std::map<std::string, Eigen::Matrix3Xf>& blendshapeDeltas,
                                  std::map<std::string, Eigen::Matrix<float, 3, -1>> &sculptDeltas,
                                  const Eigen::VectorXf *sculptDeltaMask,
                                  const int additionaLipsCloserJointsFittingIterations,
                                  const bool fixRotationForJointsFitting)
{
    // Like the deprecated calibration forwarder: the count is a default that a configured value replaces.
    ClosureOverrides closureDefaults;
    if (additionaLipsCloserJointsFittingIterations > 0)
    {
        closureDefaults["lips"].jointFittingIterations = additionaLipsCloserJointsFittingIterations;
    }
    if (!templateData)
    {
        CARBON_CRITICAL("ExpressionRefinement::Refine needs refinement template data.");
    }
    const ClosureOverrides closureOverrides = ClosureDefaultsFor(*templateData, closureDefaults);
    Refine(rigGeometry, sourceJointsInput, settings, templateData, jointDeltas, blendshapeDeltas, sculptDeltas, closureOverrides,
           sculptDeltaMask, fixRotationForJointsFitting);
}

void ExpressionRefinement::Refine(const std::shared_ptr<RigGeometry<float>>& rigGeometry,
                                  const std::pair<std::vector<std::string>, Eigen::VectorXf>& sourceJointsInput,
                                  const std::shared_ptr<ExpressionRefinementSettings>& settings,
                                  const std::shared_ptr<ExpressionRefinementTemplate>& templateData,
                                  Eigen::VectorXf& jointDeltas,
                                  std::map<std::string, Eigen::Matrix3Xf>& blendshapeDeltas,
                                  std::map<std::string, Eigen::Matrix<float, 3, -1>> &sculptDeltas,
                                  const ClosureOverrides& closureOverrides,
                                  const Eigen::VectorXf *sculptDeltaMask,
                                  const bool fixRotationForJointsFitting)
{
    if (!settings || !templateData)
    {
        CARBON_CRITICAL("ExpressionRefinement::Refine needs expression refinement settings and template data.");
    }

    // Calibration checks every expression up front (CheckClosureRefitOrder); this covers direct callers, before any work.
    CheckRefitOrder(templateData->closures, settings->closures, "the expression being refined",
                    [&](const ClosureDefinition& closure) { return RefitIterations(closure, closureOverrides); });
    // Loading checks the zippers against the template DNA; a template built in code reaches this unchecked.
    ValidateClosures(templateData->closures, std::set<std::string>(settings->closures.begin(), settings->closures.end()),
                     rigGeometry->GetMesh(0).NumVertices());

    auto startJointDeltas = jointDeltas;
    auto startBlendshapeDeltas = blendshapeDeltas;

    auto headMesh = rigGeometry->GetMesh(rigGeometry->GetMeshName(0));

    std::vector<DiffDataMatrix<float, 3, -1>> blendshapeDeltasDiff;
    std::vector<int> meshIndices;
    if (!blendshapeDeltas.empty() && !templateData->ignoreBlendshapes)
    {
        auto [indices, bsDiff] = BlendshapeDeltasToDiffDataMat(blendshapeDeltas, rigGeometry);
        blendshapeDeltasDiff = std::move(bsDiff);
        meshIndices = indices;
    }
    else
    {
        const int numMeshes = rigGeometry->NumMeshes();
        meshIndices.resize(numMeshes);
        std::iota(meshIndices.begin(), meshIndices.end(), 0);
    }

    auto rigState = rigGeometry->EvaluateWithPerMeshBlendshapes(DiffDataAffine<float, 3, 3> {},
                                                                DiffData<float>(jointDeltas),
                                                                blendshapeDeltasDiff,
                                                                meshIndices);

    // Target geometry needs to be transformed to model space
    std::map<std::string, Mesh<float>> topologies;
    std::map<std::string, Eigen::Matrix<float, 3, -1>> resultSculpts;
    std::map<std::string, Eigen::Matrix<float, 3, -1>> startSculpts;
    for (int i = 0; i < (int)meshIndices.size(); ++i)
    {
        const auto& meshName = rigGeometry->GetMeshName(meshIndices[i]);
        const Eigen::Matrix3Xf& sculpt = rigState.Vertices()[i].Matrix();

        resultSculpts[meshName] = sculpt;
        startSculpts[meshName] = sculpt;
        topologies[meshName] = rigGeometry->GetMesh(meshName);
    }

    // Sculpt deltas are added before other refinements are going to be done
    if (sculptDeltas.find(rigGeometry->GetMeshName(0)) != sculptDeltas.end())
    {
        // A sculpt delta is a blendshape-space residual: it is added on top of the expression's own
        // blendshape delta. With ignore_blendshapes that base is zero, so the residual lands on the
        // wrong starting shape and the fit silently stops matching the target it was given.
        if (templateData->ignoreBlendshapes)
        {
            CARBON_CRITICAL("Refinement was given sculpt deltas - they come from an exact fit to target - while the "
                            "refinement template sets \"ignore_blendshapes\": true. The two are contradictory: the sculpt "
                            "delta is a blendshape-space residual and ignore_blendshapes zeroes the blendshape base it is "
                            "measured against, so the result would report success without reproducing the target. Set "
                            "\"ignore_blendshapes\": false in the refinement template, or do not request an exact fit.");
        }

        std::vector<DiffDataMatrix<float, 3, -1>> bsDeltas;
        for (int i = 0; i < (int)meshIndices.size(); ++i)
        {
            const auto& meshName = rigGeometry->GetMeshName(meshIndices[i]);

            Eigen::Matrix<float, 3, -1> deltas;
            // blendshapeDeltasDiff is only filled when there were incoming deltas to convert; otherwise
            // meshIndices still spans every mesh in the rig, so it cannot be indexed by i.
            if (templateData->ignoreBlendshapes == false && i < (int)blendshapeDeltasDiff.size())
            {
                deltas = blendshapeDeltasDiff[i].Matrix();
            }
            else
            {
                deltas = Eigen::Matrix3Xf::Zero(startSculpts[meshName].rows(), startSculpts[meshName].cols());
            }

            if (sculptDeltas.find(meshName) != sculptDeltas.end())
            {
                if (sculptDeltaMask != nullptr)
                {
                    const auto &localDeltas = sculptDeltas[meshName];
                    const auto &localMask = *sculptDeltaMask;

                    for (int c = 0; c < (int)localDeltas.cols(); ++c)
                    {
                        deltas.col(c) += localDeltas.col(c) * localMask(c);
                    }
                }
                else
                {
                    deltas += sculptDeltas[meshName];
                }
            }

            bsDeltas.emplace_back(deltas);
        }

        auto rigStateSculptDeltas = rigGeometry->EvaluateWithPerMeshBlendshapes(DiffDataAffine<float, 3, 3> {},
                                                                                DiffData<float>(jointDeltas),
                                                                                bsDeltas,
                                                                                meshIndices);

        for (int i = 0; i < (int)meshIndices.size(); ++i)
        {
            const auto& meshName = rigGeometry->GetMeshName(meshIndices[i]);
            resultSculpts[meshName] = rigStateSculptDeltas.Vertices()[i].Matrix();
        }
    }

    if (templateData->templateDnaRigGeometry && settings->applyTemplateConstraints)
    {
        auto templateRigState = templateData->templateDnaRigGeometry->EvaluateWithPerMeshBlendshapes(DiffDataAffine<float, 3, 3> {},
                                                                                                     DiffData<float>(jointDeltas),
                                                                                                     blendshapeDeltasDiff,
                                                                                                     meshIndices);
        std::map<std::string, Mesh<float>> templateMeshes;
        std::map<std::string, Mesh<float>> currentMeshes;
        for (int i = 0; i < (int)meshIndices.size(); ++i)
        {
            const auto& meshName = templateData->templateDnaRigGeometry->GetMeshName(meshIndices[i]);
            const Eigen::Matrix3Xf& sculpt = templateRigState.Vertices()[i].Matrix();
            auto templateMesh = templateData->templateDnaRigGeometry->GetMesh(meshName);
            templateMesh.SetVertices(sculpt);

            templateMeshes[meshName] = templateMesh;

            auto currentMesh = topologies[meshName];
            currentMesh.SetVertices(resultSculpts[meshName]);
            currentMeshes[meshName] = currentMesh;
        }

        TemplateConstraintsWrapper<float> templateConstraints;
        templateConstraints.Init(currentMeshes, templateMeshes, rigGeometry->GetMeshName(0), templateData->templateData, templateData->templateWeights);
        if (templateData->templateParams)
        {
            resultSculpts[rigGeometry->GetMeshName(0)] = templateConstraints.Evaluate(*templateData->templateParams);
        }
    }

    const std::string headMeshName = rigGeometry->GetMeshName(0);

    // Closures, in template-list order. All of a closure's zippers are solved together.
    auto refitIterations = [&](const ClosureDefinition& closure) { return RefitIterations(closure, closureOverrides); };

    bool closureApplied = false;
    for (const auto& closure : templateData->closures)
    {
        if (!Contains(settings->closures, closure.name))
        {
            continue;
        }
        closureApplied = true;

        ZipperClosureParams closureParams = closure.params;
        const int jointFittingIterations = refitIterations(closure);
        const auto overrideIt = closureOverrides.find(closure.name);
        if (overrideIt != closureOverrides.end() && overrideIt->second.lowerZipperMovementPercentage)
        {
            closureParams.lowerZipperMovementPercentage = *overrideIt->second.lowerZipperMovementPercentage;
        }

        auto closeZippers = [&](const Eigen::Matrix3Xf& vertices)
            {
                ZippperCloser<float> closer;
                closer.Setup(rigGeometry, headMesh, vertices);
                for (const auto& zipper : closure.zippers)
                {
                    closer.AddZippersIndices(zipper.lower, zipper.upper, zipper.name);
                }
                return Eigen::Matrix3Xf(closer.EvaluateClosureGeometry(closureParams, templateData->upVector));
            };

        resultSculpts[headMeshName] = closeZippers(resultSculpts[headMeshName]);

        if (jointFittingIterations > 0)
        {
            auto [fixedJointNames, sourceJointDeltas] = sourceJointsInput;

            // fixedJointNames is taken from sourceJointsInput just above, so without the filter an
            // already-fixed joint could be optimised by the refit iterations below.
            const auto jointsToOptimize =
                ExcludeFixedJoints(JointsToOptimize(startSculpts[headMeshName],
                                                    resultSculpts[headMeshName],
                                                    *rigGeometry),
                                   fixedJointNames);

            if (jointsToOptimize.empty() != true)
            {
                const auto jointsToFix = JointsToFix(jointsToOptimize, *rigGeometry);
                fixedJointNames.insert(fixedJointNames.begin(), jointsToFix.begin(), jointsToFix.end());

                // Mesh indices the state was evaluated with, so that the head is found by index rather than
                // assumed to be the first evaluated mesh.
                RigGeometry<float>::State stateCurrent;
                std::vector<int> stateMeshIndices;
                if (!blendshapeDeltas.empty() && !templateData->ignoreBlendshapes)
                {
                    stateMeshIndices = meshIndices;
                    stateCurrent = rigGeometry->EvaluateWithPerMeshBlendshapes(DiffDataAffine<float, 3, 3> {},
                                                                               DiffData<float>(jointDeltas),
                                                                               blendshapeDeltasDiff,
                                                                               stateMeshIndices);
                }
                else
                {
                    stateMeshIndices = { 0 };
                    stateCurrent = rigGeometry->EvaluateWithPerMeshBlendshapes(DiffDataAffine<float, 3, 3> {},
                                                                               DiffData<float>(jointDeltas),
                                                                               {},
                                                                               stateMeshIndices);
                }

                for (int i = 0; i < jointFittingIterations; ++i)
                {
                    auto jointDeltasCurrent = OptimizeJoints(resultSculpts[headMeshName],
                                                             sourceJointDeltas,
                                                             fixedJointNames,
                                                             rigGeometry,
                                                             stateCurrent,
                                                             templateData->jointOptimizationWeights);

                    if (!blendshapeDeltas.empty() && !templateData->ignoreBlendshapes)
                    {
                        std::map<std::string, Eigen::Matrix<float, 3, -1>> sculpts;
                        sculpts[headMeshName] = resultSculpts[headMeshName];

                        auto newBlendshapeDeltas = CalculateBlendshapesFromSculpt(sculpts, jointDeltasCurrent, rigGeometry.get());

                        auto [indices, bsDiff] = BlendshapeDeltasToDiffDataMat(newBlendshapeDeltas, rigGeometry);

                        stateMeshIndices = indices;
                        stateCurrent = rigGeometry->EvaluateWithPerMeshBlendshapes(DiffDataAffine<float, 3, 3> {},
                                                                                   DiffData<float>(jointDeltasCurrent),
                                                                                   bsDiff,
                                                                                   stateMeshIndices);
                    }
                    else
                    {
                        stateMeshIndices = { 0 };
                        stateCurrent = rigGeometry->EvaluateWithPerMeshBlendshapes(DiffDataAffine<float, 3, 3> {},
                                                                                   DiffData<float>(jointDeltasCurrent),
                                                                                   {},
                                                                                   stateMeshIndices);
                    }

                    const auto headIt = std::find(stateMeshIndices.begin(), stateMeshIndices.end(), 0);
                    if (headIt == stateMeshIndices.end())
                    {
                        CARBON_CRITICAL("Refinement closure '{}': the head mesh is not among the evaluated meshes.", closure.name);
                    }
                    const int headPosition = (int)std::distance(stateMeshIndices.begin(), headIt);
                    resultSculpts[headMeshName] = closeZippers(stateCurrent.Vertices()[headPosition].Matrix());
                }
            }
        }
    }

    // Collision sets, in template-list order. A set without parameters is not solved, but, as on the main branch, it still
    // counts as a refinement for the final joint fit.
    bool collisionApplied = false;
    for (const auto& collision : templateData->collisions)
    {
        if (!Contains(settings->collisions, collision.name))
        {
            continue;
        }
        collisionApplied = true;

        for (const auto& [meshName, resultVertices] : resultSculpts)
        {
            auto it = topologies.find(meshName);
            if (it != topologies.end())
            {
                it->second.SetVertices(resultVertices);
            }
        }

        CollisionRemover<float> collisionRemover;
        collisionRemover.SetupCollisionMeshes(topologies,
                                              headMeshName,
                                              collision.pairs,
                                              templateData->collisionWeights,
                                              collision.params && collision.params->disjointSelfCollisionMasks);
        if (collision.params)
        {
            resultSculpts[headMeshName] = collisionRemover.RemoveCollisions(*collision.params);
        }
    }

    if (closureApplied)
    {
        for (const auto& [name, deltaTransferDataPerMesh] : templateData->deltaTransferData)
        {
            const auto& [baseName, triangles, barycentrics] = deltaTransferDataPerMesh;
            if (baseName == rigGeometry->GetMeshName(0))
            {
                auto targetIt = resultSculpts.find(name);
                if (targetIt != resultSculpts.end())
                {
                    auto baseDeltas = resultSculpts[rigGeometry->GetMeshName(0)] - startSculpts[rigGeometry->GetMeshName(0)];
                    Mesh<float> baseMesh = headMesh;
                    baseMesh.Triangulate();
                    auto assetDeltas = ApplyDeltaTransfer(baseDeltas, baseMesh, triangles, barycentrics);
                    auto updatedAssetVertices = targetIt->second + assetDeltas;
                    resultSculpts[name] = updatedAssetVertices;
                }
            }
        }
    }

    auto [fixedJointNames, sourceJointDeltas] = sourceJointsInput;

    const auto jointsToOptimizePotential = JointsToOptimize(startSculpts[rigGeometry->GetMeshName(0)],
                                                            resultSculpts[rigGeometry->GetMeshName(0)],
                                                            *rigGeometry);

    // exclude fixed joints from joints to optimize (see ExcludeFixedJoints - one filter, three sites)
    const auto jointsToOptimize = ExcludeFixedJoints(jointsToOptimizePotential, fixedJointNames);

    const auto jointsToFix = JointsToFix(jointsToOptimize, *rigGeometry);
    fixedJointNames.insert(fixedJointNames.begin(), jointsToFix.begin(), jointsToFix.end());

    // Calculate the joint deltas
    if (!jointsToOptimize.empty() && (closureApplied || settings->applyTemplateConstraints || collisionApplied))
    {
        const JointFittingDescription jointFitting = JointFittingFor(*templateData, settings->closures, "the expression being refined");
        jointDeltas = OptimizeJoints(resultSculpts[rigGeometry->GetMeshName(0)],
                                     sourceJointDeltas,
                                     fixedJointNames,
                                     rigGeometry,
                                     rigState,
                                     templateData->jointOptimizationWeights,
                                     fixRotationForJointsFitting,
                                     &jointFitting);
    }

    if (!blendshapeDeltas.empty() && !templateData->ignoreBlendshapes)
    {
        // Calculate the blendshapes deltas
        auto newBlendshapeDeltas = CalculateBlendshapesFromSculpt(resultSculpts,
                                                                  jointDeltas,
                                                                  rigGeometry.get());
        blendshapeDeltas = newBlendshapeDeltas;
    }

    // update sculpt deltas so that they represent the difference between the start and the end sculpts
    auto endBlendshapeDeltas = CalculateBlendshapesFromSculpt(resultSculpts,
                                                              startJointDeltas,
                                                              rigGeometry.get());

    for (int i = 0; i < (int)meshIndices.size(); ++i)
    {
        const auto& meshName = rigGeometry->GetMeshName(meshIndices[i]);

        // A mesh absent from the start deltas started at zero, so the end deltas are already the
        // difference. Subtracting a defaulted entry would subtract an empty matrix from a sized one.
        const auto startIt = startBlendshapeDeltas.find(meshName);
        if (templateData->ignoreBlendshapes == false && startIt != startBlendshapeDeltas.end())
        {
            sculptDeltas[meshName] = endBlendshapeDeltas[meshName] - startIt->second;
        }
        else
        {
            sculptDeltas[meshName] = endBlendshapeDeltas[meshName];
        }
    }
}

void ExpressionRefinement::Refine(const std::shared_ptr<RigGeometry<float>>& rigGeometry,
                                  const std::pair<std::vector<std::string>, Eigen::VectorXf>& sourceJointsInput,
                                  const std::map<std::string, Eigen::Matrix<float, 3, -1>>& sculptDeltas,
                                  Eigen::VectorXf& jointDeltas,
                                  std::map<std::string,
                                           Eigen::Matrix3Xf>& blendshapeDeltas,
                                  const Eigen::VectorXf& weights,
                                  bool ignoreBlendshapes)
{
    auto headMesh = rigGeometry->GetMesh(rigGeometry->GetMeshName(0));

    std::vector<DiffDataMatrix<float, 3, -1>> blendshapeDeltasDiff;
    std::vector<int> meshIndices;
    if (!blendshapeDeltas.empty() && !ignoreBlendshapes)
    {
        auto [indices, bsDiff] = BlendshapeDeltasToDiffDataMat(blendshapeDeltas, rigGeometry);
        blendshapeDeltasDiff = std::move(bsDiff);
        meshIndices = indices;
    }
    else
    {
        const int numMeshes = rigGeometry->NumMeshes();
        meshIndices.resize(numMeshes);
        std::iota(meshIndices.begin(), meshIndices.end(), 0);
    }

    auto rigState = rigGeometry->EvaluateWithPerMeshBlendshapes(DiffDataAffine<float, 3, 3> {},
                                                                DiffData<float>(jointDeltas),
                                                                blendshapeDeltasDiff,
                                                                meshIndices);

    std::map<std::string, Eigen::Matrix<float, 3, -1>> resultSculpts;
    std::map<std::string, Eigen::Matrix<float, 3, -1>> startSculpts;
    for (int i = 0; i < (int)meshIndices.size(); ++i)
    {
        const auto& meshName = rigGeometry->GetMeshName(meshIndices[i]);
        const Eigen::Matrix3Xf& sculpt = rigState.Vertices()[i].Matrix();

        resultSculpts[meshName] = sculpt;
        startSculpts[meshName] = sculpt;

        auto it = sculptDeltas.find(meshName);
        if (it != sculptDeltas.end())
        {
            resultSculpts[meshName] += it->second;
        }
    }

    auto [fixedJointNames, sourceJointDeltas] = sourceJointsInput;

    const auto jointsToOptimizePotential = JointsToOptimize(startSculpts[rigGeometry->GetMeshName(0)],
                                                            resultSculpts[rigGeometry->GetMeshName(0)],
                                                            *rigGeometry);

    // exclude fixed joints from joints to optimize (see ExcludeFixedJoints - one filter, three sites)
    const auto jointsToOptimize = ExcludeFixedJoints(jointsToOptimizePotential, fixedJointNames);

    const auto jointsToFix = JointsToFix(jointsToOptimize, *rigGeometry);
    fixedJointNames.insert(fixedJointNames.begin(),
                           jointsToFix.begin(),
                           jointsToFix.end());

    // Calculate the joint deltas
    if (!jointsToOptimize.empty())
    {
        jointDeltas = OptimizeJoints(resultSculpts[rigGeometry->GetMeshName(0)],
                                     sourceJointDeltas,
                                     fixedJointNames,
                                     rigGeometry,
                                     rigState,
                                     weights);
    }

    if (!blendshapeDeltas.empty() && !ignoreBlendshapes)
    {
        // Calculate the blendshapes deltas
        auto newBlendshapeDeltas = CalculateBlendshapesFromSculpt(resultSculpts,
                                                                  jointDeltas,
                                                                  rigGeometry.get());
        blendshapeDeltas = newBlendshapeDeltas;
    }
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)

#endif // TITAN_WITH_AUTORIGGING
