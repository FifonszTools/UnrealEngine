// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/common/Pimpl.h>
#include <pma/ScopedPtr.h>
#include <trio/streams/MemoryStream.h>
#include <geo/Affine.h>
#include <geo/Mesh.h>
#include <rigcalibration/PcaParameterBlock.h>

#include <Eigen/Dense>
#include <map>
#include <optional>
#include <string>

namespace dna
{
class Reader;
class Writer;
} // namespace dna

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

class AutoriggingSettings;
class ExpressionRefinementDataDescription;
class RigCalibrationDatabaseDescription;
class HighFrequencyDatabaseDescription;
class ModelData;

class AutoriggingInputHandler
{
public:
    static bool CheckForDegenerateTriangles(const Mesh<float>& targetMesh);
};

class AutoriggingPipeline
{
public:
    AutoriggingPipeline();
    ~AutoriggingPipeline();
    AutoriggingPipeline(AutoriggingPipeline&& other) = delete;
    AutoriggingPipeline(const AutoriggingPipeline& other) = delete;
    AutoriggingPipeline& operator=(AutoriggingPipeline&& other) = delete;
    AutoriggingPipeline& operator=(const AutoriggingPipeline& other) = delete;

    /**
     * @brief Initialize the pipeline.
     *
     * @param buildSparseModelMatrix
     *      When false (default), expression PCA models are loaded without the internal
     *      sparse model matrix in order to save ~60% of per-model memory. The autorigging
     *      pipeline itself only calls @c Evaluate(Vector) and is happy with that.
     *
     *      Consumers that subsequently call DiffData / @c ModelMatrix() on the loaded
     *      models — e.g. FFA's @c RigState, whose expression-state ingestion fits in mesh
     *      space and so runs on the DiffData path — must pass true to opt in. The cost is
     *      ~5-10 GB of permanently-held sparse data on a typical MetaHuman database, and
     *      without it the fit has no path to run on at all.
     */
    bool Init(const std::string &databaseDescriptionFile,
              const std::string &settingsFile,
              const std::string &refinementConfigFile,
              const std::string &highFrequencyDescFile,
              bool blendshapes,
              int numThreads = -1,
              bool buildSparseModelMatrix = false);

    bool Init(const RigCalibrationDatabaseDescription& databaseDescription,
              const AutoriggingSettings &autoriggingSettings,
              const ExpressionRefinementDataDescription& refinementConfigFile,
              const HighFrequencyDatabaseDescription& highFrequencyDescription,
              bool blendshapes,
              int numThreads = -1,
              bool buildSparseModelMatrix = false);

    /**
     * Generates the rig for @p targets. With @p maybeBindPose and @p maybeParamsVector the neutral fit is skipped
     * (warm start; giving only one of them is an error): the targets, the bind pose and the parameters are those of a model state scaled by
     * @p maybeToTargetScale, and the result has that scale unless @p maybeModelToTarget places it.
     * @p maybeModelToTarget maps the model of a state onto targets, as target = scale * (transform * model): with a warm
     * start the targets the state was fitted to, and the result is placed on them like the neutral fit places it without
     * warm start, as the configured result coordinates say ("data_archetype_up" keeps the archetype up axis, "default",
     * i.e. model space, ignores it); with a cold start the @p targets, and it only places @p maybeFixedJointPositions.
     * @p maybeFixedJointPositions (cold start only) are the bind pose joint positions of a state in its model space, e.g.
     * joints moved onto a body: the inactive joints of the configuration take the bind pose a warm start would give them
     * instead of the fitted one, placed like the result, and the expressions are updated so that they are unchanged in
     * world space (as for "data_with_fixed_body_joints"); without @p maybeModelToTarget the state's model space is taken
     * to be that of the targets.
     * Not reentrant, although const: it keeps the parameters of the last solve and changes the refinement data in place,
     * so concurrent calls on one pipeline must be serialized by the caller.
     *
     * @param maybeSuppliedModelVersion  The database the supplied bind pose and parameters were built
     *                                   against, when the caller can say. Supplied parameters are
     *                                   coordinates in one database's basis, so using them against a
     *                                   different database is silently wrong rather than an error —
     *                                   a mismatch therefore discards them and fits the neutral instead.
     *
     *                                   Absent means the caller did not state a version, NOT that it
     *                                   has none, so the parameters are used unchecked. That default
     *                                   exists so @c autorig_service_v2, which is owned elsewhere and
     *                                   already runs this comparison upstream, needs no change.
     */
    pma::ScopedPtr<trio::MemoryStream> Solve(const std::map<std::string, Mesh<float>>& targets,
                                             const std::optional<Eigen::Matrix<float, 3, -1>> & maybeBindPose,
                                             const std::optional<Eigen::VectorX<float>>& maybeParamsVector,
                                             const std::optional<float>& maybeToTargetScale,
                                             int hfId,
                                             bool refinement,
                                             bool rbf,
                                             const std::optional<std::pair<float, Affine<float, 3, 3>>>& maybeModelToTarget = std::nullopt,
                                             const std::optional<Eigen::Matrix<float, 3, -1>>& maybeFixedJointPositions = std::nullopt,
                                             const std::optional<std::string>& maybeSuppliedModelVersion = std::nullopt) const;

    void SetNeckExclusionMask(const Eigen::VectorXf& weights);

    const std::shared_ptr<ModelData>& GetModelData() const;

    //! @returns the number of high frequency DNAs Solve can apply to the loaded rig; 0 when there are none for it, and Solve
    //! then needs hfId -1 (with a high frequency set loaded it fails for any other id; without one it ignores the id)
    int NumHighFrequencyDnas() const;

    /**
     * @brief The PCA parameters the most recent @c Solve() used to generate the DNA.
     *
     * Keyed by model name, covering every entry of @c ModelData::GetModelNames() — which
     * includes the neutral and every @c _phase_N model — plus the skinning entry. These are
     * **pre-refinement**: refinement operates on the reconstructed joint and blendshape
     * deltas inside @c UpdateExpressions and never writes back to this map, so the values
     * are identical whether or not @c Solve() ran with refinement enabled.
     *
     * Exposed so that rig calibration can be handed the autorig's own identity instead of
     * re-deriving it by geometric fitting at ingestion. Consumers must filter the neutral
     * and skinning entries — the ingestion cache contract covers expressions only.
     * See notes/design-pca-parameter-provenance.md chapters 3 and 7.
     *
     * Empty before the first @c Solve(); overwritten by each subsequent call.
     */
    const std::map<std::string, Eigen::VectorXf>& GetLastExpressionParameters() const;

    /**
     * @brief The neutral's concatenated patch PCA weights from the most recent @c Solve() — the gene code.
     *
     * This is the single value @c Solve() hands to @c CalibrateExpressionsAndSkinning as the identity
     * constraint, so everything in @c GetLastExpressionParameters() derives from it. It is the whole
     * identity: the same gene code against the same database reproduces the same neutral, which is why
     * it is what gets written into the output DNA's metadata.
     *
     * Empty before the first @c Solve(); overwritten by each subsequent call.
     */
    const Eigen::VectorXf& GetLastNeutralGeneCode() const;

    /**
     * @brief The identity-solve regularization the most recent @c Solve() actually used.
     *
     * The effective value from the loaded database description, not the @c RigCalibrationParams
     * default: the default is 0.5 while other callers of the same solve use 1e-4, so a gene code
     * recorded without the lambda that produced it cannot be reproduced.
     *
     * Zero before the first @c Solve().
     */
    float GetLastIdentityRegularization() const;

    /**
     * @brief The gene code block describing what the most recent @c Solve() chose.
     *
     * The pipeline does not write this into the DNA it returns: @c Solve()'s writer chain runs
     * through several @c setFrom hops and five conditional @c write() calls, and metadata written
     * before the last of them is erased silently. Each caller writes it instead, between its own
     * final @c setFrom and @c write(). That also keeps @c autorig_service_v2's returned DNA
     * unchanged by construction rather than by a setting.
     *
     * The block is empty-gene-coded before the first @c Solve(), which is how a caller that loaded
     * a DNA rather than autorigging one can tell there is nothing of its own to write.
     */
    PcaParameterBlock GetLastAutorigPcaBlock() const;

private:
    struct Private;
    TITAN_NAMESPACE::Pimpl<Private> m;
};

/**
 * Writes @p rigReader to @p writer with the joint orients of @p archetypeReader (same joints), keeping every joint position;
 * the joint deltas are updated so that every control alone at full weight gives the same joint world transforms as before
 * (several controls at once are close, not exact). Outputs defined in joint frames (twist/swing, RBF) are not rewritten and act
 * in the archetype's joint frames.
 * Used by "data_archetype_up". Errors (CARBON_CRITICAL) if the joint rotations are not XYZ euler angles in degrees (positive signs), if the rig has no LOD, if a
 * joint is driven by more than one joint group, if a joint belonging to an LOD is not a part of LOD0, or if a lower LOD keeps
 * only a part of the rows of a joint (the joint deltas are saved from LOD0).
 */
void KeepArchetypeJointOrients(const dna::Reader* archetypeReader, const dna::Reader* rigReader, dna::Writer* writer);

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
