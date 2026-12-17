// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <geo/Math.h>
#include <geo/ParallelGEMV.h>
#include <carbon/utils/TaskThreadPool.h>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

//! out = A * x for a dense or a row-major sparse matrix with explicit multi-threading: the geometry module's (geo/ParallelGEMV.h).
using geo::ParallelNoAliasGEMV;

/**
 * C = A * B for row-major sparse matrices, in parallel over the rows of C on the global task thread pool, bitwise
 * identical to Eigen's conservative sparse product: each entry sums the products A(i, k) * B(k, j) in ascending k,
 * starting from the first, every touched entry is stored (even a zero sum), and the rows are sorted. Each row's
 * entries are counted first, so C is written in place without intermediate buffers.
 * @param A The left factor.
 * @param B The right factor, with A.cols() rows.
 * @param C The product; must not be A or B.
 * @return False, leaving C untouched, when the product is too small to be worth splitting or there is no global
 *         task thread pool; the caller then uses Eigen.
 */
template <class T>
bool ParallelSparseProduct(const Eigen::SparseMatrix<T, Eigen::RowMajor>& A,
                           const Eigen::SparseMatrix<T, Eigen::RowMajor>& B,
                           Eigen::SparseMatrix<T, Eigen::RowMajor>& C);

/**
 * At = A^T for a row-major sparse matrix, in parallel over chunks of A's rows. Like Eigen's storage-order conversion,
 * each row of At lists its entries in ascending column order and keeps explicit zeros, so the result is identical to
 * `At = A.transpose()`.
 * @param A The matrix to transpose.
 * @param At The transpose; must not be A.
 * @param taskThreadPool The pool to run the chunks on, or nullptr to run them serially.
 */
template <class T>
void ParallelSparseTranspose(const Eigen::SparseMatrix<T, Eigen::RowMajor>& A,
                             Eigen::SparseMatrix<T, Eigen::RowMajor>& At,
                             TaskThreadPool* taskThreadPool);

/**
 * JtJ = Jt * Jt^T, in parallel over the rows of JtJ. Only the lower triangle is summed; the upper one is its mirror.
 *
 * J is the row-major matrix that Jt was transposed from, and colMapping maps the columns of J to the rows of Jt (see
 * DiscardEmptyInnerDimensions). Row k of J is column k of Jt, so no column-major copy of Jt is needed.
 *
 * The result is bitwise identical to Eigen's conservative sparse product `Jt * Jt.transpose()`: every entry (i, j)
 * gets the same products Jt(i, k) * Jt(j, k), summed in ascending k from the first product, (i, j) and (j, i) get the
 * same sums, and the entries that a product touched are stored even when their sum is zero.
 * @param Jt The transposed matrix, row-major, with the empty rows discarded.
 * @param J The row-major matrix Jt was transposed from.
 * @param colMapping Maps each column of J to its row of Jt, or -1 for a discarded column; one entry per column of J.
 *                   A column of J with entries that maps to -1 throws.
 * @param JtJ The product, row-major; not Jt or J.
 * @param taskThreadPool The pool to run the chunks on, or nullptr to run them serially.
 */
template <class T>
void ParallelSparseAAt(const Eigen::SparseMatrix<T, Eigen::RowMajor>& Jt,
                       const Eigen::SparseMatrix<T, Eigen::RowMajor>& J,
                       const Eigen::VectorXi& colMapping,
                       Eigen::SparseMatrix<T, Eigen::RowMajor>& JtJ,
                       TaskThreadPool* taskThreadPool);

/**
 * JtJ = J^T * J for a JtJ small enough to hold densely, in parallel over chunks of JtJ's rows, straight from J.
 *
 * Each chunk owns a range of rows a and walks the rows k of J in ascending order. For each entry a of row k in its
 * range it adds J(k, b) * J(k, a) to a dense lower triangle, b <= a, run by run over the contiguous columns of row k,
 * and marks the entries a product touched. Every entry so gets the same products, in the same order, as Eigen's
 * conservative sparse product of the transposed J with its transpose: the dense rows start at -0, which leaves the
 * first product unchanged. The upper triangle is mirrored, and the result is bitwise identical, explicit zeros
 * included.
 * @param J The row-major matrix, compressed (else it throws), with the columns of each row in ascending order
 *          (IsCompressedWithSortedRows).
 * @param colMapping Maps the columns of J to the rows of JtJ, ascending, or -1 for a column without entries (see
 *                   UsedColumnMapping); one entry per column of J. An entry of J that maps outside [0, numRows) throws.
 * @param numRows The number of rows and columns of JtJ.
 * @param JtJ The product, row-major.
 * @param taskThreadPool The pool to run the chunks on, or nullptr to run them serially.
 * @param residuals With gradient: one value per row of J. Given together with gradient or not at all.
 * @param gradient If not null, set to -J^T * residuals (numRows values), each entry summed in the same order as
 *                 ParallelSparseNegatedProduct on the transposed J, so bitwise identical to it.
 */
template <class T>
void DenseLowerAAt(const Eigen::SparseMatrix<T, Eigen::RowMajor>& J,
                   const Eigen::VectorXi& colMapping,
                   int numRows,
                   Eigen::SparseMatrix<T, Eigen::RowMajor>& JtJ,
                   TaskThreadPool* taskThreadPool,
                   const Eigen::Matrix<T, -1, 1>* residuals = nullptr,
                   Eigen::Matrix<T, -1, 1>* gradient = nullptr);

/**
 * Checks what DenseLowerAAt and UsedColumnMapping assume about a matrix: compressed storage, and the columns of each
 * row in ascending order.
 * @param J The row-major matrix.
 * @param taskThreadPool The pool to scan the rows on, or nullptr to scan them serially.
 * @return Whether J is compressed and every row is sorted.
 */
template <class T>
bool IsCompressedWithSortedRows(const Eigen::SparseMatrix<T, Eigen::RowMajor>& J, TaskThreadPool* taskThreadPool);

/**
 * The mapping DiscardEmptyInnerDimensions gives for the transpose of J, computed from J itself: each column of J with
 * a stored entry gets the next index, an empty column gets -1.
 * @param J The row-major matrix, compressed (IsCompressedWithSortedRows); an uncompressed J throws.
 * @param mapping Set to one index per column of J.
 * @param taskThreadPool The pool to scan the rows on, or nullptr to scan them serially.
 * @return The number of columns with a stored entry.
 */
template <class T>
int UsedColumnMapping(const Eigen::SparseMatrix<T, Eigen::RowMajor>& J, Eigen::VectorXi& mapping, TaskThreadPool* taskThreadPool);

/**
 * out = -A * x for a row-major sparse matrix, in parallel over the rows of A, bitwise identical to Eigen's `-A * x`:
 * each row sums the products of the negated values in storage order, from +0.
 * @param out The product, resized to A.rows().
 * @param A The matrix.
 * @param x The vector, with A.cols() values.
 * @param taskThreadPool The pool to run the rows on, or nullptr to run them serially.
 */
template <class T>
void ParallelSparseNegatedProduct(Eigen::Matrix<T, -1, 1>& out,
                                  const Eigen::SparseMatrix<T, Eigen::RowMajor>& A,
                                  const Eigen::Matrix<T, -1, 1>& x,
                                  TaskThreadPool* taskThreadPool);

/**
 * Method to calculate out = A * x + b with explicit multi-threading. It is only used in case MKL is not available, as MKL will
 * perform multi-threading for matrix multiplication.
 */
template <class T>
void ParallelNoAliasGEMV(Eigen::Ref<Eigen::Matrix<T, -1, 1>, 0, Eigen::InnerStride<1>> out,
                         const Eigen::Ref<const Eigen::Matrix<T, -1, 1>, 0, Eigen::InnerStride<1>>& b,
                         const Eigen::Ref<const Eigen::Matrix<T, -1, -1, Eigen::RowMajor>, 0, Eigen::OuterStride<-1>>& A,
                         const Eigen::Ref<const Eigen::Matrix<T, -1, 1>, 0, Eigen::InnerStride<1>>& x,
                         TaskThreadPool* taskThreadPool);

/**
 * Method to calculate the lower triangular matrix of AtA with multi-threading. It is only used in case MKL is not available, as MKL will
 * perform multi-threading for matrix multiplication.
 * AtA.triangularView<Eigen::Lower>() += A.transpose() * A
 */
template <class T>
void ParallelAtALowerAdd(Eigen::Ref<Eigen::Matrix<T, -1, -1>> AtA,
                         const Eigen::Ref<const Eigen::Matrix<T, -1, -1, Eigen::RowMajor>, 0, Eigen::OuterStride<-1>>& A,
                         TaskThreadPool* taskThreadPool);

/**
 * Method to calculate the lower triangular matrix of scaled AtA with multi-threading. It is only used in case MKL is not available, as MKL will
 * perform multi-threading for matrix multiplication.
 * AtA.triangularView<Eigen::Lower>() += scale * A.transpose() * A
 */
template <class T>
void ParallelAtALowerAdd(Eigen::Ref<Eigen::Matrix<T, -1, -1>> AtA,
                         const Eigen::Ref<const Eigen::Matrix<T, -1, -1, Eigen::RowMajor>, 0, Eigen::OuterStride<-1>>& A,
                         T scale,
                         TaskThreadPool* taskThreadPool);

/**
 * Method to calculate the lower triangular matrix of AtA with multi-threading. It is only used in case MKL is not available, as MKL will
 * perform multi-threading for matrix multiplication.
 * AtA.triangularView<Eigen::Lower>() = A.transpose() * A
 */
template <class T>
void ParallelAtALower(Eigen::Ref<Eigen::Matrix<T, -1, -1>> AtA,
                      const Eigen::Ref<const Eigen::Matrix<T, -1, -1, Eigen::RowMajor>, 0, Eigen::OuterStride<-1>>& A,
                      TaskThreadPool* taskThreadPool);

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
