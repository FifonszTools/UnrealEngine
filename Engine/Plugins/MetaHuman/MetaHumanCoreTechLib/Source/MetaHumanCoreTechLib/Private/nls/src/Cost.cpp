// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <nls/Cost.h>
#include <geo/Math.h>
#include <carbon/utils/TaskThreadPool.h>

#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

template <class T>
Eigen::VectorX<T> Cost<T>::Value() const
{
    if (m_costTerms.size() == 0)
    {
        return Vector<T>();
    }
    else if (m_costTerms.size() == 1)
    {
        if (m_costTerms[0].weight == T(1))
        {
            return m_costTerms[0].diffdata.Value();
        }
        const CostTerm& costTerm = m_costTerms[0];
        const T sqrtWeight = std::sqrt(costTerm.weight);
        return sqrtWeight * costTerm.diffdata.Value();
    }
    else
    {
        int offset = 0;
        Vector<T> values(Size());
        for (int i = 0; i < NumTerms(); ++i)
        {
            const int rows = int(m_costTerms[i].diffdata.Value().size());
            values.segment(offset, rows) = std::sqrt(m_costTerms[i].weight) * m_costTerms[i].diffdata.Value();
            offset += rows;
        }
        return values;
    }
}

template <class T>
DiffData<T> Cost<T>::CostToDiffData() const
{
    if (m_costTerms.size() == 0)
    {
        return DiffData<T>(Vector<T>());
    }

    if (m_costTerms.size() == 1)
    {
        if (m_costTerms[0].weight == T(1))
        {
            return m_costTerms[0].diffdata.Clone();
        }
        const CostTerm& costTerm = m_costTerms[0];
        const T sqrtWeight = std::sqrt(costTerm.weight);
        if (costTerm.diffdata.HasJacobian())
        {
            return DiffData<T>(sqrtWeight * costTerm.diffdata.Value(), costTerm.diffdata.Jacobian().Scale(sqrtWeight));
        }
        else
        {
            return DiffData<T>(sqrtWeight * costTerm.diffdata.Value());
        }
    }

    // Get total number of rows and the maximum column size. Remember that not all Jacobians
    // must have the same column size. However each column represents the same variable assuming
    // the mapping has been done with the same Context.
    int totalRows = 0;
    int startCol = std::numeric_limits<int>::max();
    int maxCols = 0;
    std::vector<int> rowOffsets;
    bool anyJacobian = false;
    for (const CostTerm& costTerm : m_costTerms)
    {
        rowOffsets.push_back(totalRows);
        totalRows += costTerm.diffdata.Size();
        if (costTerm.diffdata.HasJacobian())
        {
            maxCols = std::max<int>(costTerm.diffdata.Jacobian().Cols(), maxCols);
            startCol = std::min<int>(costTerm.diffdata.Jacobian().StartCol(), startCol);
            anyJacobian = true;
        }
    }

    // scale the values
    Vector<T> values(totalRows);
    for (int i = 0; i < NumTerms(); ++i)
    {
        values.segment(rowOffsets[i], m_costTerms[i].diffdata.Value().size()) = std::sqrt(m_costTerms[i].weight) * m_costTerms[i].diffdata.Value();
    }

    JacobianConstPtr<T> Jacobian;

    if (anyJacobian)
    {
        // The concatenation of the terms' Jacobians, written in one pass: per term the rows of its Jacobian, entries
        // in storage order, explicit zeros kept, columns up to maxCols. A weighted sparse term is scaled as
        // Jacobian::Scale does (sqrt(w) * value), a weighted dense term through Jacobian::Scale itself.

        //! One term's Jacobian, and the scale for its values.
        struct TermSource
        {
            SparseMatrixConstPtr<T> matrix;
            T scale = T(1);
            bool bScale = false;
        };
        std::vector<TermSource> sources(m_costTerms.size());
        for (int i = 0; i < NumTerms(); ++i)
        {
            const CostTerm& costTerm = m_costTerms[i];
            if (!costTerm.diffdata.HasJacobian())
            {
                continue;
            }
            if (costTerm.weight == T(1))
            {
                sources[i].matrix = costTerm.diffdata.Jacobian().AsSparseMatrix();
            }
            else if (costTerm.diffdata.Jacobian().IsSparse())
            {
                sources[i].matrix = costTerm.diffdata.Jacobian().AsSparseMatrix();
                sources[i].scale = std::sqrt(costTerm.weight);
                sources[i].bScale = true;
            }
            else
            {
                sources[i].matrix = costTerm.diffdata.Jacobian().Scale(std::sqrt(costTerm.weight))->AsSparseMatrix();
            }
            CARBON_ASSERT(sources[i].matrix->rows() == costTerm.diffdata.Size(), "rows of the jacobian need to match value size");
            CARBON_ASSERT(sources[i].matrix->cols() <= maxCols, "number of columns of a jacobian need to be at most the total number of columns");
        }

        SparseMatrixPtr<T> concatenatedJacobian = std::make_shared<SparseMatrix<T>>(totalRows, maxCols);
        int* outer = concatenatedJacobian->outerIndexPtr();
        int64_t totalNonZeros = 0;
        for (int i = 0; i < NumTerms(); ++i)
        {
            const int rows = m_costTerms[i].diffdata.Size();
            const SparseMatrix<T>* source = sources[i].matrix.get();
            for (int r = 0; r < rows; ++r)
            {
                outer[rowOffsets[i] + r] = int(totalNonZeros);
                if (source)
                {
                    totalNonZeros += source->isCompressed() ? int64_t(source->outerIndexPtr()[r + 1] - source->outerIndexPtr()[r])
                                                            : int64_t(source->innerNonZeroPtr()[r]);
                }
            }
        }
        if (totalNonZeros > int64_t(std::numeric_limits<int>::max()))
        {
            CARBON_CRITICAL("CostToDiffData: {} non-zeros exceed the range of the sparse storage index", totalNonZeros);
        }
        outer[totalRows] = int(totalNonZeros);
        concatenatedJacobian->resizeNonZeros(Eigen::Index(totalNonZeros));
        int* inner = concatenatedJacobian->innerIndexPtr();
        T* jacobianValues = concatenatedJacobian->valuePtr();

        // GlobalInstance may hand out a new pool object per call: hold it while it is used.
        const std::shared_ptr<TaskThreadPool> threadPool = TaskThreadPool::GlobalInstance(false);
        for (int i = 0; i < NumTerms(); ++i)
        {
            const SparseMatrix<T>* source = sources[i].matrix.get();
            if (!source)
            {
                continue;
            }
            const TermSource& termSource = sources[i];
            const int rowOffset = rowOffsets[i];
            auto copyRows = [&](int start, int end)
                {
                    for (int r = start; r < end; ++r)
                    {
                        int64_t position = outer[rowOffset + r];
                        for (typename SparseMatrix<T>::InnerIterator it(*source, r); it; ++it, ++position)
                        {
                            inner[position] = int(it.index());
                            jacobianValues[position] = termSource.bScale ? (termSource.scale * it.value()) : it.value();
                        }
                    }
                };
            // rows are copied independently, so the split does not change the result
            constexpr int RowsPerChunk = 2048;
            if (threadPool && (source->rows() > RowsPerChunk))
            {
                threadPool->ParallelForRange(int(source->rows()), RowsPerChunk, copyRows);
            }
            else
            {
                copyRows(0, int(source->rows()));
            }
        }
        Jacobian = std::make_shared<SparseJacobian<T>>(concatenatedJacobian, startCol);
    }

    return DiffData<T>(values, Jacobian);
}

template <class T>
bool Cost<T>::HasJacobian() const
{
    for (const auto& costTerm : m_costTerms)
    {
        if (!costTerm.diffdata.HasJacobian())
        {
            return false;
        }
    }
    return true;
}

template <class T>
int Cost<T>::Cols() const
{
    if (!HasJacobian())
    {
        CARBON_CRITICAL("cost terms do not contain a Jacobian");
    }
    int cols = 0;
    for (const auto& costTerm : m_costTerms)
    {
        cols = std::max<int>(cols, costTerm.diffdata.Jacobian().Cols());
    }
    return cols;
}

template <class T>
void Cost<T>::AddJx(Eigen::Ref<Eigen::VectorX<T>> result, const Eigen::Ref<const Eigen::VectorX<T>>& x, const T scale) const
{
    if (!HasJacobian())
    {
        CARBON_CRITICAL("cost terms do not contain a Jacobian");
    }
    if (int(result.size()) != Rows())
    {
        CARBON_CRITICAL("the result vector must match the size of the Cost terms");
    }
    if (int(x.size()) != Cols())
    {
        CARBON_CRITICAL("the input vector must match the number of variables of the cost terms");
    }

    int offset = 0;
    for (const auto& costTerm : m_costTerms)
    {
        const int rows = costTerm.diffdata.Jacobian().Rows();
        const int cols = costTerm.diffdata.Jacobian().Cols();
        costTerm.diffdata.Jacobian().AddJx(result.segment(offset, rows), x.segment(0, cols), (scale * std::sqrt(costTerm.weight)));
        offset += rows;
    }
}

template <class T>
void Cost<T>::AddJtx(Eigen::Ref<Eigen::VectorX<T>> result, const Eigen::Ref<const Eigen::VectorX<T>>& x, const T scale) const
{
    if (!HasJacobian())
    {
        CARBON_CRITICAL("cost terms do not contain a Jacobian");
    }
    if (int(x.size()) != Rows())
    {
        CARBON_CRITICAL("the result vector must match the number of variables of the cost terms");
    }
    if (int(result.size()) != Cols())
    {
        CARBON_CRITICAL("the input vector must match the size of the Cost terms: {} vs {}", int(result.size()), Cols());
    }

    int offset = 0;
    for (const auto& costTerm : m_costTerms)
    {
        const int rows = costTerm.diffdata.Jacobian().Rows();
        const int cols = costTerm.diffdata.Jacobian().Cols();
        costTerm.diffdata.Jacobian().AddJtx(result.segment(0, cols), x.segment(offset, rows), scale * std::sqrt(costTerm.weight));
        offset += rows;
    }
}

template <class T>
void Cost<T>::AddDenseJtJLower(Eigen::Ref<Eigen::Matrix<T, -1, -1>> JtJ, const T scale, TaskThreadPool* threadPool) const
{
    if (!HasJacobian())
    {
        CARBON_CRITICAL("cost terms do not contain a Jacobian");
    }

    for (const auto& costTerm : m_costTerms)
    {
        const int cols = costTerm.diffdata.Jacobian().Cols();
        costTerm.diffdata.Jacobian().AddDenseJtJLower(JtJ.block(0, 0, cols, cols), scale * costTerm.weight, threadPool);
    }
}

template <class T>
void Cost<T>::AddSparseJtJLower(std::vector<Eigen::Triplet<T>>& JtJ, const T scale) const
{
    if (!HasJacobian())
    {
        CARBON_CRITICAL("cost terms do not contain a Jacobian");
    }

    for (const auto& costTerm : m_costTerms)
    {
        costTerm.diffdata.Jacobian().AddSparseJtJLower(JtJ, scale * costTerm.weight);
    }
}

template class Cost<float>;
template class Cost<double>;

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
