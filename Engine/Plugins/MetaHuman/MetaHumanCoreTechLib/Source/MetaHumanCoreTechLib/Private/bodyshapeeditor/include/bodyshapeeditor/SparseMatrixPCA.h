// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/common/Defs.h>
#include <geo/Math.h>

#include <dna/Reader.h>
#include <dna/Writer.h>
#include <trio/Stream.h>

#include <string>
#include <vector>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

/**
 * Per-region sparse PCA model used for the body skinning weights ("skin_model") and the RBF joint
 * matrix ("rbf_model") of the PCA body shape model. Written by BodyShapeModelBuilder and read by
 * BodyShapeEditor, either from a standalone .binary sidecar file (serialization version "0.0.2")
 * or from base64-encoded DNA metadata.
 */
struct SparseMatrixPCA
{
    SparseMatrix<float> mean;
    //! per-region PCA bases (modes as columns, scaled by standard deviation)
    std::vector<Eigen::MatrixXf> mods;
    //! sparse rows (vertices resp. joint attributes) belonging to each region
    std::vector<std::vector<int>> rowsPerPart;
    //! nonzero column indices of the mean for each row
    std::vector<std::vector<int>> colIndicesPerRow;
    //! maps global pca coefficients to the concatenated per-region mod coefficients
    Eigen::MatrixXf globalToMods;

    //! total number of modes over all regions
    int pcaModCount() const;

    //! total number of nonzero mean entries for the given rows
    int numColsForRows(const std::vector<int>& rows) const;

    //! reads the model from base64-encoded DNA metadata @p modelName; no-op if the metadata is missing
    void ReadFromDNA(const dna::Reader* reader, const std::string& modelName);

    //! writes the model as base64-encoded DNA metadata @p modelName (and @p modelName + "_ver")
    void WriteToDNA(dna::Writer* writer, const std::string& modelName) const;

    //! reads the model from a .binary sidecar stream (serialization version "0.0.2")
    void ReadFromStream(trio::BoundedIOStream* stream);

    //! writes the model to a .binary sidecar stream (serialization version "0.0.2")
    void WriteToStream(trio::BoundedIOStream* stream) const;

    //! reconstructs the sparse matrix for the given global pca coefficients
    SparseMatrix<float> calculateResult(const Eigen::VectorXf& global) const;
};

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
