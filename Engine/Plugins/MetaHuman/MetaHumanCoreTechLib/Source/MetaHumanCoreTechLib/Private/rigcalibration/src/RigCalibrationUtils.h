// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <carbon/io/Utils.h>
#include <resourceloader/MetaHumanFileResourceLoader.h>
#include <nls/geometry/BarycentricCoordinates.h>
#include <nls/geometry/AffineVariable.h>
#include <nls/geometry/QuaternionVariable.h>
#include <geo/Configuration.h>
#include <rig/RigGeometry.h>
#include <dnacalib/rig/Rig.h>

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <vector>


CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

/**
 * @brief Thread-safe wrapper around dnac2::Rig::getJointsDelta.
 *
 * dnac2::RigImpl::getJointsDelta writes to a mutable internal cache using
 * std::vector::resize on every call. Concurrent calls on the same Rig
 * instance — and even subsequent reads of the returned view after another
 * thread calls getJointsDelta on the same Rig — are unsafe (data race
 * documented as Finding #58 in the expression-decomposition experiment).
 *
 * This helper acquires the caller-provided mutex, copies the joint deltas
 * into an owning std::vector<float>, and releases the lock. The returned
 * vector is fully owned by the caller and safe to use after the lock is
 * released. The mutex therefore only needs to be held for the duration of
 * the dnac2 call itself, not for any downstream processing of the deltas.
 *
 * The caller is responsible for choosing the right mutex:
 *  1. A function-local static std::mutex when only one Rig is ever passed in
 *     to a given call site (preserves the existing single-rig serialization
 *     without the global static-mutex hot-spot).
 *  2. A std::mutex local to a parallel section, optionally per-Rig, when
 *     multiple independent Rigs are processed concurrently — yields better
 *     parallelism than a single shared mutex.
 */
inline std::vector<float> GetJointsDeltaSafe(const dnac2::Rig* rig,
                                             std::uint16_t expressionIndex,
                                             std::uint16_t phase,
                                             std::mutex& mutex)
{
    std::lock_guard<std::mutex> lock(mutex);
    const auto view = rig->getJointsDelta(expressionIndex, phase);
    return std::vector<float>(view.begin(), view.end());
}

/**
 * @brief Thread-safe wrapper around dnac2::Rig::getCorrectiveBlendShapeDeltas.
 *
 * Same race pattern as getJointsDelta — dnac2::RigImpl returns a view into a
 * mutable internal cache that gets resized on every call. Concurrent calls on
 * the same Rig instance (or subsequent reads of a returned view after another
 * thread issues its own call) are unsafe.
 *
 * Discovered 2026-06-09 while diagnosing catastrophic ingestion errors in
 * IngestExpressionStatesFromDna: the parallel per-expression loop was reading
 * joints under the existing mutex but BS deltas without one, so views into the
 * BS cache got clobbered cross-thread. Symptom was rawRT ~30+ for ~11 % of
 * expressions (lip-region Mains and Targets with substantial BS contribution)
 * while the rest reconstructed near-exactly.
 *
 * This helper acquires the caller-provided mutex, copies the deltas into an
 * owning std::vector<tdm::fvec3>, and releases the lock. The returned vector
 * is fully owned and safe to use after the lock is released.
 *
 * Single-rig serialization is fine to share with the joint-delta mutex (both
 * accesses go through the same dnac2::Rig instance, and the cache state inside
 * the Rig is process-wide); see IngestExpressionStatesFromDna for the
 * canonical usage pattern.
 */
inline std::vector<tdm::fvec3> GetCorrectiveBlendShapeDeltasSafe(const dnac2::Rig* rig,
                                                                 std::uint16_t expressionIndex,
                                                                 std::uint16_t phase,
                                                                 std::uint16_t meshIndex,
                                                                 std::mutex& mutex)
{
    std::lock_guard<std::mutex> lock(mutex);
    const auto view = rig->getCorrectiveBlendShapeDeltas(expressionIndex, phase, meshIndex);
    return std::vector<tdm::fvec3>(view.begin(), view.end());
}

/**
 * @brief Thread-safe wrapper around dnac2::Rig::getCorrectiveBlendShapeVertexIndices.
 *
 * See GetCorrectiveBlendShapeDeltasSafe for the race description. Same mutex
 * should be shared with the deltas wrapper to keep paired (deltas, indices)
 * reads coherent.
 */
inline std::vector<std::uint32_t> GetCorrectiveBlendShapeVertexIndicesSafe(const dnac2::Rig* rig,
                                                                           std::uint16_t expressionIndex,
                                                                           std::uint16_t phase,
                                                                           std::uint16_t meshIndex,
                                                                           std::mutex& mutex)
{
    std::lock_guard<std::mutex> lock(mutex);
    const auto view = rig->getCorrectiveBlendShapeVertexIndices(expressionIndex, phase, meshIndex);
    return std::vector<std::uint32_t>(view.begin(), view.end());
}

/**
 * @brief Converts the blendshape deltas (vector of matrices) into a vector of DiffData
 *
 * @param[in] input - blendshape delta matrices to be converted
 *
 * @return Vector of DiffDataMatrix that were initialized around the blendshape matrices
 */
inline std::pair<std::vector<int>, std::vector<DiffDataMatrix<float, 3, -1>>> BlendshapeDeltasToDiffDataMat(const std::map<std::string, Eigen::Matrix<float, 3,
                                                                                                                                                      -1>> input,
                                                                                                            const std::shared_ptr<RigGeometry<float>>& rigGeometry)
{
    std::pair<std::vector<int>, std::vector<DiffDataMatrix<float, 3, -1>>> output;

    for (const auto& [name, deltas] : input)
    {
        output.second.push_back(DiffDataMatrix<float, 3, -1>(deltas));
        output.first.push_back(rigGeometry->GetMeshIndex(name));
    }

    return output;
}

//! Keys in @p optionalKeys (top-level keys of @p configuration) may be left out without a warning.
inline void LoadConfiguration(const std::string& filename, const std::string& configurationNameSuffix, Configuration& configuration,
                              const std::vector<std::string>& optionalKeys = {})
{
    const std::string configData = FMetaHumanFileResourceLoader::ReadTextFile(filename);
    JsonElement jsonConfig = ReadJson(configData);
    if (jsonConfig.Contains(configuration.Name() + configurationNameSuffix))
    {
        std::vector<std::string> unspecifiedKeys;
        std::vector<std::string> unknownKeys;

        configuration.FromJson(jsonConfig[configuration.Name() + configurationNameSuffix], unspecifiedKeys, unknownKeys);
        for (const std::string& key : unspecifiedKeys)
        {
            // Configuration::FromJson reports a top-level key as ":<key>"
            const std::string topLevelKey = key.rfind(':', 0) == 0 ? key.substr(1) : key;
            if (std::find(optionalKeys.begin(), optionalKeys.end(), topLevelKey) != optionalKeys.end())
            {
                continue;
            }
            LOG_WARNING("config is not specifying {}", key);
        }
        for (const std::string& key : unknownKeys)
        {
            LOG_WARNING("config contains unknown key {}", key);
        }
    }
}

//! Like LoadConfiguration, but @p sectionKey is the full key of the section in @p filename, and a missing
//! section is an error rather than a silent no-op. Used by the refinement description's new format.
//! @return the keys of @p configuration the section does not specify (nested ones as "parent:key"); only those not in
//! @p optionalKeys are warned about.
inline std::vector<std::string> LoadConfigurationSection(const std::string& filename, const std::string& sectionKey, Configuration& configuration,
                                                         const std::vector<std::string>& optionalKeys = {})
{
    const JsonElement jsonConfig = ReadJson(FMetaHumanFileResourceLoader::ReadTextFile(filename));
    if (!jsonConfig.Contains(sectionKey))
    {
        CARBON_CRITICAL("configuration file {} has no section \"{}\"", filename, sectionKey);
    }
    std::vector<std::string> unspecifiedKeys;
    std::vector<std::string> unknownKeys;
    configuration.FromJson(jsonConfig[sectionKey], unspecifiedKeys, unknownKeys);
    for (std::string& key : unspecifiedKeys)
    {
        // Configuration::FromJson reports a key as "<parent path>:<key>", so a top-level key starts with ':'.
        if (key.rfind(':', 0) == 0)
        {
            key.erase(0, 1);
        }
        if (std::find(optionalKeys.begin(), optionalKeys.end(), key) == optionalKeys.end())
        {
            LOG_WARNING("config section \"{}\" is not specifying {}", sectionKey, key);
        }
    }
    for (const std::string& key : unknownKeys)
    {
        LOG_WARNING("config section \"{}\" contains unknown key {}", sectionKey, key);
    }
    return unspecifiedKeys;
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
