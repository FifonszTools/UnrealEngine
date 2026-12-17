// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <nls/math/ParallelBLAS.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <vector>
#include <carbon/utils/TaskThreadPool.h>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

namespace
{

/**
 * Throws unless a sparse matrix of numNonZeros entries fits Eigen's storage index, before the counts are written as
 * storage indices.
 * @param numNonZeros The number of entries.
 * @param what The function, for the message.
 */
template <class StorageIndex>
void CheckNonZeros(int64_t numNonZeros, const char* what)
{
    if (numNonZeros > int64_t(std::numeric_limits<StorageIndex>::max()))
    {
        CARBON_CRITICAL("{}: {} non-zeros exceed the range of the sparse storage index", what, numNonZeros);
    }
}

/**
 * Scratch buffers for the chunks of one parallel call. A chunk takes a buffer, or a new one when none is free, and
 * gives it back when it is done, so a call makes about one buffer per thread that runs its chunks and frees them all
 * when it returns. A chunk that throws drops its buffer instead of giving it back.
 */
template <class Scratch>
class ScratchBuffers
{
public:
    /**
     * Takes a free buffer, or makes one.
     * @return The buffer, owned by the caller until it is given back.
     */
    std::unique_ptr<Scratch> Take()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_free.empty())
        {
            return std::make_unique<Scratch>();
        }
        std::unique_ptr<Scratch> scratch = std::move(m_free.back());
        m_free.pop_back();
        return scratch;
    }

    /**
     * Gives a buffer back for the next chunk.
     * @param scratch The buffer, in the state the next chunk expects.
     */
    void GiveBack(std::unique_ptr<Scratch> scratch)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_free.push_back(std::move(scratch));
    }

private:
    std::mutex m_mutex;
    std::vector<std::unique_ptr<Scratch>> m_free;
};

/**
 * Per-row scratch of a sparse product: which columns a row touched, and their sums. The mask is all zero between
 * rows.
 */
template <class T>
struct SparseRowScratch
{
    std::vector<char> mask;
    std::vector<T> sums;
    std::vector<int> columns;

    /**
     * Sizes the buffers for rows of numColumns columns.
     * @param numColumns The number of columns.
     */
    void Reserve(int numColumns)
    {
        if (mask.size() < static_cast<size_t>(numColumns))
        {
            mask.assign(static_cast<size_t>(numColumns), 0);
            sums.resize(static_cast<size_t>(numColumns));
        }
    }
};

/**
 * Runs chunkFunction for every chunk, on the pool or serially.
 * @param taskThreadPool The pool, or nullptr to run the chunks serially.
 * @param numChunks The number of chunks.
 * @param chunkFunction Called with each chunk index.
 */
void RunChunks(TaskThreadPool* taskThreadPool, int numChunks, const std::function<void(int)>& chunkFunction)
{
    if (taskThreadPool)
    {
        taskThreadPool->RunChunksAndWait(numChunks, chunkFunction);
    }
    else
    {
        for (int chunk = 0; chunk < numChunks; ++chunk)
        {
            chunkFunction(chunk);
        }
    }
}

/**
 * Runs rangeFunction over [0, numItems) in ranges of grainSize items, on the pool or serially in one range.
 * @param taskThreadPool The pool, or nullptr to run serially.
 * @param numItems The number of items.
 * @param grainSize The number of items per range on the pool.
 * @param rangeFunction Called with each range [start, end).
 */
void RunRanges(TaskThreadPool* taskThreadPool, int numItems, int grainSize, const std::function<void(int, int)>& rangeFunction)
{
    if (taskThreadPool)
    {
        taskThreadPool->ParallelForRange(numItems, grainSize, rangeFunction);
    }
    else if (numItems > 0)
    {
        rangeFunction(0, numItems);
    }
}

/**
 * The number of chunks for work split by thread: one per thread of the pool, at most maxChunks and numItems, and at
 * least 1.
 * @param taskThreadPool The pool, or nullptr for serial work.
 * @param numItems The number of items to split.
 * @param maxChunks The largest number of chunks.
 * @return The number of chunks.
 */
int ChunksPerThread(TaskThreadPool* taskThreadPool, int numItems, int maxChunks)
{
    const int numThreads = taskThreadPool ? static_cast<int>(taskThreadPool->NumThreads()) : 1;
    return std::max(1, std::min({ numThreads, maxChunks, numItems }));
}

} // namespace

/**
 * Method to calculate out = A * x + b with explicit multi-threading. It is only used in case MKL is not available, as MKL will
 * perform multi-threading for matrix multiplication.
 */
template <class T>
void ParallelNoAliasGEMV(Eigen::Ref<Eigen::Matrix<T, -1, 1>, 0, Eigen::InnerStride<1>> out,
                         const Eigen::Ref<const Eigen::Matrix<T, -1, 1>, 0, Eigen::InnerStride<1>>& b,
                         const Eigen::Ref<const Eigen::Matrix<T, -1, -1,
                                                              Eigen::RowMajor>,
                                          0, Eigen::OuterStride<-1>>& A,
                         const Eigen::Ref<const Eigen::Matrix<T, -1, 1>, 0, Eigen::InnerStride<1>>& x,
                         TaskThreadPool* taskThreadPool)
{
    CARBON_PRECONDITION(out.size() == b.size(), "Size of output ({}) does not match size of b ({})", out.size(), b.size());
    CARBON_PRECONDITION(A.rows() == b.size(), "Number of rows of A ({}) does not match size of b ({})", A.rows(), b.size());
    CARBON_PRECONDITION(A.cols() == x.size(), "Number of columns of A ({}) does not match size of x ({}).", A.cols(), x.size());

    #if defined(EIGEN_USE_BLAS)
    // use BLAS if available
    out.noalias() = A * x + b;
    #else

    if (taskThreadPool && (A.rows() > 1000))
    {
        const int numAvailableThreads = std::max(int(taskThreadPool->NumThreads()), 1);
        const int blockSize = int(A.rows()) / numAvailableThreads;
        const int lastBlockSize = int(A.rows()) - (numAvailableThreads - 1) * blockSize;

        TaskFutures taskFutures;
        taskFutures.Reserve(numAvailableThreads);
        for (int ri = 0; ri < numAvailableThreads; ++ri)
        {
            taskFutures.Add(taskThreadPool->AddTask(std::bind([&](int r){
                    const int rb = (r == numAvailableThreads - 1) ? lastBlockSize : blockSize;
                    out.segment(r * blockSize, rb).noalias() = b.segment(r * blockSize, rb) + A.block(r * blockSize, 0, rb, A.cols()) * x;
                }, ri)));
        }
        taskFutures.Wait();
    }
    else
    {
        out.noalias() = A * x + b;
    }
    #endif
}

/**
 * Method to calculate the lower triangular matrix of AtA with multi-threading. It is only used in case MKL is not available, as MKL will
 * perform multi-threading for matrix multiplication.
 * AtA.triangularView<Eigen::Lower>() += scale * A.transpose() * A
 */
template <class T>
void ParallelAtALowerAdd(Eigen::Ref<Eigen::Matrix<T, -1, -1>> AtA,
                         const Eigen::Ref<const Eigen::Matrix<T, -1, -1, Eigen::RowMajor>, 0, Eigen::OuterStride<-1>>& A,
                         TaskThreadPool* taskThreadPool)
{
    CARBON_PRECONDITION(AtA.rows() == AtA.cols(), "AtA is not square: {}x{}", AtA.rows(), AtA.cols());
    CARBON_PRECONDITION(AtA.rows() == A.cols(), "Number of columns of A ({}) does not match AtA ({})", A.cols(), AtA.cols());

    #if defined(EIGEN_USE_BLAS)
    // use BLAS if available
    AtA.template triangularView<Eigen::Lower>() += A.transpose() * A;
    #else

    if (taskThreadPool && (A.rows() > 1000))
    {
        const int numAvailableThreads = std::max(int(taskThreadPool->NumThreads()), 1);
        // to calculate the lower triangular matrix in blocks we require n * (n + 1) / 2 threads, where n is the split in row/col of AtA
        const int numSplits = std::max(int((-1.0f + sqrt(1.0f + 8.0f * float(numAvailableThreads))) / 2.0f), 1);
        const int blockSize = int(AtA.rows()) / numSplits;
        const int lastBlockSize = int(AtA.rows()) - (numSplits - 1) * blockSize;

        TaskFutures taskFutures;
        taskFutures.Reserve(numSplits * (numSplits + 1) / 2);
        for (int ri = 0; ri < numSplits; ++ri)
        {
            for (int ci = 0; ci <= ri; ++ci)
            {
                taskFutures.Add(taskThreadPool->AddTask(std::bind([&](int r, int c){
                        const int rb = (r == numSplits - 1) ? lastBlockSize : blockSize;
                        const int cb = (c == numSplits - 1) ? lastBlockSize : blockSize;
                        if (r == c)
                        {
                            AtA.block(r * blockSize, c * blockSize, rb,
                                      cb).template triangularView<Eigen::Lower>() +=
                                A.block(0, r * blockSize, A.rows(), rb).transpose() * A.block(0, c * blockSize, A.rows(), cb);
                        }
                        else
                        {
                            AtA.block(r * blockSize, c * blockSize, rb,
                                      cb).noalias() += A.block(0, r * blockSize, A.rows(), rb).transpose() * A.block(0, c * blockSize, A.rows(), cb);
                        }
                    }, ri, ci)));
            }
        }
        taskFutures.Wait();
    }
    else
    {
        AtA.template triangularView<Eigen::Lower>() += A.transpose() * A;
    }
    #endif
}

/**
 * Method to calculate the lower triangular matrix of scaled AtA with multi-threading. It is only used in case MKL is not available, as MKL will
 * perform multi-threading for matrix multiplication.
 * AtA.triangularView<Eigen::Lower>() += scale * A.transpose() * A
 */
template <class T>
void ParallelAtALowerAdd(Eigen::Ref<Eigen::Matrix<T, -1, -1>> AtA,
                         const Eigen::Ref<const Eigen::Matrix<T, -1, -1, Eigen::RowMajor>, 0, Eigen::OuterStride<-1>>& A,
                         T scale,
                         TaskThreadPool* taskThreadPool)
{
    CARBON_PRECONDITION(AtA.rows() == AtA.cols(), "AtA is not square: {}x{}", AtA.rows(), AtA.cols());
    CARBON_PRECONDITION(AtA.rows() == A.cols(), "Number of columns of A ({}) does not match AtA ({})", A.cols(), AtA.cols());

    #if defined(EIGEN_USE_BLAS)
    // use BLAS if available
    AtA.template triangularView<Eigen::Lower>() += scale * (A.transpose() * A);
    #else

    if (taskThreadPool && (A.rows() > 1000))
    {
        const int numAvailableThreads = std::max(int(taskThreadPool->NumThreads()), 1);
        // to calculate the lower triangular matrix in blocks we require n * (n + 1) / 2 threads, where n is the split in row/col of AtA
        const int numSplits = std::max(int((-1.0f + sqrt(1.0f + 8.0f * float(numAvailableThreads))) / 2.0f), 1);
        const int blockSize = int(AtA.rows()) / numSplits;
        const int lastBlockSize = int(AtA.rows()) - (numSplits - 1) * blockSize;

        TaskFutures taskFutures;
        taskFutures.Reserve(numSplits * (numSplits + 1) / 2);
        for (int ri = 0; ri < numSplits; ++ri)
        {
            for (int ci = 0; ci <= ri; ++ci)
            {
                taskFutures.Add(taskThreadPool->AddTask(std::bind([&](int r, int c){
                        const int rb = (r == numSplits - 1) ? lastBlockSize : blockSize;
                        const int cb = (c == numSplits - 1) ? lastBlockSize : blockSize;
                        if (r == c)
                        {
                            AtA.block(r * blockSize, c * blockSize, rb,
                                      cb).template triangularView<Eigen::Lower>() += scale *
                                (A.block(0, r * blockSize, A.rows(), rb).transpose() * A.block(0, c * blockSize, A.rows(), cb));
                        }
                        else
                        {
                            AtA.block(r * blockSize, c * blockSize, rb,
                                      cb).noalias() += scale * (A.block(0, r * blockSize, A.rows(), rb).transpose() * A.block(0, c * blockSize, A.rows(), cb));
                        }
                    }, ri, ci)));
            }
        }
        taskFutures.Wait();
    }
    else
    {
        AtA.template triangularView<Eigen::Lower>() += scale * (A.transpose() * A);
    }
    #endif
}

template <class T>
void ParallelAtALower(Eigen::Ref<Eigen::Matrix<T, -1, -1>> AtA,
                      const Eigen::Ref<const Eigen::Matrix<T, -1, -1, Eigen::RowMajor>, 0, Eigen::OuterStride<-1>>& A,
                      TaskThreadPool* taskThreadPool)
{
    CARBON_PRECONDITION(AtA.rows() == AtA.cols(), "AtA is not square: {}x{}", AtA.rows(), AtA.cols());
    CARBON_PRECONDITION(AtA.rows() == A.cols(), "Number of columns of A ({}) does not match AtA ({})", A.cols(), AtA.cols());

    #if defined(EIGEN_USE_BLAS)
    // use BLAS if available
    AtA.template triangularView<Eigen::Lower>() = A.transpose() * A;
    #else

    if (taskThreadPool && (A.rows() > 1000))
    {
        const int numAvailableThreads = std::max(int(taskThreadPool->NumThreads()), 1);
        // to calculate the lower triangular matrix in blocks we require n * (n + 1) / 2 threads, where n is the split in row/col of AtA
        const int numSplits = std::max(int((-1.0f + sqrt(1.0f + 8.0f * float(numAvailableThreads))) / 2.0f), 1);
        const int blockSize = int(AtA.rows()) / numSplits;
        const int lastBlockSize = int(AtA.rows()) - (numSplits - 1) * blockSize;

        TaskFutures taskFutures;
        taskFutures.Reserve(numSplits * (numSplits + 1) / 2);
        for (int ri = 0; ri < numSplits; ++ri)
        {
            for (int ci = 0; ci <= ri; ++ci)
            {
                taskFutures.Add(taskThreadPool->AddTask(std::bind([&](int r, int c){
                        const int rb = (r == numSplits - 1) ? lastBlockSize : blockSize;
                        const int cb = (c == numSplits - 1) ? lastBlockSize : blockSize;
                        if (r == c)
                        {
                            AtA.block(r * blockSize, c * blockSize, rb,
                                      cb).template triangularView<Eigen::Lower>() =
                                A.block(0, r * blockSize, A.rows(), rb).transpose() * A.block(0, c * blockSize, A.rows(), cb);
                        }
                        else
                        {
                            AtA.block(r * blockSize, c * blockSize, rb,
                                      cb).noalias() = A.block(0, r * blockSize, A.rows(), rb).transpose() * A.block(0, c * blockSize, A.rows(), cb);
                        }
                    }, ri, ci)));
            }
        }
        taskFutures.Wait();
    }
    else
    {
        AtA.template triangularView<Eigen::Lower>() = A.transpose() * A;
    }
    #endif
}

template void ParallelNoAliasGEMV(Eigen::Ref<Eigen::Matrix<float, -1, 1>, 0, Eigen::InnerStride<1>> out, const Eigen::Ref<const Eigen::Matrix<float, -1, 1>, 0, Eigen::InnerStride<1>>& b,
                                  const Eigen::Ref<const Eigen::Matrix<float, -1, -1, Eigen::RowMajor>, 0, Eigen::OuterStride<-1>>& A,
                                  const Eigen::Ref<const Eigen::Matrix<float, -1, 1>, 0, Eigen::InnerStride<1>>& x, TaskThreadPool* taskThreadPool);
template void ParallelNoAliasGEMV(Eigen::Ref<Eigen::Matrix<double, -1, 1>, 0, Eigen::InnerStride<1>> out, const Eigen::Ref<const Eigen::Matrix<double, -1, 1>, 0, Eigen::InnerStride<1>>& b,
                                  const Eigen::Ref<const Eigen::Matrix<double, -1, -1, Eigen::RowMajor>, 0, Eigen::OuterStride<-1>>& A,
                                  const Eigen::Ref<const Eigen::Matrix<double, -1, 1>, 0, Eigen::InnerStride<1>>& x, TaskThreadPool* taskThreadPool);
template void ParallelAtALowerAdd(Eigen::Ref<Eigen::Matrix<float, -1, -1>> AtA, const Eigen::Ref<const Eigen::Matrix<float, -1, -1, Eigen::RowMajor>, 0,
                                                                                                 Eigen::OuterStride<-1>>& A, TaskThreadPool* taskThreadPool);
template void ParallelAtALowerAdd(Eigen::Ref<Eigen::Matrix<double, -1, -1>> AtA, const Eigen::Ref<const Eigen::Matrix<double, -1, -1, Eigen::RowMajor>, 0,
                                                                                                  Eigen::OuterStride<-1>>& A, TaskThreadPool* taskThreadPool);
template void ParallelAtALowerAdd(Eigen::Ref<Eigen::Matrix<float, -1, -1>> AtA, const Eigen::Ref<const Eigen::Matrix<float, -1, -1, Eigen::RowMajor>, 0,
                                                                                                 Eigen::OuterStride<-1>>& A, float scale, TaskThreadPool* taskThreadPool);
template void ParallelAtALowerAdd(Eigen::Ref<Eigen::Matrix<double, -1, -1>> AtA, const Eigen::Ref<const Eigen::Matrix<double, -1, -1, Eigen::RowMajor>, 0,
                                                                                                  Eigen::OuterStride<-1>>& A, double scale, TaskThreadPool* taskThreadPool);
template void ParallelAtALower(Eigen::Ref<Eigen::Matrix<float, -1, -1>> AtA, const Eigen::Ref<const Eigen::Matrix<float, -1, -1, Eigen::RowMajor>, 0,
                                                                                              Eigen::OuterStride<-1>>& A, TaskThreadPool* taskThreadPool);
template void ParallelAtALower(Eigen::Ref<Eigen::Matrix<double, -1, -1>> AtA, const Eigen::Ref<const Eigen::Matrix<double, -1, -1, Eigen::RowMajor>, 0,
                                                                                               Eigen::OuterStride<-1>>& A, TaskThreadPool* taskThreadPool);

template <class T>
bool ParallelSparseProduct(const Eigen::SparseMatrix<T, Eigen::RowMajor>& A,
                           const Eigen::SparseMatrix<T, Eigen::RowMajor>& B,
                           Eigen::SparseMatrix<T, Eigen::RowMajor>& C)
{
    using RowMajorMatrix = Eigen::SparseMatrix<T, Eigen::RowMajor>;
    using StorageIndex = typename RowMajorMatrix::StorageIndex;
    if ((&C == &A) || (&C == &B) || (A.rows() < 2) || (B.rows() == 0) || (A.cols() != B.rows()))
    {
        return false;
    }
    // multiply-adds, estimated from the mean row of B
    const double work = double(A.nonZeros()) * double(B.nonZeros()) / double(B.rows());
    constexpr double workPerChunk = 1.0e5;
    if (work < 2.0 * workPerChunk)
    {
        return false;
    }
    // GlobalInstance may hand out a new pool object per call: hold it for the whole product.
    const std::shared_ptr<TaskThreadPool> threadPool = TaskThreadPool::GlobalInstance(false);
    TaskThreadPool* taskThreadPool = threadPool.get();
    if (!taskThreadPool)
    {
        return false;
    }

    const int numRows = int(A.rows());
    const int numCols = int(B.cols());
    const int numChunks = int(std::clamp<double>(work / workPerChunk, 2.0, std::min(256.0, double(numRows))));
    auto chunkRowBegin = [numRows, numChunks](int chunk) { return int(int64_t(numRows) * chunk / numChunks); };

    // Two passes over the rows: the first counts each row's distinct columns, so that the second writes the sums
    // straight into C.
    ScratchBuffers<SparseRowScratch<T>> scratchBuffers;
    C.resize(numRows, numCols);
    StorageIndex* outer = C.outerIndexPtr();
    auto forRows = [&](bool bValues)
        {
            taskThreadPool->RunChunksAndWait(numChunks, [&](int chunkIndex)
                {
                    std::unique_ptr<SparseRowScratch<T>> scratch = scratchBuffers.Take();
                    scratch->Reserve(numCols);
                    std::vector<char>& rowMask = scratch->mask;
                    std::vector<T>& rowSums = scratch->sums;
                    std::vector<int>& rowColumns = scratch->columns;
                    for (int i = chunkRowBegin(chunkIndex); i < chunkRowBegin(chunkIndex + 1); ++i)
                    {
                        rowColumns.clear();
                        for (typename RowMajorMatrix::InnerIterator itA(A, i); itA; ++itA)
                        {
                            const T y = itA.value();
                            for (typename RowMajorMatrix::InnerIterator itB(B, itA.index()); itB; ++itB)
                            {
                                const int m = int(itB.index());
                                if (!rowMask[static_cast<size_t>(m)])
                                {
                                    rowColumns.push_back(m);
                                    rowMask[static_cast<size_t>(m)] = 1;
                                    if (bValues)
                                    {
                                        rowSums[static_cast<size_t>(m)] = itB.value() * y;
                                    }
                                }
                                else if (bValues)
                                {
                                    rowSums[static_cast<size_t>(m)] += itB.value() * y;
                                }
                            }
                        }
                        if (!bValues)
                        {
                            outer[i + 1] = StorageIndex(rowColumns.size());
                        }
                        else
                        {
                            if (rowColumns.size() * 16 < static_cast<size_t>(numCols))
                            {
                                std::sort(rowColumns.begin(), rowColumns.end());
                            }
                            else
                            {
                                // dense row: collect the touched columns in order
                                rowColumns.clear();
                                for (int m = 0; m < numCols; ++m)
                                {
                                    if (rowMask[static_cast<size_t>(m)])
                                    {
                                        rowColumns.push_back(m);
                                    }
                                }
                            }
                            int64_t position = outer[i];
                            for (const int m : rowColumns)
                            {
                                C.innerIndexPtr()[position] = StorageIndex(m);
                                C.valuePtr()[position] = rowSums[static_cast<size_t>(m)];
                                ++position;
                            }
                        }
                        for (const int m : rowColumns)
                        {
                            rowMask[static_cast<size_t>(m)] = 0;
                        }
                    }
                    scratchBuffers.GiveBack(std::move(scratch));
                });
        };
    try
    {
        forRows(/*bValues=*/false);
        outer[0] = 0;
        int64_t numNonZeros = 0;
        for (int i = 0; i < numRows; ++i)
        {
            numNonZeros += int64_t(outer[i + 1]);
            CheckNonZeros<StorageIndex>(numNonZeros, "ParallelSparseProduct");
            outer[i + 1] = StorageIndex(numNonZeros);
        }
        C.resizeNonZeros(Eigen::Index(outer[numRows]));
        forRows(/*bValues=*/true);
    }
    catch (...)
    {
        // a half-written C is not a valid matrix
        C = RowMajorMatrix();
        throw;
    }
    return true;
}

template bool ParallelSparseProduct(const Eigen::SparseMatrix<float, Eigen::RowMajor>& A, const Eigen::SparseMatrix<float, Eigen::RowMajor>& B,
                                    Eigen::SparseMatrix<float, Eigen::RowMajor>& C);
template bool ParallelSparseProduct(const Eigen::SparseMatrix<double, Eigen::RowMajor>& A, const Eigen::SparseMatrix<double, Eigen::RowMajor>& B,
                                    Eigen::SparseMatrix<double, Eigen::RowMajor>& C);

template <class T>
void ParallelSparseTranspose(const Eigen::SparseMatrix<T, Eigen::RowMajor>& A,
                             Eigen::SparseMatrix<T, Eigen::RowMajor>& At,
                             TaskThreadPool* taskThreadPool)
{
    using RowMajorMatrix = Eigen::SparseMatrix<T, Eigen::RowMajor>;
    using StorageIndex = typename RowMajorMatrix::StorageIndex;
    CARBON_PRECONDITION(&A != &At, "the transpose cannot be written in place");
    const int numRows = int(A.rows());
    const int numCols = int(A.cols());
    // Each chunk has a counter per column of A, so there is one chunk per thread.
    const int numChunks = ChunksPerThread(taskThreadPool, numRows, 64);
    auto chunkBegin = [numRows, numChunks](int chunk) { return int(int64_t(numRows) * chunk / numChunks); };

    // positions[chunk * numCols + col]: first the count of the chunk's entries in col, then their write position
    std::vector<StorageIndex> positions(static_cast<size_t>(numChunks) * static_cast<size_t>(numCols), 0);
    RunChunks(taskThreadPool, numChunks, [&](int chunk)
        {
            StorageIndex* counts = positions.data() + static_cast<size_t>(chunk) * static_cast<size_t>(numCols);
            for (int row = chunkBegin(chunk); row < chunkBegin(chunk + 1); ++row)
            {
                for (typename RowMajorMatrix::InnerIterator it(A, row); it; ++it)
                {
                    ++counts[it.index()];
                }
            }
        });

    // the storage is allocated before the offsets are written, so a failed allocation leaves At consistent
    At.resize(numCols, numRows);
    At.resizeNonZeros(Eigen::Index(A.nonZeros()));
    StorageIndex* outer = At.outerIndexPtr();
    StorageIndex totalNonZeros = 0;
    for (int col = 0; col < numCols; ++col)
    {
        outer[col] = totalNonZeros;
        for (int chunk = 0; chunk < numChunks; ++chunk)
        {
            StorageIndex& position = positions[static_cast<size_t>(chunk) * static_cast<size_t>(numCols) + static_cast<size_t>(col)];
            const StorageIndex count = position;
            position = totalNonZeros;
            totalNonZeros += count;
        }
    }
    outer[numCols] = totalNonZeros;

    StorageIndex* inner = At.innerIndexPtr();
    T* values = At.valuePtr();
    RunChunks(taskThreadPool, numChunks, [&](int chunk)
        {
            StorageIndex* writePositions = positions.data() + static_cast<size_t>(chunk) * static_cast<size_t>(numCols);
            for (int row = chunkBegin(chunk); row < chunkBegin(chunk + 1); ++row)
            {
                for (typename RowMajorMatrix::InnerIterator it(A, row); it; ++it)
                {
                    const StorageIndex position = writePositions[it.index()]++;
                    inner[position] = StorageIndex(row);
                    values[position] = it.value();
                }
            }
        });
}

template void ParallelSparseTranspose(const Eigen::SparseMatrix<float, Eigen::RowMajor>& A, Eigen::SparseMatrix<float, Eigen::RowMajor>& At,
                                      TaskThreadPool* taskThreadPool);
template void ParallelSparseTranspose(const Eigen::SparseMatrix<double, Eigen::RowMajor>& A, Eigen::SparseMatrix<double, Eigen::RowMajor>& At,
                                      TaskThreadPool* taskThreadPool);

template <class T>
void ParallelSparseAAt(const Eigen::SparseMatrix<T, Eigen::RowMajor>& Jt,
                       const Eigen::SparseMatrix<T, Eigen::RowMajor>& J,
                       const Eigen::VectorXi& colMapping,
                       Eigen::SparseMatrix<T, Eigen::RowMajor>& JtJ,
                       TaskThreadPool* taskThreadPool)
{
    using RowMajorMatrix = Eigen::SparseMatrix<T, Eigen::RowMajor>;
    using StorageIndex = typename RowMajorMatrix::StorageIndex;
    CARBON_PRECONDITION((&JtJ != &Jt) && (&JtJ != &J), "JtJ cannot be written in place");
    CARBON_PRECONDITION(Jt.cols() == J.rows(), "Jt has {} columns, J has {} rows", Jt.cols(), J.rows());
    CARBON_PRECONDITION(colMapping.size() == J.cols(), "colMapping has {} entries for the {} columns of J", colMapping.size(), J.cols());
    const int numRows = int(Jt.rows());
    // set when a column of J with an entry is mapped to no row of Jt (-1); its products are skipped, then it throws
    std::atomic<bool> bUnmappedColumn{ false };

    //! The lower-triangle rows of one chunk.
    struct Chunk
    {
        std::vector<int> rowNonZeros;
        std::vector<StorageIndex> columns;
        std::vector<T> values;
    };
    // Rows differ a lot in cost (a variable that touches every residual has a dense row), so use many more chunks
    // than threads.
    const int numChunks = std::max(1, std::min(numRows, 512));
    std::vector<Chunk> chunks(static_cast<size_t>(numChunks));
    auto chunkBegin = [numRows, numChunks](int chunk) { return int(int64_t(numRows) * chunk / numChunks); };
    ScratchBuffers<SparseRowScratch<T>> scratchBuffers;

    RunChunks(taskThreadPool, numChunks, [&](int chunkIndex)
        {
            Chunk& chunk = chunks[static_cast<size_t>(chunkIndex)];
            const int rowStart = chunkBegin(chunkIndex);
            const int rowEnd = chunkBegin(chunkIndex + 1);
            std::unique_ptr<SparseRowScratch<T>> scratch = scratchBuffers.Take();
            scratch->Reserve(numRows);
            std::vector<char>& mask = scratch->mask;
            std::vector<T>& accumulated = scratch->sums;
            std::vector<int>& touched = scratch->columns;
            chunk.rowNonZeros.resize(static_cast<size_t>(rowEnd - rowStart));
            for (int i = rowStart; i < rowEnd; ++i)
            {
                touched.clear();
                for (typename RowMajorMatrix::InnerIterator itJt(Jt, i); itJt; ++itJt)
                {
                    const T y = itJt.value();
                    for (typename RowMajorMatrix::InnerIterator itJ(J, itJt.index()); itJ; ++itJ)
                    {
                        const int j = colMapping[itJ.index()];
                        if (j > i)
                        {
                            // the upper triangle is mirrored from the lower one below
                            continue;
                        }
                        if (j < 0)
                        {
                            bUnmappedColumn.store(true, std::memory_order_relaxed);
                            continue;
                        }
                        const T x = itJ.value();
                        if (!mask[static_cast<size_t>(j)])
                        {
                            mask[static_cast<size_t>(j)] = 1;
                            accumulated[static_cast<size_t>(j)] = x * y;
                            touched.push_back(j);
                        }
                        else
                        {
                            accumulated[static_cast<size_t>(j)] += x * y;
                        }
                    }
                }
                if (touched.size() * 8 < static_cast<size_t>(numRows))
                {
                    std::sort(touched.begin(), touched.end());
                }
                else
                {
                    // dense row: collect the touched columns in order
                    touched.clear();
                    for (int j = 0; j <= i; ++j)
                    {
                        if (mask[static_cast<size_t>(j)])
                        {
                            touched.push_back(j);
                        }
                    }
                }
                chunk.rowNonZeros[static_cast<size_t>(i - rowStart)] = int(touched.size());
                for (const int j : touched)
                {
                    chunk.columns.push_back(StorageIndex(j));
                    chunk.values.push_back(accumulated[static_cast<size_t>(j)]);
                    mask[static_cast<size_t>(j)] = 0;
                }
            }
            scratchBuffers.GiveBack(std::move(scratch));
        });

    if (bUnmappedColumn.load())
    {
        CARBON_CRITICAL("ParallelSparseAAt: a column of J with entries has no row in Jt (colMapping -1)");
    }
    int64_t lowerNonZeros = 0;
    for (const Chunk& chunk : chunks)
    {
        lowerNonZeros += int64_t(chunk.values.size());
    }
    CheckNonZeros<StorageIndex>(lowerNonZeros, "ParallelSparseAAt");
    RowMajorMatrix lower(numRows, numRows);
    lower.resizeNonZeros(Eigen::Index(lowerNonZeros));
    {
        StorageIndex* outer = lower.outerIndexPtr();
        StorageIndex* inner = lower.innerIndexPtr();
        T* values = lower.valuePtr();
        int64_t offset = 0;
        int row = 0;
        outer[0] = 0;
        for (Chunk& chunk : chunks)
        {
            for (const int rowNonZeros : chunk.rowNonZeros)
            {
                offset += rowNonZeros;
                outer[++row] = StorageIndex(offset);
            }
            const int64_t chunkStart = offset - int64_t(chunk.values.size());
            std::copy(chunk.columns.begin(), chunk.columns.end(), inner + chunkStart);
            std::copy(chunk.values.begin(), chunk.values.end(), values + chunkStart);
            chunk = Chunk();
        }
    }

    // Entry (i, j) and (j, i) sum the same products in the same order, so the upper triangle is the transposed lower
    // one: row i of JtJ is row i of the lower triangle (columns <= i) followed by the columns > i of row i of its
    // transpose.
    RowMajorMatrix upper;
    ParallelSparseTranspose<T>(lower, upper, taskThreadPool);
    auto upperStart = [&upper](int i)
        {
            int64_t k = upper.outerIndexPtr()[i];
            while ((k < upper.outerIndexPtr()[i + 1]) && (upper.innerIndexPtr()[k] <= i))
            {
                ++k;
            }
            return k;
        };
    // the counts are checked before JtJ is touched, so a throw leaves it as it was
    std::vector<int64_t> rowNonZeros(static_cast<size_t>(numRows));
    int64_t numNonZeros = 0;
    for (int i = 0; i < numRows; ++i)
    {
        rowNonZeros[static_cast<size_t>(i)] = int64_t(lower.outerIndexPtr()[i + 1] - lower.outerIndexPtr()[i]) + int64_t(upper.outerIndexPtr()[i + 1]) - upperStart(i);
        numNonZeros += rowNonZeros[static_cast<size_t>(i)];
        CheckNonZeros<StorageIndex>(numNonZeros, "ParallelSparseAAt");
    }
    JtJ.resize(numRows, numRows);
    StorageIndex* outer = JtJ.outerIndexPtr();
    outer[0] = 0;
    for (int i = 0; i < numRows; ++i)
    {
        outer[i + 1] = StorageIndex(int64_t(outer[i]) + rowNonZeros[static_cast<size_t>(i)]);
    }
    JtJ.resizeNonZeros(Eigen::Index(outer[numRows]));
    StorageIndex* inner = JtJ.innerIndexPtr();
    T* values = JtJ.valuePtr();
    RunRanges(taskThreadPool, numRows, 16, [&](int start, int end)
        {
            for (int i = start; i < end; ++i)
            {
                int64_t position = outer[i];
                for (int64_t k = lower.outerIndexPtr()[i]; k < lower.outerIndexPtr()[i + 1]; ++k, ++position)
                {
                    inner[position] = lower.innerIndexPtr()[k];
                    values[position] = lower.valuePtr()[k];
                }
                for (int64_t k = upperStart(i); k < upper.outerIndexPtr()[i + 1]; ++k, ++position)
                {
                    inner[position] = upper.innerIndexPtr()[k];
                    values[position] = upper.valuePtr()[k];
                }
            }
        });
}

template void ParallelSparseAAt(const Eigen::SparseMatrix<float, Eigen::RowMajor>& Jt, const Eigen::SparseMatrix<float, Eigen::RowMajor>& J,
                                const Eigen::VectorXi& colMapping, Eigen::SparseMatrix<float, Eigen::RowMajor>& JtJ, TaskThreadPool* taskThreadPool);
template void ParallelSparseAAt(const Eigen::SparseMatrix<double, Eigen::RowMajor>& Jt, const Eigen::SparseMatrix<double, Eigen::RowMajor>& J,
                                const Eigen::VectorXi& colMapping, Eigen::SparseMatrix<double, Eigen::RowMajor>& JtJ, TaskThreadPool* taskThreadPool);

template <class T>
void DenseLowerAAt(const Eigen::SparseMatrix<T, Eigen::RowMajor>& J,
                   const Eigen::VectorXi& colMapping,
                   int numRows,
                   Eigen::SparseMatrix<T, Eigen::RowMajor>& JtJ,
                   TaskThreadPool* taskThreadPool,
                   const Eigen::Matrix<T, -1, 1>* residuals,
                   Eigen::Matrix<T, -1, 1>* gradient)
{
    using RowMajorMatrix = Eigen::SparseMatrix<T, Eigen::RowMajor>;
    using StorageIndex = typename RowMajorMatrix::StorageIndex;
    CARBON_PRECONDITION(&JtJ != &J, "JtJ cannot be written in place");
    CARBON_PRECONDITION(numRows >= 0, "numRows ({}) must not be negative", numRows);
    CARBON_PRECONDITION(colMapping.size() == J.cols(), "colMapping has {} entries for the {} columns of J", colMapping.size(), J.cols());
    CARBON_PRECONDITION((residuals == nullptr) == (gradient == nullptr), "residuals and gradient are given together or not at all");
    CARBON_PRECONDITION((residuals == nullptr) || (static_cast<const void*>(residuals) != static_cast<const void*>(gradient)),
                        "the gradient cannot be written over the residuals");
    CARBON_PRECONDITION((residuals == nullptr) || (residuals->size() == J.rows()), "{} residuals for the {} rows of J",
                        residuals ? residuals->size() : 0, J.rows());
    // the raw storage below is only the matrix in compressed mode
    if (!J.isCompressed())
    {
        CARBON_CRITICAL("DenseLowerAAt: J must be compressed");
    }
    const int numJRows = int(J.rows());
    const StorageIndex* jOuter = J.outerIndexPtr();
    const StorageIndex* jInner = J.innerIndexPtr();
    const T* jValues = J.valuePtr();

    //! A run of contiguous JtJ columns in a row of J.
    struct Run
    {
        int column;
        int position;
        int length;
    };
    // The runs of each row of J, and each row's first and last column.
    std::vector<int64_t> runOffsets(static_cast<size_t>(numJRows) + 1, 0);
    std::vector<int> firstColumns(static_cast<size_t>(numJRows));
    std::vector<int> lastColumns(static_cast<size_t>(numJRows));
    // set when an entry of J maps outside the rows of JtJ, which the dense rows below would be written outside of, or
    // when a row's mapped columns do not ascend, which the runs below rely on
    std::atomic<bool> bColumnOutOfRange{ false };
    std::atomic<bool> bColumnsUnordered{ false };
    RunRanges(taskThreadPool, numJRows, 1024, [&](int start, int end)
        {
            for (int k = start; k < end; ++k)
            {
                int64_t numRuns = 0;
                int previous = -2;
                for (StorageIndex position = jOuter[k]; position < jOuter[k + 1]; ++position)
                {
                    const int column = colMapping[jInner[position]];
                    if ((column < 0) || (column >= numRows))
                    {
                        bColumnOutOfRange.store(true, std::memory_order_relaxed);
                    }
                    if ((position > jOuter[k]) && (column <= previous))
                    {
                        bColumnsUnordered.store(true, std::memory_order_relaxed);
                    }
                    numRuns += (column != previous + 1) ? 1 : 0;
                    previous = column;
                }
                runOffsets[static_cast<size_t>(k) + 1] = numRuns;
                const bool bEmpty = (jOuter[k] == jOuter[k + 1]);
                firstColumns[static_cast<size_t>(k)] = bEmpty ? numRows : colMapping[jInner[jOuter[k]]];
                lastColumns[static_cast<size_t>(k)] = bEmpty ? -1 : colMapping[jInner[jOuter[k + 1] - 1]];
            }
        });
    if (bColumnOutOfRange.load())
    {
        CARBON_CRITICAL("DenseLowerAAt: colMapping maps an entry of J outside the {} rows of JtJ", numRows);
    }
    if (bColumnsUnordered.load())
    {
        CARBON_CRITICAL("DenseLowerAAt: colMapping must map the columns of J in ascending order");
    }
    for (int k = 0; k < numJRows; ++k)
    {
        runOffsets[static_cast<size_t>(k) + 1] += runOffsets[static_cast<size_t>(k)];
    }
    std::vector<Run> runs(static_cast<size_t>(runOffsets[static_cast<size_t>(numJRows)]));
    RunRanges(taskThreadPool, numJRows, 1024, [&](int start, int end)
        {
            for (int k = start; k < end; ++k)
            {
                int64_t run = runOffsets[static_cast<size_t>(k)] - 1;
                int previous = -2;
                for (StorageIndex position = jOuter[k]; position < jOuter[k + 1]; ++position)
                {
                    const int column = colMapping[jInner[position]];
                    if (column != previous + 1)
                    {
                        runs[static_cast<size_t>(++run)] = Run{ column, int(position), 0 };
                    }
                    ++runs[static_cast<size_t>(run)].length;
                    previous = column;
                }
            }
        });

    // dense lower triangle (row-major, full rows) and one bit per touched entry
    const size_t numWords = (static_cast<size_t>(numRows) + 63) / 64;
    std::vector<T> lower(static_cast<size_t>(numRows) * static_cast<size_t>(numRows));
    std::vector<uint64_t> touched(static_cast<size_t>(numRows) * numWords, 0);
    const bool bGradient = (residuals != nullptr) && (gradient != nullptr);
    if (bGradient)
    {
        gradient->resize(numRows);
    }
    // 16 rows per chunk keep a chunk's dense rows in the core's cache; the last rows have the most work, so they go
    // first.
    constexpr int ChunkRows = 16;
    const int numChunks = (numRows + ChunkRows - 1) / ChunkRows;
    RunChunks(taskThreadPool, numChunks, [&](int chunkIndex)
        {
            const int rowStart = (numChunks - 1 - chunkIndex) * ChunkRows;
            const int rowEnd = std::min(numRows, rowStart + ChunkRows);
            for (int a = rowStart; a < rowEnd; ++a)
            {
                std::fill_n(lower.data() + static_cast<size_t>(a) * static_cast<size_t>(numRows), static_cast<size_t>(a) + 1, T(-0.0));
            }
            // the gradient sums start at +0, as Eigen's sparse * dense product does
            T gradientSums[ChunkRows] = {};
            for (int k = 0; k < numJRows; ++k)
            {
                if ((lastColumns[static_cast<size_t>(k)] < rowStart) || (firstColumns[static_cast<size_t>(k)] >= rowEnd))
                {
                    continue;
                }
                const Run* rowRunsBegin = runs.data() + runOffsets[static_cast<size_t>(k)];
                const Run* rowRunsEnd = runs.data() + runOffsets[static_cast<size_t>(k) + 1];
                for (const Run* runA = rowRunsBegin; runA != rowRunsEnd; ++runA)
                {
                    const int aStart = std::max(runA->column, rowStart);
                    const int aEnd = std::min(runA->column + runA->length, rowEnd);
                    for (int a = aStart; a < aEnd; ++a)
                    {
                        const T y = jValues[runA->position + (a - runA->column)];
                        if (bGradient)
                        {
                            gradientSums[a - rowStart] += (-y) * (*residuals)[k];
                        }
                        T* lowerRow = lower.data() + static_cast<size_t>(a) * static_cast<size_t>(numRows);
                        uint64_t* touchedRow = touched.data() + static_cast<size_t>(a) * numWords;
                        for (const Run* runB = rowRunsBegin; (runB != rowRunsEnd) && (runB->column <= a); ++runB)
                        {
                            const int lastColumn = std::min(runB->column + runB->length - 1, a);
                            const T* x = jValues + runB->position;
                            T* destination = lowerRow + runB->column;
                            const int length = lastColumn - runB->column + 1;
                            for (int t = 0; t < length; ++t)
                            {
                                destination[t] += x[t] * y;
                            }
                            const int firstWord = runB->column >> 6;
                            const int lastWord = lastColumn >> 6;
                            const uint64_t firstMask = ~uint64_t(0) << (runB->column & 63);
                            const uint64_t lastMask = ~uint64_t(0) >> (63 - (lastColumn & 63));
                            if (firstWord == lastWord)
                            {
                                touchedRow[firstWord] |= firstMask & lastMask;
                            }
                            else
                            {
                                touchedRow[firstWord] |= firstMask;
                                for (int word = firstWord + 1; word < lastWord; ++word)
                                {
                                    touchedRow[word] = ~uint64_t(0);
                                }
                                touchedRow[lastWord] |= lastMask;
                            }
                        }
                    }
                }
            }
            if (bGradient)
            {
                // as Eigen adds the sum, scaled by 1, to the zeroed result
                for (int a = rowStart; a < rowEnd; ++a)
                {
                    (*gradient)[a] = T(0) + T(1) * gradientSums[a - rowStart];
                }
            }
        });

    // Row i of JtJ: the touched entries (i, j <= i) of the lower triangle, then the mirrored (j > i, i).
    auto isTouched = [&touched, numWords](int row, int column)
        {
            return ((touched[static_cast<size_t>(row) * numWords + static_cast<size_t>(column >> 6)] >> (column & 63)) & 1) != 0;
        };
    std::vector<int64_t> rowNonZeros(static_cast<size_t>(numRows));
    RunRanges(taskThreadPool, numRows, 16, [&](int start, int end)
        {
            for (int i = start; i < end; ++i)
            {
                int64_t count = 0;
                for (size_t word = 0; word <= static_cast<size_t>(i >> 6); ++word)
                {
                    count += int64_t(std::popcount(touched[static_cast<size_t>(i) * numWords + word]));
                }
                for (int j = i + 1; j < numRows; ++j)
                {
                    count += isTouched(j, i) ? 1 : 0;
                }
                rowNonZeros[static_cast<size_t>(i)] = count;
            }
        });
    // the counts are checked before JtJ is touched, so a throw leaves it as it was
    int64_t numNonZeros = 0;
    for (int i = 0; i < numRows; ++i)
    {
        numNonZeros += rowNonZeros[static_cast<size_t>(i)];
        CheckNonZeros<StorageIndex>(numNonZeros, "DenseLowerAAt");
    }
    JtJ.resize(numRows, numRows);
    StorageIndex* outer = JtJ.outerIndexPtr();
    outer[0] = 0;
    for (int i = 0; i < numRows; ++i)
    {
        outer[i + 1] = StorageIndex(int64_t(outer[i]) + rowNonZeros[static_cast<size_t>(i)]);
    }
    JtJ.resizeNonZeros(Eigen::Index(outer[numRows]));
    StorageIndex* inner = JtJ.innerIndexPtr();
    T* values = JtJ.valuePtr();
    RunRanges(taskThreadPool, numRows, 16, [&](int start, int end)
        {
            for (int i = start; i < end; ++i)
            {
                int64_t position = outer[i];
                for (int j = 0; j <= i; ++j)
                {
                    if (isTouched(i, j))
                    {
                        inner[position] = StorageIndex(j);
                        values[position] = lower[static_cast<size_t>(i) * static_cast<size_t>(numRows) + static_cast<size_t>(j)];
                        ++position;
                    }
                }
                for (int j = i + 1; j < numRows; ++j)
                {
                    if (isTouched(j, i))
                    {
                        inner[position] = StorageIndex(j);
                        values[position] = lower[static_cast<size_t>(j) * static_cast<size_t>(numRows) + static_cast<size_t>(i)];
                        ++position;
                    }
                }
            }
        });
}

template void DenseLowerAAt(const Eigen::SparseMatrix<float, Eigen::RowMajor>& J, const Eigen::VectorXi& colMapping, int numRows,
                            Eigen::SparseMatrix<float, Eigen::RowMajor>& JtJ, TaskThreadPool* taskThreadPool,
                            const Eigen::Matrix<float, -1, 1>* residuals, Eigen::Matrix<float, -1, 1>* gradient);
template void DenseLowerAAt(const Eigen::SparseMatrix<double, Eigen::RowMajor>& J, const Eigen::VectorXi& colMapping, int numRows,
                            Eigen::SparseMatrix<double, Eigen::RowMajor>& JtJ, TaskThreadPool* taskThreadPool,
                            const Eigen::Matrix<double, -1, 1>* residuals, Eigen::Matrix<double, -1, 1>* gradient);

template <class T>
bool IsCompressedWithSortedRows(const Eigen::SparseMatrix<T, Eigen::RowMajor>& J, TaskThreadPool* taskThreadPool)
{
    if (!J.isCompressed())
    {
        return false;
    }
    const int numJRows = int(J.rows());
    std::atomic<bool> bSorted{ true };
    auto checkRows = [&J, &bSorted](int start, int end)
        {
            for (int k = start; (k < end) && bSorted.load(std::memory_order_relaxed); ++k)
            {
                for (auto position = J.outerIndexPtr()[k] + 1; position < J.outerIndexPtr()[k + 1]; ++position)
                {
                    if (J.innerIndexPtr()[position] <= J.innerIndexPtr()[position - 1])
                    {
                        bSorted.store(false, std::memory_order_relaxed);
                        break;
                    }
                }
            }
        };
    RunRanges((numJRows > 4096) ? taskThreadPool : nullptr, numJRows, 4096, checkRows);
    return bSorted.load();
}

template bool IsCompressedWithSortedRows(const Eigen::SparseMatrix<float, Eigen::RowMajor>& J, TaskThreadPool* taskThreadPool);
template bool IsCompressedWithSortedRows(const Eigen::SparseMatrix<double, Eigen::RowMajor>& J, TaskThreadPool* taskThreadPool);

template <class T>
int UsedColumnMapping(const Eigen::SparseMatrix<T, Eigen::RowMajor>& J, Eigen::VectorXi& mapping, TaskThreadPool* taskThreadPool)
{
    // the raw storage below is only the matrix in compressed mode
    if (!J.isCompressed())
    {
        CARBON_CRITICAL("UsedColumnMapping: J must be compressed");
    }
    const int numJRows = int(J.rows());
    const int numColumns = int(J.cols());
    // Each chunk has a flag per column of J, so there is one chunk per thread.
    const int numChunks = ChunksPerThread(taskThreadPool, numJRows, 64);
    std::vector<char> used(static_cast<size_t>(numChunks) * static_cast<size_t>(numColumns), 0);
    RunChunks(taskThreadPool, numChunks, [&](int chunk)
        {
            char* chunkUsed = used.data() + static_cast<size_t>(chunk) * static_cast<size_t>(numColumns);
            const int rowStart = int(int64_t(numJRows) * chunk / numChunks);
            const int rowEnd = int(int64_t(numJRows) * (chunk + 1) / numChunks);
            for (auto position = J.outerIndexPtr()[rowStart]; position < J.outerIndexPtr()[rowEnd]; ++position)
            {
                chunkUsed[J.innerIndexPtr()[position]] = 1;
            }
        });
    mapping.resize(numColumns);
    int numUsed = 0;
    for (int column = 0; column < numColumns; ++column)
    {
        bool bUsed = false;
        for (int chunk = 0; (chunk < numChunks) && !bUsed; ++chunk)
        {
            bUsed = (used[static_cast<size_t>(chunk) * static_cast<size_t>(numColumns) + static_cast<size_t>(column)] != 0);
        }
        mapping[column] = bUsed ? numUsed++ : -1;
    }
    return numUsed;
}

template int UsedColumnMapping(const Eigen::SparseMatrix<float, Eigen::RowMajor>& J, Eigen::VectorXi& mapping, TaskThreadPool* taskThreadPool);
template int UsedColumnMapping(const Eigen::SparseMatrix<double, Eigen::RowMajor>& J, Eigen::VectorXi& mapping, TaskThreadPool* taskThreadPool);

template <class T>
void ParallelSparseNegatedProduct(Eigen::Matrix<T, -1, 1>& out,
                                  const Eigen::SparseMatrix<T, Eigen::RowMajor>& A,
                                  const Eigen::Matrix<T, -1, 1>& x,
                                  TaskThreadPool* taskThreadPool)
{
    CARBON_PRECONDITION(A.cols() == x.size(), "Number of columns of A ({}) does not match size of x ({}).", A.cols(), x.size());
    CARBON_PRECONDITION(&out != &x, "out cannot be x");
    out.resize(A.rows());
    RunRanges(taskThreadPool, int(A.rows()), 16, [&](int start, int end)
        {
            for (int i = start; i < end; ++i)
            {
                T sum(0);
                for (typename Eigen::SparseMatrix<T, Eigen::RowMajor>::InnerIterator it(A, i); it; ++it)
                {
                    sum += (-it.value()) * x[it.index()];
                }
                // as Eigen adds the sum, scaled by 1, to the zeroed result
                out[i] = T(0) + T(1) * sum;
            }
        });
}

template void ParallelSparseNegatedProduct(Eigen::Matrix<float, -1, 1>& out, const Eigen::SparseMatrix<float, Eigen::RowMajor>& A,
                                           const Eigen::Matrix<float, -1, 1>& x, TaskThreadPool* taskThreadPool);
template void ParallelSparseNegatedProduct(Eigen::Matrix<double, -1, 1>& out, const Eigen::SparseMatrix<double, Eigen::RowMajor>& A,
                                           const Eigen::Matrix<double, -1, 1>& x, TaskThreadPool* taskThreadPool);

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
