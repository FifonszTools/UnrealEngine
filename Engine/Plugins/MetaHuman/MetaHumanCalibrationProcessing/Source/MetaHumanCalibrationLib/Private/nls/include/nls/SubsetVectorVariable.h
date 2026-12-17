// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <nls/Variable.h>

#include <vector>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

/**
 * A vector variable whose OUTPUT is a full-length vector but whose UPDATE optimizes only a SUBSET of the
 * entries (the "free" indices). The remaining entries are truly ELIMINATED from the solve — the local
 * Jacobian is (fullSize x freeCount), so the Gauss-Newton normal-equations system is freeCount-wide
 * rather than fullSize-wide.
 *
 * Contrast with VectorVariable::MakeIndividualIndicesConstant, which keeps the update dimension at the
 * full size and merely zeroes the locked columns — leaving a full-width J^T J with dead rows/cols. Use
 * this when only a small fraction of a large control vector is being optimized (e.g. ~45 global identity
 * controls out of ~1300 total), so the linear solve costs scale with the free count, not the total.
 *
 * Unbounded: no manifold projection. (Add bounds analogous to BoundedVectorVariable if ever needed.)
 */
template <class T>
class SubsetVectorVariable : public Variable<T>
{
public:
    //! @param fullValue the complete value vector (OutputDimension). @param freeIndices the indices that
    //! are optimized (UpdateDimension); every other entry stays fixed at its @p fullValue.
    SubsetVectorVariable(const Vector<T>& fullValue, std::vector<int> freeIndices)
        : Variable<T>((int)fullValue.size(), (int)freeIndices.size())
        , m_freeIndices(std::move(freeIndices))
    {
        // Checked once here, not in Update()/CalculateLocalJacobianMatrix(): those run every solver
        // iteration, and there an out-of-range index is an unchecked Eigen coefficient access (asserted
        // only in debug) and an out-of-range triplet row when the sparse Jacobian is assembled.
        for (const int index : m_freeIndices)
        {
            if ((index < 0) || (index >= (int)fullValue.size()))
            {
                CARBON_CRITICAL("SubsetVectorVariable: free index {} is outside [0, {})", index, (int)fullValue.size());
            }
        }
        // Stored as is: the non-projecting overload does not call the virtual ProjectToManifold() from this constructor.
        this->SetValue(fullValue);
    }

    const std::vector<int>& FreeIndices() const { return m_freeIndices; }

    void Set(const Vector<T>& value) override
    {
        this->SetValue(value.data(), value.size(), /*projectToManifold=*/true);
    }

    //! dx has UpdateDimension() == freeIndices.size(); each entry offsets its corresponding free index.
    void Update(const Vector<T>& dx) override
    {
        Vector<T> updated = this->Value();
        for (int i = 0; i < (int)m_freeIndices.size(); ++i)
        {
            updated[m_freeIndices[(size_t)i]] += dx[i];
        }
        this->SetValue(updated.data(), updated.size(), /*projectToManifold=*/true);
    }

    bool RealJacobian() override { return true; }

private:
    //! (fullSize x freeCount): free index m_freeIndices[i] maps to update column i.
    SparseMatrixConstPtr<T> CalculateLocalJacobianMatrix() override
    {
        auto jacobian = std::make_shared<SparseMatrix<T>>(this->OutputDimension(), this->UpdateDimension());
        std::vector<Eigen::Triplet<T>> triplets;
        triplets.reserve(m_freeIndices.size());
        for (int i = 0; i < (int)m_freeIndices.size(); ++i)
        {
            triplets.emplace_back(m_freeIndices[(size_t)i], i, T(1));
        }
        jacobian->setFromTriplets(triplets.begin(), triplets.end());
        return jacobian;
    }

    void ProjectToManifold(Vector<T>& /*value*/) override {}

private:
    std::vector<int> m_freeIndices;
};

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
