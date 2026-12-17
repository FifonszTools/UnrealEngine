// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if defined(TITAN_WITH_AUTORIGGING) && TITAN_WITH_AUTORIGGING

#include <rigcalibration/PcaParameterIngestion.h>

#include <rigcalibration/ModelData.h>
#include <rigcalibration/PcaParameterBlock.h>

#include <carbon/common/Format.h>
#include <carbon/common/Log.h>

#include <dna/Reader.h>

#include <string>
#include <utility>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

std::map<std::string, Eigen::VectorXf> ReadExpressionParametersFromDna(
    const dna::Reader* reader,
    const std::string& databaseVersionIdentifier,
    const std::map<std::string, int>& expectedNameToParameterCount)
{
    if (reader == nullptr)
    {
        CARBON_CRITICAL("ReadExpressionParametersFromDna: null reader");
    }

    PcaParameterBlock block;
    if (!ReadPcaBlockFromDna(reader, kPcaCurrentMetaDataKey, block))
    {
        PcaParameterBlock autorigBlock;
        if (ReadPcaBlockFromDna(reader, kPcaAutorigMetaDataKey, autorigBlock))
        {
            CARBON_CRITICAL("ReadExpressionParametersFromDna: this DNA carries an autorig block "
                            "('{}') but no readable '{}' block, so it was autorigged but never "
                            "prepared. The autorig writes the neutral's gene code only; the "
                            "per-expression parameters needed here are what the expand step "
                            "produces. Expand this DNA against database '{}'. There is "
                            "deliberately no fallback to a geometric fit.",
                            kPcaAutorigMetaDataKey, kPcaCurrentMetaDataKey, databaseVersionIdentifier);
        }

        CARBON_CRITICAL("ReadExpressionParametersFromDna: this DNA carries no readable '{}' block, "
                        "so it holds no PCA parameters for database '{}'. The parameters a DNA "
                        "represents have to be written into that DNA. There is deliberately no "
                        "fallback to a geometric fit.",
                        kPcaCurrentMetaDataKey, databaseVersionIdentifier);
    }

    const char* const source = PcaParameterSourceToString(block.source);

    if (block.versionIdentifier != databaseVersionIdentifier)
    {
        CARBON_CRITICAL("ReadExpressionParametersFromDna: the DNA's '{}' block belongs to database "
                        "'{}' but this database is '{}'. The DNA has to be converted against this "
                        "database before its parameters can be used. There is deliberately no "
                        "fallback to a geometric fit. source={}",
                        kPcaCurrentMetaDataKey, block.versionIdentifier, databaseVersionIdentifier,
                        source);
    }

    std::string missingExample;
    int presentCount = 0;
    for (const auto& [name, expectedDim] : expectedNameToParameterCount)
    {
        const auto it = block.expressions.find(name);
        if (it == block.expressions.end())
        {
            if (missingExample.empty()) { missingExample = name; }
            continue;
        }
        ++presentCount;

        if (static_cast<int>(it->second.size()) != expectedDim)
        {
            CARBON_CRITICAL("ReadExpressionParametersFromDna: the DNA's '{}' block has {} "
                            "parameters for expression '{}' but this database's model has {}. The "
                            "block does not belong to this database (source={}, dbVersion={}). "
                            "Refusing to ingest parameters of the wrong dimension.",
                            kPcaCurrentMetaDataKey, static_cast<int>(it->second.size()), name,
                            expectedDim, source, block.versionIdentifier);
        }
    }

    for (const auto& [name, params] : block.expressions)
    {
        (void)params;
        if (expectedNameToParameterCount.find(name) == expectedNameToParameterCount.end())
        {
            CARBON_CRITICAL("ReadExpressionParametersFromDna: the DNA's '{}' block contains '{}', "
                            "which is not an expression of this database (it is the neutral, the "
                            "skinning entry, or unknown). The consumer's model count arithmetic "
                            "would fail far from here as 'Input parameters must be the same as "
                            "number of models', naming no key, and a surplus neutral would "
                            "silently constrain the identity solve. source={} dbVersion={}",
                            kPcaCurrentMetaDataKey, name, source, block.versionIdentifier);
        }
    }

    if (!missingExample.empty())
    {
        CARBON_CRITICAL("ReadExpressionParametersFromDna: the DNA's '{}' block is missing "
                        "expression '{}' (and possibly others: {} of {} expected expressions are "
                        "present). The producer is expected to write every expression, so a gap "
                        "means the block was written incorrectly, and there is deliberately no "
                        "fallback that fits the gap. source={} dbVersion={}",
                        kPcaCurrentMetaDataKey, missingExample, presentCount,
                        static_cast<int>(expectedNameToParameterCount.size()), source,
                        block.versionIdentifier);
    }

    LOG_INFO("[PCA-METADATA HIT] read {} expressions from the DNA's '{}' block (source={} "
             "dbVersion={}; key set and per-model dimensions validated)",
             static_cast<int>(block.expressions.size()), kPcaCurrentMetaDataKey, source,
             block.versionIdentifier);

    return std::move(block.expressions);
}

std::map<std::string, Eigen::VectorXf> ReadExpressionParametersFromDna(
    const dna::Reader* reader,
    const std::shared_ptr<const ModelData>& modelData)
{
    if (!modelData)
    {
        CARBON_CRITICAL("ReadExpressionParametersFromDna: modelData is null");
    }

    std::map<std::string, int> expectedNameToParameterCount;
    for (const auto& name : modelData->GetModelNames())
    {
        if (name == modelData->GetNeutralName())  { continue; }
        if (name == modelData->GetSkinningName()) { continue; }

        const auto& model = modelData->GetModel(name);
        if (!model)
        {
            CARBON_CRITICAL("ReadExpressionParametersFromDna: database '{}' lists model '{}' but "
                            "ModelData has no model for it — cannot validate the DNA's parameters.",
                            modelData->GetModelVersionIdentifier(), name);
        }
        expectedNameToParameterCount.emplace(name, model->NumParameters());
    }

    return ReadExpressionParametersFromDna(reader, modelData->GetModelVersionIdentifier(),
                                           expectedNameToParameterCount);
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)

#endif // TITAN_WITH_AUTORIGGING
