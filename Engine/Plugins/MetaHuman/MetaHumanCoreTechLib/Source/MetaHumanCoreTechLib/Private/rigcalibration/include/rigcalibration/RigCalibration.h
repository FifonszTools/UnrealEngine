// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <rigcalibration/ModelData.h>
#include <rigcalibration/RigCalibrationTools.h>
#include <rigcalibration/ExpressionRefinement.h>
#include <geo/Configuration.h>
#include <rig/Rig.h>
#include <pma/ScopedPtr.h>
#include <rdf/RigDefinitionBinaryStreamReader.h>
#include <nrr/ExpressionFitting.h>
#include <carbon/utils/ProgressReporter.h>
#include <carbon/utils/TaskThreadPoolUtils.h>
#include <dnacalib/DNACalib.h>
#include <rigcalibration/JointRigOptimization.h>
#include <rigcalibration/RigCalibrationParams.h>
#include <rigcalibration/RigCalibrationCore.h>

#include <set>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

/**
 * @brief Force the RDF reader's lazily-populated caches to be built, single-threaded.
 *
 * `rdf::ReaderImpl` holds a `mutable CachedCalculatedData cache` that is filled on first access,
 * from accessors declared `const`:
 *
 * @code
 *     if (cache.sumExpressionFunctionExpressionIndicesWithCorrectives.size() == 0) {
 *         cache.populateSumExpressionFunctionDataWithCorrectives(this);
 *     }
 *     return {expressionIndices.data(), expressionIndices.size()};   // view INTO the cache
 * @endcode
 *
 * That is an unsynchronized lazy initialization. Two threads can both observe size()==0 and both
 * run populate(), resizing the same vectors while the other holds views into them. Worse, the
 * indices and multipliers accessors share one populate function but each tests its *own* vector,
 * so one thread can populate through the indices path while another still sees multipliers empty
 * and populates again, yielding two views of *different lengths* for the same function.
 *
 * That is the observed failure: ResolveCorrectivePsdAddends reporting "addend indices (33) and
 * multipliers (28) size mismatch" with different numbers each run, roughly one run in three,
 * alongside access violations and silently divergent DNA output. Same defect family as B7
 * (dnac2::RigImpl::getJointsDelta), in a second component.
 *
 * Calling this once, before any parallel work, leaves every cached vector non-empty, so populate()
 * is never reached again and all later concurrent reads are plain reads of stable memory. This is
 * the "pre-populate the cache single-threaded" fix, preferred over locking each accessor: it
 * covers every cache-backed accessor at once, cannot be forgotten at a new call site, and adds no
 * contention to the parallel loops.
 *
 * @note Must be called after read() and before the reader is shared across threads.
 */
inline void WarmRdfReaderCaches(dnac2::RigDefinitionBinaryStreamReader *rdfReader)
{
    if (rdfReader == nullptr)
    {
        return;
    }

    // Warms dnaJointGroupNames + dnaJointGroupJointIndices.
    (void)rdfReader->getDNAJointGroupCount();

    // Warms sumExpressionFunctionExpressionIndicesWithCorrectives, its multipliers sibling, and
    // indirectly the mapping caches that populateSumExpressionFunctionDataWithCorrectives fills.
    // Both accessors are called because each guards on its own vector.
    if (rdfReader->getSumExpressionFunctionCount() > 0)
    {
        (void)rdfReader->getSumExpressionFunctionExpressionIndicesWithCorrectives(0);
        (void)rdfReader->getSumExpressionFunctionMultipliersWithCorrectives(0);
    }

    // Warms jointsAffectedByExpressions.
    if (rdfReader->getExpressionCount() > 0)
    {
        (void)rdfReader->getJointIndicesAffectedByExpression(0);
    }
}

class RigCalibration
{
public:
    using CBSTuple = std::tuple<std::uint16_t, std::vector<uint32_t>, std::vector<tdm::fvec3>>;

    enum class RigCalibrationMode
    {
        DOWNSTREAM,
        DOWNSTREAM_AND_UPSTREAM,
        ALL_EXPRESSIONS,
        SHAPES_MODELING_PREDEFINED_DOWNSTREAM,
        SHAPES_MODELING_PREDEFINED_DOWNSTREAM_AND_UPSTREAM,
        SHAPES_MODELING_ALL_EXPRESSIONS
    };

    struct ExpressionsFittingInputs
    {
        const std::vector<std::shared_ptr<IdentityBlendModel<float, -1>>> &models;
        const std::vector<std::map<std::string, Eigen::Matrix3Xf>> &targetVertices;
        const std::vector<std::map<std::string, std::pair<int, int>>> &targetToModelMapping;
        const std::vector<std::map<std::string, Eigen::VectorXf>> &targetFittingMasks;
        const std::vector<std::string> &fittingExprNames;
        const std::shared_ptr<ModelData> &modelData;
        const std::shared_ptr<RigGeometry<float>> &rigGeometry;
        const SculptFittingParams<float> &params;
        const RigCalibration::RigCalibrationMode &rigCalibMode;

        // G1b dispatcher dependencies (added 2026-05-26):
        //   * rdfReader  — needed for PSD-addend lookup and expression-type checking when
        //                  routing Corrective targets through the new G1a engine.
        //   * expressionStatesCache  — G1d ingestion result (m_expressionStates on the
        //                  wrapper / RigState). Read both as the source of PCA-param values
        //                  for *frozen* addends and as the write-back sink for any addend
        //                  the G1a engine co-optimizes whose name is not in fittingExprNames
        //                  (DOWNSTREAM_AND_UPSTREAM modes). The dispatcher mutates this
        //                  cache in place so the rig's notion of "current PCA params for
        //                  every expression" stays consistent across successive calibration
        //                  calls — the design lifts this state out of FitExpressions and
        //                  onto the wrapper precisely for this purpose.
        // Both nullable so the legacy code path (non-corrective DB + per-expression mode)
        // still works if a caller hasn't been updated. The dispatcher emits a
        // CARBON_CRITICAL when it actually needs one of these and finds it null.
        dnac2::RigDefinitionBinaryStreamReader *rdfReader = nullptr;
        std::map<std::string, Eigen::VectorXf> *expressionStatesCache = nullptr;

        //! Artist predefined UPSTREAM influence map (expression -> its artist-declared parents).
        //! Used by the corrective SM_DOWN_UP fit to gate addend co-optimization to artist-declared
        //! parents only (§17.13 Philosophy A). Nullable: needed only for corrective PREDEFINED
        //! (SM) modes; the non-SM / non-corrective paths ignore it.
        const std::map<std::string, std::vector<std::string>> *predefinedInfluencedExpressionsUpstream = nullptr;

        //! §24.3 — "the fit reports what it optimized". On return this holds every expression whose
        //! value THIS FIT determined: the user-selected targets plus every addend co-optimized on some
        //! target's behalf. Names only — the values are already in `expressionStatesCache`, which is the
        //! authority for them.
        //!
        //! Whether an expression was optimized is the single honest test that replaces three proxies
        //! ("is it in the user's list", "is it a Main on a corrective database", "is it missing from the
        //! artist scope map") — see §24.5. Derived in exactly one place, here, so the identity solve,
        //! propagation's skip test and the diagnostics cannot disagree about it.
        //!
        //! Nullable so callers that do not need it compile unchanged.
        std::set<std::string> *optimizedNames = nullptr;
    };

    struct ParametersCalibrationInput
    {
        const std::shared_ptr<ModelData> &modelData;
        const float rigCalibRegularization = 0.2f;
        const RigCalibration::RigCalibrationMode &rigCalibMode;
        const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig;
        dnac2::RigDefinitionBinaryStreamReader *rdfReader;
        const std::map<std::string, std::vector<std::string>> *predefinedInfluencedExpressionsUpstream;
        const std::map<std::string, std::vector<std::string>> *predefinedInfluencedExpressionsDownstream;

        // G1c propagation dependency (added 2026-05-26):
        //   * expressionStatesCache — mutable pointer to the wrapper's / RigState's
        //                  m_expressionStates. The propagation step reads this for live-
        //                  state values of every dependent's PSD addends (G1d-ingested
        //                  + G1b fit-step updates + any prior propagation updates this
        //                  Calibrate call), and writes back the propagated value for
        //                  each dependent it processes so subsequent (deeper-PSD)
        //                  propagation work sees the update.
        // Nullable so older callers compile; the propagation emits CARBON_CRITICAL
        // when it actually needs the cache and finds it null — no silent degradation.
        std::map<std::string, Eigen::VectorXf> *expressionStatesCache = nullptr;
    };

    struct SculptDeltasCalculationInput
    {
        const std::vector<std::string> &fittingExprNames;
        const std::vector<std::shared_ptr<IdentityBlendModel<float, -1>>> &models;
        const std::vector<bool> &exactFitToTarget;
        dna::Reader *dnaReader;
        const std::shared_ptr<RigGeometry<float>> &rigGeometry;
        const std::vector<std::map<std::string, Eigen::Matrix3Xf>> &targetVertices;
        const std::vector<std::map<std::string, Eigen::VectorXf>> &targetFittingMasks;
        //! G3: needed for corrective-DB full-target reconstruction in CalculateSculptDeltas.
        //! Stored by value (cheap shared_ptr copy) to avoid dangling if the provider returns
        //! the ModelData by value. rdfReader may be null only for non-corrective databases.
        std::shared_ptr<ModelData> modelData;
        dnac2::RigDefinitionBinaryStreamReader *rdfReader;
    };

    struct JointsAndCBSCalculationInputs
    {
        const std::string &expressionName;
        const std::map<std::string, Eigen::VectorXf> &jointDeltas;
        const std::map<std::string, std::map<std::string, Eigen::Matrix<float, 3, -1>>> &sculptDeltas;
        const std::map<std::string, std::vector<std::string>> &parents;
        const std::map<std::string, std::map<std::string, float>> &parentsDeltasMultipliers;
        const std::map<std::string, std::vector<std::pair<std::string, std::string>>> &expressionMaskParentsPairs;
        const std::map<std::string, Eigen::VectorXf> *allTargetFittingMasks;
        const std::shared_ptr<ExpressionRefinementSettings> &expressionRefinementSettings;
        const std::map<std::string, bool> *refineFittedExpressions;
        const std::shared_ptr<ExpressionRefinementTemplate> &refinementTemplate;
        const std::shared_ptr<RigGeometry<float>> &rigGeometry;
        const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig;
        const Eigen::VectorXf &jointScaleMultipler;
        const std::map<int, Eigen::VectorXf> &blendshapeScaleMultiplier;
        const bool useParentSculptDeltas = false;
        //! Runtime closure values by closure name (see ExpressionRefinement::Refine); nullptr for none.
        const ClosureOverrides *closureOverrides = nullptr;
        const bool fixRotationForJointsFitting = true;
        dnac2::RigDefinitionBinaryStreamReader *rdfReader = nullptr;
        //! Meshes returned in JointsAndCBSCalculationOutputs::meshes, by name (an unknown name is an error); nullptr
        //! for the rig-type defaults (MetaHuman head, teeth and eyes; Fortnite the first three meshes the rig has).
        //! Without blendshape deltas these meshes are evaluated; with them, only the meshes that have deltas are
        //! evaluated and this list filters them, so a listed mesh without deltas is not returned.
        const std::vector<std::string> *meshNames = nullptr;
    };

    struct JointsAndCBSCalculationOutputs
    {
        Eigen::VectorXf &jointDeltas;
        std::map<std::string, Eigen::Matrix3Xf> &blendshapeDeltas;
        Eigen::VectorXf &jointDeltasForDnaCalib;
        std::vector<RigCalibration::CBSTuple> &CBSForDnaCalib;
        std::map<std::string, Eigen::Matrix3Xf> &meshes;
    };

    static std::map<std::string, std::pair<int, int>> ExpressionNameToRdfIndexMap(const std::vector<std::string> &expressionNames,
                                                                                  dnac2::RigDefinitionBinaryStreamReader *rdfReader);

    static std::pair<std::string, int> TargetExpressionNameAndIndexFromComplex(const std::string &cmxExprName,
                                                                               dnac2::RigDefinitionBinaryStreamReader *rdfReader);

    static std::pair<std::string, int> TargetExpressionNameAndIndexFromComplex(const int cmxExprIndex,
                                                                               dnac2::RigDefinitionBinaryStreamReader *rdfReader);

    static void SaveDependentExpressionsToJson(const std::string &filePath,
                                               const std::vector<std::string> &parentExpressions,
                                               const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
                                               dnac2::RigDefinitionBinaryStreamReader *rdfReader);

    static std::vector<std::string> CollectDependentExpressions(const std::vector<std::string> &parentExpressions,
                                                                dna::Reader *dnaResource,
                                                                dnac2::RigDefinitionBinaryStreamReader *rdfReader);

    static std::vector<std::string> CollectDependentExpressions(const std::vector<std::string> &parentExpressions,
                                                                const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
                                                                dnac2::RigDefinitionBinaryStreamReader *rdfReader);

    static std::vector<std::string> CollectUpstreamExpressions(const std::vector<std::string> &parentExpressions,
                                                               const std::vector<std::string> &allExpressions,
                                                               dna::Reader *dnaResource,
                                                               dnac2::RigDefinitionBinaryStreamReader *rdfReader);

    static std::vector<std::string> CollectUpstreamExpressions(const std::vector<std::string> &parentExpressions,
                                                               const std::vector<std::string> &allExpressions,
                                                               const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
                                                               dnac2::RigDefinitionBinaryStreamReader *rdfReader);

    //! Artist influence maps are partial by contract (§23.6). Both collectors below therefore read a
    //! missing key as silence and fall back to the structural rig walk, while a key that is present —
    //! including one whose list is empty — is honoured as an instruction.
    //!
    //! §26.18 removed the flags that used to force "artist or nothing" on a missing key. They existed
    //! only to keep unscoped dependents away from `PropagateDependents`' Cell 4, which no longer
    //! exists, and their survival made the fit and the write set disagree (§26.6).
    //!
    //! @param useOnlyPredefinedAsUpstreams Restores the pre-§26.18 rule for one caller: a missing key
    //!        yields NO upstreams at all instead of the structural walk. Defaults to `false`, so
    //!        §26.18's three-valued rule is what every caller gets unless it asks otherwise.
    //!
    //!        DELIBERATE DEVIATION FROM THE SOURCE COMMIT (deviation D24, port section 15.8.4b).
    //!        Only `DetermineExpressionsForUpdate` passes `true`, and only for a NON-corrective
    //!        database, because "artist or nothing" is what the main branch shipped here for as long as this
    //!        code has existed - `cab41581a` removed it and moved four of 62 non-corrective
    //!        scenarios (§15.8.4), which is the one thing this port promises not to do. Corrective
    //!        databases take the fork's rule, so the two paths differ by database type alone.
    static std::map<std::string, std::list<std::string>> CollectPredefinedUpstreamExpressionsRemoveParents(
        const std::vector<std::string> &parentExpressions,
        std::map<std::string, std::vector<std::string>> predefinedInfluencedExpressionsUpstream,
        const std::vector<std::string> &allExpressions,
        const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
        dnac2::RigDefinitionBinaryStreamReader *rdfReader,
        bool useOnlyPredefinedAsUpstreams = false);

    static std::map<std::string, std::list<std::string>> CollectPredefinedDependentExpressionsRemoveParents(
        const std::vector<std::string> &parentExpressions,
        std::map<std::string, std::vector<std::string>> predefinedInfluencedExpressionsDownstream,
        const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
        dnac2::RigDefinitionBinaryStreamReader *rdfReader);

    //! Builds the sculpt-delta parent map (recipient -> {maskParent, deltaParent}).
    //!
    //! @param useArtistDefinedScope  Selects the SCOPE SOURCE, and must be a pure function of the
    //!        calibration mode — never of data availability (see design §21.1). `true` for the SM
    //!        modes: upstream/downstream scope is read from the artist maps. `false` for the plain
    //!        modes: scope comes exclusively from the structural rig walk and the artist maps are
    //!        not consulted at all, so a plain mode produces the same result whether or not an
    //!        artist map exists, is empty, or is wrong.
    //!
    //!        §26.18 removed the two flags that used to refine behaviour within the artist-scoped
    //!        branch, making a missing artist key take the structural default everywhere.
    //!
    //! @param useOnlyPredefinedAsUpstreams Forwarded to the upstream collector; see its comment.
    //!        Defaults to `false` (§26.18's rule). D24 passes `true` from
    //!        `DetermineExpressionsForUpdate` for non-corrective databases only, which is the sole
    //!        place where the main branch's "artist or nothing" upstream rule is still in force.
    static void GetPredefinedUpstreamDownstreamParents(const std::vector<std::string> &fittedExpressionNames,
                                                       const std::vector<std::string> &allExpressionsNames,
                                                       std::map<std::string, std::vector<std::string>> &predefinedInfluencedExpressionsUpstream,
                                                       std::map<std::string, std::vector<std::string>> &predefinedInfluencedExpressionsDownstream,
                                                       const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
                                                       dnac2::RigDefinitionBinaryStreamReader *rdfReader,
                                                       std::map<std::string, std::vector<std::string>> &expressionParents,
                                                       std::map<std::string, std::vector<std::pair<std::string, std::string>>> &expressionMaskParents,
                                                       bool useArtistDefinedScope,
                                                       bool useOnlyPredefinedAsUpstreams = false);

    // get multipliers used for parent deltas (primarilly used to get multipliers for sticky and bite expressions)
    static std::map<std::string, std::map<std::string, float>> GetParentsSculptDeltasMultipliers(
        const std::map<std::string, std::vector<std::string>> &parents,
        dnac2::RigDefinitionBinaryStreamReader *rdfReader);


    static std::map<std::string, Eigen::VectorXf> CalibrateExpressionsAndSkinning(const std::shared_ptr<ModelData> &data,
                                                                                  const std::map<std::string, Eigen::VectorXf> &currentParams,
                                                                                  const RigCalibrationParams &params,
                                                                                  bool linearize = false);

    static std::map<std::string, Eigen::VectorXf> CalibrateExpressionsAndSkinning(const std::shared_ptr<ModelData> &data,
                                                                                  const std::map<std::string, Eigen::VectorXf> &currentParams,
                                                                                  const float rigCalibRegularization = 0.2,
                                                                                  bool linearize = false);

    static std::map<std::string, Eigen::VectorXf> CalibrateExpressionsParamsWithNeutral(const std::shared_ptr<ModelData> &data,
                                                                                        std::map<std::string, Eigen::VectorXf> fittedParameters,
                                                                                        float rigCalibRegularization);

    static void GetLinearSubspacePerRegionSeparateModels(const std::vector<std::pair<Eigen::VectorXf, Eigen::MatrixXf>> &expressionModes,
                                                         std::vector<Eigen::MatrixXf> &linearModelModes,
                                                         std::vector<Eigen::VectorXf> &linearModelMean);

    // G1c (added 2026-05-26): each Calibrate*WithFittedExpressions function takes a
    // pointer to the wrapper's expressionStates cache. The per-dependent / per-combo
    // projection inside reads live state from this cache (current PCA params for each
    // PSD addend or fitted descendant of a dependent) and writes the propagated value
    // back to the cache so subsequent (deeper-PSD) propagation work sees it.
    // The pointer is nullable to keep older call sites compiling; the propagation emits
    // CARBON_CRITICAL if it actually needs the cache and finds it null.
    //
    // §24.5 (added 2026-08-04): `optimizedThisRun` is every expression whose value the fit determined —
    // targets plus co-optimized addends, as reported by `ExpressionsFittingInputs::optimizedNames`.
    // Propagation skips exactly these and derives everything else. `fittedParameters` still supplies
    // the *scope* (which expressions' dependents to walk), which is the user's selection and a
    // different question from "who was optimized".
    static void CalibratePredefinedDownstreamAndUpstreamWithFittedExpressions(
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
        std::map<std::string, Eigen::VectorXf> *expressionStatesCache = nullptr);

    static void CalibratePredefinedDownstreamWithFittedExpressions(
        const std::map<std::string, Eigen::VectorXf> &fittedParameters,
        const std::set<std::string> &optimizedThisRun,
        std::map<std::string, std::vector<std::string>> predefinedInfluencedExpressionsDownstream,
        const float rigCalibRegularization,
        const std::shared_ptr<ModelData> &modelData,
        const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
        dnac2::RigDefinitionBinaryStreamReader *rdfReader,
        bool linearize,
        std::map<std::string, Eigen::VectorXf> &currentParameters,
        std::map<std::string, Eigen::VectorXf> *expressionStatesCache = nullptr);

    // collects dependent expressions, but will remove ones that are dependent from another expression in the list
    // for example, if both jaw_open and jaw_open_extreme_tgt are in the parent expressions, dependents for jaw_open will
    // not contain dependents for jaw_open_extreme_tgt as there is a more direct ancestor for them in the parent expressions
    static std::map<std::string, std::list<std::string>> CollectDependentExpressionsRemoveParents(const std::vector<std::string> &parentExpressions,
                                                                                                  const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
                                                                                                  dnac2::RigDefinitionBinaryStreamReader *rdfReader);

    static void CalibrateDependentExpressionsParamsWithFittedExpressions(const std::map<std::string, Eigen::VectorXf> &fittedParameters,
                                                                         const std::set<std::string> &optimizedThisRun,
                                                                         const float rigCalibRegularization,
                                                                         const std::shared_ptr<ModelData> &modelData,
                                                                         const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
                                                                         dnac2::RigDefinitionBinaryStreamReader *rdfReader,
                                                                         bool linearize,
                                                                         std::map<std::string, Eigen::VectorXf> &currentParameters,
                                                                         std::map<std::string, Eigen::VectorXf> *expressionStatesCache = nullptr);

    static std::map<std::string, std::list<std::string>> CollectUpstreamExpressionsRemoveParents(const std::vector<std::string> &parentExpressions,
                                                                                                 const std::vector<std::string> &allExpressions,
                                                                                                 const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
                                                                                                 dnac2::RigDefinitionBinaryStreamReader *rdfReader);

    static void CalibrateDownstreamAndUpstreamWithFittedExpressions(const std::map<std::string, Eigen::VectorXf> &fittedParameters,
                                                                    const std::set<std::string> &optimizedThisRun,
                                                                    const float rigCalibRegularization,
                                                                    const std::shared_ptr<ModelData> &modelData,
                                                                    const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
                                                                    dnac2::RigDefinitionBinaryStreamReader *rdfReader,
                                                                    bool linearize,
                                                                    std::map<std::string, Eigen::VectorXf> &currentParameters,
                                                                    std::map<std::string, Eigen::VectorXf> *expressionStatesCache = nullptr);

    static std::vector<SculptFittingState<float>> FitExpressions(const ExpressionsFittingInputs &input);

    //! §24 — the PCA-parameter lifecycle. Returns the map handed to the DNA write and to the
    //! sculpt-residual computation.
    //!
    //! @param fittedParameters  the user-selected targets and their fitted values. Defines the fit
    //!                          *scope* — whose dependents get walked — and refreshes the cache on the
    //!                          non-corrective path, where the legacy fit does not write it.
    //! @param optimizedThisRun  every expression the fit determined (targets ∪ co-optimized addends).
    //!                          Seeds the identity solve in the ALL modes and drives propagation's skip
    //!                          test. See `ExpressionsFittingInputs::optimizedNames`.
    static std::map<std::string, Eigen::VectorXf> CalibrateParametersWithFittedExpressions(
        const std::map<std::string, Eigen::VectorXf> &fittedParameters,
        const std::set<std::string> &optimizedThisRun,
        ParametersCalibrationInput &input);

    static std::map<std::string, std::map<std::string, Eigen::Matrix<float, 3, -1>>> CalculateSculptDeltas(
        const std::map<std::string, Eigen::VectorXf> &expressionModeParameters,
        SculptDeltasCalculationInput &input);

    static void CalibrateExpressionsParameters(const ExpressionsFittingInputs &expressionsFittingInputs,
                                               ParametersCalibrationInput &parametersCalibrationInput,
                                               SculptDeltasCalculationInput &sculptDeltasCalculationInput,
                                               std::map<std::string, std::map<std::string, Eigen::Matrix<float, 3, -1>>> &sculptDeltas,
                                               std::map<std::string, Eigen::VectorXf> &expressionModeParameters);

    static std::tuple<std::vector<std::string>,
                      std::map<std::string, std::vector<std::string>>,
                      std::map<std::string, std::vector<std::pair<std::string, std::string>>>,
                      std::map<std::string, std::map<std::string, float>>>
    DetermineExpressionsForUpdate(const std::vector<std::string> &fittedExpressions,
                                  const std::vector<std::string> &allExpressions,
                                  const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
                                  dnac2::RigDefinitionBinaryStreamReader *rdfReader,
                                  std::map<std::string, std::vector<std::string>> *predefinedInfluencedExpressionsUpstream,
                                  std::map<std::string, std::vector<std::string>> *predefinedInfluencedExpressionsDownstream,
                                  const RigCalibration::RigCalibrationMode &calibrationMode,
                                  bool isCorrectiveDb = false);

    /**
     * @brief Evaluates pca models based on input parameters to get joint and BS deltas. If the forceUpdate is false,
     * joints and BS delatas that already exist in the jointDeltas and blendshapeDeltas will not be updated
     *
     * Neutral and skinning models will not be evaluated, thus if they are in the models, we
     * will omit them from the output (currently, skinning is not in the expressions names, only neutral)
     *
     * When reconstructFromCorrectives is true, the models are assumed to contain corrective-only deltas
     * for target expressions (i.e., built with the --corrective flag). After evaluation, the main addend
     * contributions (from the PSD sum function) are added back to each target's corrective delta to
     * reconstruct the full target delta. rdfReader must be provided when reconstructFromCorrectives is true;
     * it supplies the PSD structure needed to look up addends and multipliers per target expression.
     */
    static void EvaluateModels(const std::shared_ptr<const ModelData> &modelData,
                               const std::map<std::string, Eigen::VectorXf> &expressionParameters,
                               dna::Reader *dnaReader,
                               std::map<std::string, Eigen::VectorXf> &jointDeltas,
                               std::map<std::string, std::map<std::string, Eigen::Matrix3Xf>> &blendshapeDeltas,
                               const bool forceUpdate = true,
                               const bool useExternThreadPool = false,
                               const std::shared_ptr<TaskThreadPool> &taskThreadPool = nullptr,
                               const bool reconstructFromCorrectives = false,
                               dnac2::RigDefinitionBinaryStreamReader *rdfReader = nullptr);

    //! Reconstruct the FULL-TARGET expression data (joint + blendshape deltas) for a single
    //! expression. For a non-corrective database this is exactly @c DecodeExpressionData (the
    //! model already stores the full target). For a corrective database it adds the PSD addend
    //! contributions on top of the target's own corrective delta, mirroring @c EvaluateModels'
    //! per-target reconstruction but for one expression (design §16.5 — G3/G4).
    //!
    //! @param addendParamsOverride Optional per-addend PCA params (e.g. the just-fitted
    //!        calibration state). Addends absent from the override (or when it is null) fall
    //!        back to their model's @c DefaultParameters() (population-mean output).
    static ExpressionData EvaluateExpressionFullTarget(
        const std::shared_ptr<const ModelData> &modelData,
        const std::string &exprName,
        const Eigen::VectorXf &params,
        dna::Reader *dnaReader,
        dnac2::RigDefinitionBinaryStreamReader *rdfReader,
        const std::map<std::string, Eigen::VectorXf> *addendParamsOverride = nullptr);

    //! Default regularization weight (lambda) for ingestion-time PCA fitting: the
    //! @c modelRegularization of the @c SculptFittingParams that @c IngestExpressionStatesFromDna
    //! fits with.
    //!
    //! Promoted from a hardcoded magic number to a named constant on 2026-06-16. The value
    //! 0.2f was chosen 2026-06-15 to bound pNorms for refinement-displaced expressions (§17.9);
    //! changing it now changes the parameters recovered from every DNA ingested afterwards.
    static constexpr float kDefaultIngestionRegularization = 0.2f;

    /**
     * @brief Recovers per-expression PCA parameters from a loaded DNA by inverse-fitting each
     *        expression's stored joint and corrective blendshape deltas against the corresponding
     *        IdentityBlendModel.
     *
     * Conceptual inverse of EvaluateModels. For each model name in `modelData->GetModelNames()`
     * (excluding neutral and skinning, which have no per-expression fit):
     *   1. Reads the expression's joint deltas (thread-safely) and per-mesh corrective blendshape
     *      deltas from the DNA.
     *   2. Repacks them into a (3 x modelDim) target matrix matching the IdentityBlendModel
     *      evaluation output layout (joint translations / rotations-in-degrees / scales, followed
     *      by per-mesh blendshape deltas in `GetMeshWithBlendshapeIndices` order).
     *   3. Runs the delta tensor through @p rigGeometry's forward path to obtain a target mesh,
     *      copies the per-expression @c IdentityBlendModel<float,-1> into an equivalent
     *      @c IdentityBlendModel<float,3> view, and fits @c p so that the rig's mesh under
     *      @c model->Evaluate(p) matches that target. Each worker thread clones @p rigGeometry to
     *      avoid GN-internal cache contention.
     *
     * The fit is in mesh-vertex space, never in delta space. A closed-form projection of the
     * deltas returns the in-subspace point nearest to them, which for the 47 expressions the
     * autorigging pipeline post-processes — lip and eye closure, collision avoidance — lies far
     * from the intended mesh, because those refined deltas are off the model's reachable
     * delta-subspace while the refined mesh is still on its reachable mesh-subspace (§17.9).
     *
     * A model with no blendshape columns is fitted through
     * @c SculptFittingOptimization::RegisterPoseJointsOnly, which asks the same mesh-space
     * question using the joints alone; everything else goes through the multi-mesh overload.
     *
     * Per-expression work is parallelized via TaskThreadPoolUtils.
     *
     * Used at DNA-load time to populate the `expressionStates` cache that downstream calibration
     * paths (G1b/G1c) read for parent/addend parameter lookups.
     *
     * @param modelData       Database descriptor providing the per-expression PCA models.
     * @param dnaCalibRig     Source of joint and corrective-BS deltas (read-only).
     * @param dnaReader       Source of mesh metadata (vertex counts, mesh names, blendshape-mesh list).
     * @param rdfReader       Required to resolve expression-name -> (RDF index, phase).
     * @param rigGeometry     Source of the rig forward path (skinning + per-mesh blendshapes).
     *                        Required; the fit has no delta-space alternative to fall back to.
     * @param regularization  L2 regularization weight, the @c modelRegularization of
     *                        @c SculptFittingParams. Default @c kDefaultIngestionRegularization.
     * @return Map of expressionName -> recovered PCA parameters. Neutral and skinning are excluded.
     *         Where fitting fails, the entry falls back to the model's DefaultParameters.
     */
    static std::map<std::string, Eigen::VectorXf> IngestExpressionStatesFromDna(
        const std::shared_ptr<const ModelData> &modelData,
        dnac2::Rig *dnaCalibRig,
        dna::Reader *dnaReader,
        dnac2::RigDefinitionBinaryStreamReader *rdfReader,
        const std::shared_ptr<const RigGeometry<float>> &rigGeometry,
        float regularization = kDefaultIngestionRegularization,
        const std::vector<std::string> &onlyTheseExpressions = {});

    static void CalculateJointsDeltasAndCBSWithSculptDeltas(JointsAndCBSCalculationInputs &inputs, JointsAndCBSCalculationOutputs &outputs);

    static std::pair<std::vector<std::string>, Eigen::VectorXf> DetermineFixedJoints(
        const std::string &expressionName,
        const std::map<std::string, Eigen::VectorXf> &allExpressionsJointDeltas,
        dnac2::RigDefinitionBinaryStreamReader *rdfReader,
        const std::shared_ptr<RigGeometry<float>> &rigGeometry,
        const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
        const int dof = 9);

    static std::vector<Affine<float, 3, 3>> CalculateJointsWorldTransformForExpression(const int expressionId,
                                                                                        const int phase,
                                                                                        const pma::ScopedPtr<dnac2::Rig> &dnaCalibRig,
                                                                                        const std::shared_ptr<RigGeometry<float>> &rigGeometry);

    // NOTE: joitn deltas are in the format that is used by RigGeometry (angles in rad), not in the format of dnaRigCalib (angles in deg)
    static std::vector<Affine<float, 3, 3>> CalculateJointsWorldTransformForExpression(const Eigen::VectorXf &jointDeltas,
                                                                                       const std::shared_ptr<RigGeometry<float>> &rigGeometry);

    static std::vector<Affine<float, 3, 3>> CalculateJointsLocalTransformFromWorld(const std::vector<Affine<float, 3, 3>> &jointsWorldTransforms,
                                                                                   const std::shared_ptr<RigGeometry<float>> &rigGeometry);

    static std::vector<Affine<float, 3, 3>> CalculateJointsLocalTransformFromBindPose(const std::shared_ptr<RigGeometry<float>> &rigGeometry);

    // repack joint deltas to appropriate vector format
    static Eigen::VectorXf RepackJointsLocalTransformToDnaCalibVector(const std::vector<Affine<float, 3, 3>> &jointsLocalTransforms,
                                                                      const std::shared_ptr<RigGeometry<float>> &rigGeometry);

    // repack joint deltas to appropriate vector format
    static Eigen::VectorXf RepackJointsLocalTransformToRigGeometryVector(const std::vector<Affine<float, 3, 3>> &jointsLocalTransforms,
                                                                         const std::shared_ptr<RigGeometry<float>> &rigGeometry);

    /**
     * @brief Converts the blendshape deltas (vector of matrices) into a vector of DiffData
     *
     * @param[in] input - blendshape delta matrices to be converted
     *
     * @return Vector of DiffDataMatrix that were initialized around the blendshape matrices
     */
    static std::pair<std::vector<int>, std::vector<DiffDataMatrix<float, 3, -1>>> BlendshapeDeltasToDiffDataMat(
        const std::map<std::string, Eigen::Matrix<float, 3, -1>> input,
        const std::shared_ptr<RigGeometry<float>> &rigGeometry);

    static Eigen::VectorXf ConvertJointDeltasToRigCalib2Input(const Eigen::VectorXf &input,
                                                              int numJoints);

    static VertexWeights<float> GetDefaultFittingMask(const std::string &expressionName,
                                                      const VertexWeights<float> &defultNeutralFittingMask,
                                                      const std::shared_ptr<ModelData> &modelData,
                                                      const std::vector<std::vector<int>> &m_vertexNeighbours,
                                                      const std::shared_ptr<const RigGeometry<float>> &rigGeometryArchetype,
                                                      dna::BinaryStreamReader *dnaReader,
                                                      dnac2::RigDefinitionBinaryStreamReader *rdfReader,
                                                      bool withBlendshapes = true);




    static std::map<std::string, std::map<std::string, Eigen::Matrix3Xf>> CalculateExpressionsAddSculptDeltasAndRefine(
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
        const bool useExternalThreadPool = false,
        const std::shared_ptr<TaskThreadPool> &threadPool = nullptr,
        //! Meshes returned per expression, by name (e.g. the autorigging "driving_meshes"); nullptr for the
        //! rig-type defaults (see JointsAndCBSCalculationInputs::meshNames).
        const std::vector<std::string> *meshNames = nullptr);

    //! Deprecated: forwards to the overload above. The lips/eyes values become defaults of the closures
    //! named "lips" and "eyes": they apply only where the closure's configuration sets no value (ClosureDefaultsFor);
    //! a joint-fitting iteration count of 0 means no default.
    static std::map<std::string, std::map<std::string, Eigen::Matrix3Xf>> CalculateExpressionsAddSculptDeltasAndRefine(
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
        const bool useExternalThreadPool = false,
        const std::shared_ptr<TaskThreadPool> &threadPool = nullptr,
        const std::vector<std::string> *meshNames = nullptr);
};

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
