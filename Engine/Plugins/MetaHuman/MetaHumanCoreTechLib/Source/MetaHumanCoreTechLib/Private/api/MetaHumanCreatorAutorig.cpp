// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Compiled only into builds that include the autorigging pipeline. The pipeline needs rig calibration and DNACalib2
// (rdf/raf); in UE, MetaHumanCoreTechLib defines TITAN_WITH_AUTORIGGING=1 only when DNACalib2 is available. Builds
// without it use the stubs in MetaHumanCreatorAPI.cpp instead.
#if defined(TITAN_WITH_AUTORIGGING) && TITAN_WITH_AUTORIGGING

#include "MetaHumanCreatorAutorig.h"

#include <autoriggingpipeline/AutoriggingPipeline.h>
#include <carbon/common/Defs.h>
#include <carbon/common/Log.h>
#include <geo/Mesh.h>
#include <rigcalibration/ModelData.h>
#include <resourceloader/MetaHumanFileResourceLoader.h>

#include <dna/BinaryStreamReader.h>
#include <dna/Writer.h>
#include <pma/ScopedPtr.h>

#include <mutex>

namespace TITAN_API_NAMESPACE
{

namespace
{

class AutoriggingPipelineBackend final : public MetaHumanCreatorAutorigBackend
{
public:
    AutoriggingPipelineBackend(const std::string& InAutorigDataPath, bool bInBlendshapes, int InNumThreads)
    {
        // the model description of the MHC data (CreateMHCApi) or, for databases made for autorig_service_v2, the one the
        // service loads, with the other files the service loads from its model path
        std::string databaseDescriptionPath = TITAN_NAMESPACE::FMetaHumanFileResourceLoader::GetResolvedPathForFile(InAutorigDataPath, "uemhc_rig_calibration_data.json");
        if (!TITAN_NAMESPACE::FMetaHumanFileResourceLoader::ResourceExists(databaseDescriptionPath))
        {
            databaseDescriptionPath = TITAN_NAMESPACE::FMetaHumanFileResourceLoader::GetResolvedPathForFile(InAutorigDataPath, "rig_calibration_data_description.json");
            if (!TITAN_NAMESPACE::FMetaHumanFileResourceLoader::ResourceExists(databaseDescriptionPath))
            {
                CARBON_CRITICAL("autorigging data {} has neither uemhc_rig_calibration_data.json nor rig_calibration_data_description.json", InAutorigDataPath);
            }
        }
        const std::string settingsPath = TITAN_NAMESPACE::FMetaHumanFileResourceLoader::GetResolvedPathForFile(InAutorigDataPath, "autorigging_configuration.json");
        const std::string refinementPath = TITAN_NAMESPACE::FMetaHumanFileResourceLoader::GetResolvedPathForFile(InAutorigDataPath, "refinement_template.json");
        const std::string highFrequencyPath = TITAN_NAMESPACE::FMetaHumanFileResourceLoader::GetResolvedPathForFile(InAutorigDataPath, "hf_database_description.json");

        for (const std::string& requiredPath : { settingsPath, refinementPath })
        {
            if (!TITAN_NAMESPACE::FMetaHumanFileResourceLoader::ResourceExists(requiredPath))
            {
                CARBON_CRITICAL("autorigging data file {} does not exist", requiredPath);
            }
        }
        const bool hasHighFrequency = TITAN_NAMESPACE::FMetaHumanFileResourceLoader::ResourceExists(highFrequencyPath);

        m_pipeline = std::make_unique<TITAN_NAMESPACE::AutoriggingPipeline>();
        if (!m_pipeline->Init(databaseDescriptionPath, settingsPath, refinementPath, hasHighFrequency ? highFrequencyPath : std::string(), bInBlendshapes, InNumThreads))
        {
            CARBON_CRITICAL("failed to initialize the autorigging pipeline from {}", InAutorigDataPath);
        }
    }

    const std::string& ModelVersionIdentifier() const override
    {
        return m_pipeline->GetModelData()->GetModelVersionIdentifier();
    }

    void Solve(const SolveInput& InSolveInput, dna::Writer* OutDnaWriter) const override
    {
        // the pipeline keeps state of the last solve and reads its refinement and high frequency data in place
        std::lock_guard<std::mutex> lock(m_solveMutex);

        // a database without a high frequency set for the rig skips the variant; one that lists fewer variants than the
        // MHC data is out of sync with it
        int hfId = InSolveInput.hfId;
        const int numHighFrequencyDnas = m_pipeline->NumHighFrequencyDnas();
        if ((hfId >= 0) && (numHighFrequencyDnas == 0))
        {
            LOG_WARNING("the autorigging database has no high frequency set for this rig, the rig is generated without high frequency variant {}", hfId);
            hfId = -1;
        }
        else if (hfId >= numHighFrequencyDnas)
        {
            CARBON_CRITICAL("the autorigging database has {} high frequency DNAs, too few for the state's variant {}: the database and "
                            "the MHC data are out of sync (or the variant is not one of the MHC data's)", numHighFrequencyDnas, hfId);
        }
        std::map<std::string, TITAN_NAMESPACE::Mesh<float>> targets;
        for (const auto& [meshName, vertices] : InSolveInput.lod0Meshes)
        {
            // vertices only, as the service receives them; the pipeline takes the topology from its archetype
            TITAN_NAMESPACE::Mesh<float> mesh;
            mesh.SetVertices(vertices);
            targets.emplace(meshName, std::move(mesh));
        }

        // with a bind pose and parameters the pipeline skips the neutral fit and uses the state as is; without them it fits
        // its own neutral to the meshes and places the result as its result coordinates say
        const auto resultStream = InSolveInput.refitNeutral
            ? m_pipeline->Solve(targets,
                                std::nullopt,
                                std::nullopt,
                                std::nullopt,
                                hfId,
                                InSolveInput.refinement,
                                InSolveInput.rbf,
                                InSolveInput.modelToTarget,
                                InSolveInput.keepBodyJoints ? std::optional<Eigen::Matrix<float, 3, -1>>(InSolveInput.bindPose / InSolveInput.scale)
                                                            : std::nullopt)
            : m_pipeline->Solve(targets,
                                InSolveInput.bindPose,
                                InSolveInput.params,
                                InSolveInput.scale,
                                hfId,
                                InSolveInput.refinement,
                                InSolveInput.rbf,
                                InSolveInput.modelToTarget);

        auto resultReader = pma::makeScoped<dna::BinaryStreamReader>(resultStream.get());
        resultReader->read();
        // the result is written by DNACalib2 and read back by RigLogic's DNA library; a format version one of
        // them does not know fails here, and would otherwise hand back an empty rig
        if (!dna::Status::isOk())
        {
            CARBON_CRITICAL("failed to read the autorig result DNA: {}", dna::Status::get().message);
        }
        OutDnaWriter->setFrom(resultReader.get());
    }

private:
    std::unique_ptr<TITAN_NAMESPACE::AutoriggingPipeline> m_pipeline;
    mutable std::mutex m_solveMutex;
};

} // namespace

bool MetaHumanCreatorAutorigBackend::IsAvailable()
{
    return true;
}

std::shared_ptr<const MetaHumanCreatorAutorigBackend> MetaHumanCreatorAutorigBackend::Create(const std::string& InAutorigDataPath, bool bInBlendshapes, int InNumThreads)
{
    return std::make_shared<const AutoriggingPipelineBackend>(InAutorigDataPath, bInBlendshapes, InNumThreads);
}

} // namespace TITAN_API_NAMESPACE

#endif // TITAN_WITH_AUTORIGGING
