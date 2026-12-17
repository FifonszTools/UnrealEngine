// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/common/Pimpl.h>
#include <carbon/io/JsonIO.h>
#include <nls/Context.h>
#include <nls/DiffDataMatrix.h>
#include <nls/VectorVariable.h>

#include <string>
#include <vector>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

/**
 * IdentityBlendModel models the geometry of a face as
 * Vertices = MeanShape + sum_regions (B_region x_region)
 * where B_region is the linear model for a region, and x_region are the coefficients.
 */
template <class T, int D = 3>
class IdentityBlendModel
{
public:
    struct RegionData
    {
        std::string regionName;
        Eigen::Matrix<T, -1, -1> modes;
        Eigen::VectorXi vertexIDs;
        Eigen::VectorX<T> weights;
        std::vector<std::string> modeNames;
    };

public:
    IdentityBlendModel();
    ~IdentityBlendModel();
    IdentityBlendModel(IdentityBlendModel&& other);
    IdentityBlendModel(const IdentityBlendModel& other) = delete;
    IdentityBlendModel& operator=(IdentityBlendModel&& other);
    IdentityBlendModel& operator=(const IdentityBlendModel& other) = delete;

    std::shared_ptr<IdentityBlendModel> Reduce(const std::vector<int>& vertexIds) const;

    //! Keep only the first @p maxModesPerRegion PCA modes of each region (in-place), for a faster/smaller fit.
    //! <= 0 means no truncation. Rebuilds the blend-model matrix; callers must re-create dependent state.
    void TruncateModes(int maxModesPerRegion);

    //! Set the model data.
    //! @param buildSparseMatrix  When true (default), constructs the internal sparse
    //!   model matrix used by Evaluate(DiffData) and ModelMatrix(). When false, the
    //!   sparse matrix is not built, saving ~60% of per-model memory. The simple
    //!   Evaluate(Vector) overload falls back to per-region dense multiply + scatter.
    //!   Evaluate(DiffData) and ModelMatrix() require the sparse matrix — calling
    //!   them on a model built without it will dereference a null pointer.
    void SetModel(Eigen::Matrix<T, D, -1>&& mean, std::vector<RegionData>&& regionsData,
                  bool buildSparseMatrix = true);

    //! Controls whether LoadModelBinary() builds the internal sparse model matrix.
    //! Must be called before LoadModelBinary() to take effect. Default is true.
    void SetBuildSparseMatrix(bool build);

    /**
     * Set the joint channel. A dedicated region (index @p jointRegionIndex) holds the joint
     * pseudo-vertices, and @p skinWeights (mesh x joints) is the in-model skinning operator that lets
     * joint deltas pull the mesh at evaluation time. Body/unified models only; face models leave this
     * unset (jointRegionIndex == -1) so serialization stays v1 and behavior is unchanged.
     */
    void SetJointChannel(int numJoints, std::vector<std::string> jointNames, int jointRegionIndex, Eigen::SparseMatrix<T> skinWeights);

    //! @returns true if the model carries a joint channel + skinning operator.
    bool HasJointChannel() const;

    //! @returns the number of joints in the joint channel (0 if none).
    int NumJoints() const;

    //! @returns the joint names of the joint channel.
    const std::vector<std::string>& JointNames() const;

    //! @returns the region index of the dedicated joint region (-1 if none).
    int JointRegionIndex() const;

    //! @returns the skinning weights (mesh x joints, column-major) used to pull mesh vertices with joint deltas.
    const Eigen::SparseMatrix<T>& SkinWeights() const;

    // void UpdateModelWithScale(const Eigen::VectorX<T>& perRegionScale, const std::vector<bool>& scaleIds);

    /**
     * Loads the identity blend model from a json file of the following format:
     *
     * format of identity_model.json:
     * {
     *   'mean': [-1xN matrix of the model]
     *   'regions': {
     *      'region name': {
     *          'vertex_ids': [list of vertex indices],
     *          'weights': [weights per vertex],
     *          'modes': (-1 * num vertexIDs in region, num modes), // the modes still need to be multiplied by the weights
     *           'mode names': [mode 1, mode 2, ...] (optional)
     *       }, ...
     *    }
     * }
     *
     * Note that the weights for a region are also integrated into the PCA model of each region, so there is
     * no need to apply the weights to the model.
     */

    //! Load model from json file
    void LoadModelJson(const std::string& identityModelFile);

    //! Load model from JsonElement object
    void LoadModelJson(const TITAN_NAMESPACE::JsonElement& identityJson);

    //! Save model to json file
    void SaveModelJson(const std::string& identityModelFile) const;

    //! @returns the model as JsonElement object
    TITAN_NAMESPACE::JsonElement SaveModelJson() const;

    //! Save model to binary file
    void SaveModelBinary(const std::string& filename) const;

    //! Load model from binary file
    bool LoadModelBinary(const std::string& identityModelFile);

    //! @returns the number of parameters of the model
    int NumParameters() const;

    //! @returns the number of regions in the model
    int NumRegions() const;

    //! @returns the number of vertices in the model
    int NumVertices() const;

    //! @returns default parameters resulting in an average face
    Vector<T> DefaultParameters() const;

    //! @returns the base shape
    const Eigen::Matrix<T, D, -1>& Base() const;

    //! @returns the model matrix
    SparseMatrixConstPtr<T> ModelMatrix() const;

    //! @returns the evaluated model for the parameters
    Eigen::Matrix<T, D, -1> Evaluate(const Vector<T>& parameters) const;

    //! @returns the evaluated model for the parameters
    DiffDataMatrix<T, D, -1> Evaluate(const DiffData<T>& parameters) const;

    //! @returns evaluates the regularization on the parameters
    DiffData<T> EvaluateRegularization(const DiffData<T>& parameters) const;

    //! @returns the name of the region at index @p regionIndex in the model.
    const std::string& RegionName(int regionIndex) const;

    //! @returns the name of the modes for a certain region.
    const std::vector<std::string>& ModeNames(int regionIndex) const;

    //! @returns for each region the indeces [startIndex, endIndex) in the parameter array.
    const std::vector<std::pair<int, int>>& RegionRanges() const;

    //! @returns the vertex ids used for a certain region.
    const Eigen::VectorXi& RegionVertexIds(int regionIndex) const;

    //! @returns the blending weights for a certain region.
    const Eigen::VectorX<T>& RegionWeights(int regionIndex) const;

    //! @returns the mode matrix for a certain region.
    const Eigen::Matrix<T, -1, -1>& RegionModes(int regionIndex) const;

private:
    void UpdateBlendModelMatrix();

private:
    struct Private;
    TITAN_NAMESPACE::Pimpl<Private> m;
};

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
