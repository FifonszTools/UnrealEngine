// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <geo/Math.h>
#include <nls/math/ParallelBLAS.h>

#ifdef EIGEN_USE_MKL_ALL
    #include <nls/math/MKLWrapper.h>
#endif

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

template <class T, int Options>
void SparseMatrixMultiply(const Eigen::SparseMatrix<T, Options>& A,
                          bool transposeA,
                          const Eigen::SparseMatrix<T, Options>& B,
                          bool transposeB,
                          Eigen::SparseMatrix<T, Options>& C)
{
    #ifdef EIGEN_USE_MKL_ALL
    static constexpr int minimumNonZerosForMKL = 30; // random setting for now which is suitable for 4x4 matrices, not measured
    if ((A.nonZeros() > minimumNonZerosForMKL) && (B.nonZeros() > minimumNonZerosForMKL))
    {
        // mkl has an overhead that we want to skip for small matrices
        mkl::SparseMatrixMultiply(A, transposeA, B, transposeB, C);
        return;
    }
    #endif
    // eigen implementation
    if (transposeA && transposeB)
    {
        C = A.transpose() * B.transpose();
    }
    else if (transposeA)
    {
        C = A.transpose() * B;
    }
    else if (transposeB)
    {
        C = A * B.transpose();
    }
    else
    {
        if constexpr ((Options & Eigen::RowMajorBit) != 0)
        {
            if (ParallelSparseProduct<T>(A, B, C))
            {
                return;
            }
        }
        C = A * B;
    }
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
