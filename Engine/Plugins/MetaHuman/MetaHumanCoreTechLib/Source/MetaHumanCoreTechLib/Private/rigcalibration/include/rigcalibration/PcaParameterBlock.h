// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// One set of PCA parameters, described well enough to stand on its own, written into and read
// out of DNA file metadata as a single JSON value.
//
// A block records which database the parameters belong to (`version_identifier`) and where they
// came from (`source`), and then either the identity the autorigger solved for (`gene_code` plus
// the `identity_lambda` used to solve it) or a per-expression parameter map (`expressions`).
//
// It deliberately carries no content hash, no timestamp and no walltime. A timestamp inside a DNA
// would make two identical autorig runs produce different files, and a hash of the DNA cannot be
// written into that same DNA.
//
// The JSON layer (SerializePcaBlock / DeserializePcaBlock) is separate from the DNA layer
// (WritePcaBlockToDna / ReadPcaBlockFromDna) so that the format can be exercised without a DNA.

#pragma once

#include <carbon/common/Common.h>

#include <Eigen/Dense>

#include <map>
#include <string>

namespace dna
{

class Reader;
class Writer;

} // namespace dna

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

//! Schema version of the JSON SerializePcaBlock writes. Bump it when the layout changes in a way
//! an older reader cannot handle; DeserializePcaBlock rejects anything declaring a newer version.
//! Backward-compatible additions do not need a bump.
constexpr int kPcaParameterBlockSchemaVersion = 1;

//! Metadata key for the block the autorigging pipeline writes into the DNA it produces.
constexpr const char* kPcaAutorigMetaDataKey = "titan_rigcalib_pca_autorig";

//! Metadata key for the block describing the parameters the DNA currently represents.
constexpr const char* kPcaCurrentMetaDataKey = "titan_rigcalib_pca_current";

//! Suffix of the sibling key holding the schema version as a string, following the
//! `modelName` / `modelName + "_ver"` pair SparseMatrixPCA already writes into DNA metadata.
constexpr const char* kPcaMetaDataVersionSuffix = "_ver";

//! Where the parameters in a block came from, stored as the block's `source` string.
enum class PcaParameterSource
{
    AutorigNeutral,      //!< "autorig_neutral", a gene code the autorigger chose
    FittedNeutral,       //!< "fitted_neutral", a gene code recovered from a DNA's own neutral
    ExpandedFromNeutral, //!< "expanded_from_neutral"
    ExpandedByFit,       //!< "expanded_by_fit"
    Calibration          //!< "calibration"
};

//! Whether a block with this source holds a gene code rather than per-expression parameters. The
//! two shapes are mutually exclusive, and this is the single place that says which is which.
//!
//! AutorigNeutral and FittedNeutral differ in provenance, not in validity: one is the identity the
//! autorigger chose, the other the identity recovered from a finished DNA's neutral against the
//! same database. Both expand.
bool CarriesGeneCode(PcaParameterSource source);

//! The `source` string for @p source.
const char* PcaParameterSourceToString(PcaParameterSource source);

//! Parse a `source` string. Returns false and leaves @p out untouched on any other string.
bool PcaParameterSourceFromString(const std::string& text, PcaParameterSource& out);

struct PcaParameterBlock
{
    int schemaVersion = kPcaParameterBlockSchemaVersion;

    //! Identifier of the database the parameters belong to, as carried by the
    //! `version_identifier` field of RigCalibrationDatabaseDescription.
    std::string versionIdentifier;

    PcaParameterSource source = PcaParameterSource::Calibration;

    //! Both are written for the sources CarriesGeneCode() accepts, and for no others.
    Eigen::VectorXf geneCode;
    float identityLambda = 0.0f;

    //! Expression name to that expression's parameters. Written for every source CarriesGeneCode()
    //! rejects.
    std::map<std::string, Eigen::VectorXf> expressions;
};

//! Compact JSON for @p block.
std::string SerializePcaBlock(const PcaParameterBlock& block);

//! Parse what SerializePcaBlock wrote. Returns false, having logged what was wrong, if @p text
//! is not a well-formed block or declares a schema version this build cannot read. @p out is
//! assigned only on success.
bool DeserializePcaBlock(const std::string& text, PcaParameterBlock& out);

//! Store @p block in @p writer's metadata under @p key, and its schema version under
//! @p key + "_ver".
//!
//! Call this on the FINAL writer, between its setFrom() and its write(). dna::Writer::setFrom
//! copies the descriptor through clearMetaData(), so a setFrom issued after this call erases the
//! block and leaves a perfectly valid DNA with nothing in it.
bool WritePcaBlockToDna(dna::Writer* writer, const char* key, const PcaParameterBlock& block);

//! Read the block stored under @p key. Returns false and leaves @p out untouched when @p key
//! holds no value: a DNA written before this block existed has none, which is a state to be
//! reported rather than an error. Also returns false, with a log message, when a value is
//! present but cannot be read as a block.
bool ReadPcaBlockFromDna(const dna::Reader* reader, const char* key, PcaParameterBlock& out);

//! How much of this workstream's metadata a DNA being written out should keep.
//!
//! One vocabulary for every place that offers the choice — the prepare tool, the calibration app
//! and the interactive save dialogs — because "clean it up" meaning three different things in
//! three tools is how a DNA ends up carrying what its author thought they had removed.
enum class PcaMetaDataRetention
{
    //! Remove every key this workstream writes. What a DNA being handed to someone who never
    //! asked for any of it should carry, and the default wherever the choice is offered.
    None,

    //! Keep the per-expression parameters, drop the gene code. Enough to re-enter calibration on
    //! a corrective database, which refuses a DNA that has none.
    Calibration,

    //! Keep everything. What a working save inside an application wants, since dropping any of it
    //! means the next open has less than the last close.
    All
};

//! The option-string for @p retention: "none", "calibration" or "all".
const char* PcaMetaDataRetentionToString(PcaMetaDataRetention retention);

//! Parse an option-string. Returns false and leaves @p out untouched on anything else.
bool PcaMetaDataRetentionFromString(const std::string& text, PcaMetaDataRetention& out);

//! Delete from @p writer the metadata keys @p retention does not keep, and return the keys that
//! were actually removed, so a caller can report what went rather than what it asked to go.
//!
//! Call this on the FINAL writer, between its setFrom() and its write(), for the same reason
//! WritePcaBlockToDna must be called there: setFrom copies the descriptor through clearMetaData(),
//! so a setFrom issued afterwards puts every key back.
//!
//! Deletes one key at a time rather than calling clearMetaData(), which would also take unrelated
//! metadata such as the body pipeline's 'pca_model'.
std::vector<std::string> ApplyPcaMetaDataRetention(dna::Writer* writer,
                                                   const dna::Reader* reader,
                                                   PcaMetaDataRetention retention);

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
