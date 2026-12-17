// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Defs.h"

#include <carbon/Math.h>
#include <geo/Affine.h>

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace dna
{
class Writer;
} // namespace dna

namespace TITAN_API_NAMESPACE
{

/**
 * Internal interface between MetaHumanCreatorAPI and the autorigging pipeline.
 *
 * MetaHumanCreatorAPI.cpp only sees this header, so it compiles without the autorigging pipeline, rig calibration and
 * their DNACalib2 (rdf/raf) dependencies. The implementation lives in MetaHumanCreatorAutorig.cpp, which is compiled
 * only when TITAN_WITH_AUTORIGGING is defined to 1.
 */
class MetaHumanCreatorAutorigBackend
{
public:
    //! The inputs of an autorig solve: a warm start with the data State::DumpDataForAR writes, or a cold start on the meshes
    struct SolveInput
    {
        //! LOD0 mesh vertices keyed by DNA mesh name, in the scaled output space of MetaHumanCreatorAPI::Evaluate
        std::map<std::string, Eigen::Matrix<float, 3, -1>> lod0Meshes;
        //! joint positions in the scaled output space of MetaHumanCreatorAPI::Evaluate
        Eigen::Matrix<float, 3, -1> bindPose;
        //! the serialized patch blend model state
        Eigen::VectorXf params;
        //! scale of the output space relative to the model
        float scale { 1.0f };
        //! high frequency variant, or -1 for none
        int hfId { -1 };
        bool refinement { true };
        bool rbf { true };
        //! the model-to-target scale and transform (target = scale * (transform * model)) of the targets the state was
        //! fitted to; the result is placed on them as the result coordinates of the autorigging configuration say
        std::optional<std::pair<float, TITAN_NAMESPACE::Affine<float, 3, 3>>> modelToTarget;
        //! fit the neutral to lod0Meshes (cold start) instead of using bindPose, params and scale
        bool refitNeutral { false };
        //! with refitNeutral: keep the state's bind pose (bindPose, placed with modelToTarget) for the inactive joints of
        //! the autorigging configuration
        bool keepBodyJoints { false };
    };

    virtual ~MetaHumanCreatorAutorigBackend() = default;

    //! @returns the version identifier of the loaded rig calibration database
    virtual const std::string& ModelVersionIdentifier() const = 0;

    //! Runs the autorig and writes the full rig to @p OutDnaWriter. Solves run one at a time. Throws on failure.
    virtual void Solve(const SolveInput& InSolveInput, dna::Writer* OutDnaWriter) const = 0;

    //! @returns true when this build includes the autorigging pipeline (TITAN_WITH_AUTORIGGING)
    static bool IsAvailable();

    /**
     * Loads the autorigging database from @p InAutorigDataPath, which contains uemhc_rig_calibration_data.json (the model
     * description of the MHC data, preferred) or rig_calibration_data_description.json, autorigging_configuration.json,
     * refinement_template.json and optionally hf_database_description.json (the layout autorig_service_v2 expects).
     * Throws on failure, and when this build does not include the autorigging pipeline.
     */
    static std::shared_ptr<const MetaHumanCreatorAutorigBackend> Create(const std::string& InAutorigDataPath, bool bInBlendshapes, int InNumThreads);
};

} // namespace TITAN_API_NAMESPACE
