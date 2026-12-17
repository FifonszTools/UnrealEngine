// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if defined(TITAN_WITH_AUTORIGGING) && TITAN_WITH_AUTORIGGING

#include <rigcalibration/PcaParameterBlock.h>

#include <carbon/common/Format.h>
#include <carbon/common/Log.h>
#include <carbon/io/JsonIO.h>

#include <dna/Reader.h>
#include <dna/Writer.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <string>
#include <utility>
#include <vector>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

namespace
{

constexpr const char* kRetentionNone = "none";
constexpr const char* kRetentionCalibration = "calibration";
constexpr const char* kRetentionAll = "all";

constexpr const char* kSourceAutorigNeutral = "autorig_neutral";
constexpr const char* kSourceFittedNeutral = "fitted_neutral";
constexpr const char* kSourceExpandedFromNeutral = "expanded_from_neutral";
constexpr const char* kSourceExpandedByFit = "expanded_by_fit";
constexpr const char* kSourceCalibration = "calibration";

//! JsonElement has no float type, and WriteJson prints a Double through
//! TITAN_NAMESPACE::fmt::to_string(double), which uses max_digits10 for double. Re-parsing the
//! float's own max_digits10 text as a double keeps the stored number at the float's precision
//! rather than the double's, and static_cast<float> on read still returns the original bits,
//! because 9 significant decimal digits round-trip every finite float.
JsonElement FloatToJson(float value)
{
    return JsonElement(std::strtod(TITAN_NAMESPACE::fmt::to_string(value).c_str(), nullptr));
}

//! Both JSON number types are accepted: a float whose text has no fraction and no exponent
//! (1, -25000000) comes back out of the parser as an Int, not a Double.
bool JsonToFloat(const JsonElement& element, float& out)
{
    if (element.IsDouble())
    {
        out = static_cast<float>(element.Get<double>());
        return true;
    }
    if (element.IsInt())
    {
        out = static_cast<float>(element.Get<int64_t>());
        return true;
    }
    return false;
}

JsonElement VectorToJson(const Eigen::VectorXf& values)
{
    JsonElement array(JsonElement::JsonType::Array);
    for (Eigen::Index i = 0; i < values.size(); ++i)
    {
        array.Append(FloatToJson(values(i)));
    }
    return array;
}

bool JsonToVector(const JsonElement& element, Eigen::VectorXf& out)
{
    if (!element.IsArray())
    {
        return false;
    }

    const std::vector<JsonElement>& array = element.Array();
    Eigen::VectorXf values(static_cast<Eigen::Index>(array.size()));
    for (std::size_t i = 0; i < array.size(); ++i)
    {
        if (!JsonToFloat(array[i], values(static_cast<Eigen::Index>(i))))
        {
            return false;
        }
    }

    out = std::move(values);
    return true;
}

} // namespace

bool CarriesGeneCode(PcaParameterSource source)
{
    return (source == PcaParameterSource::AutorigNeutral) || (source == PcaParameterSource::FittedNeutral);
}

const char* PcaParameterSourceToString(PcaParameterSource source)
{
    const char* text = nullptr;
    switch (source)
    {
        case PcaParameterSource::AutorigNeutral:      text = kSourceAutorigNeutral;      break;
        case PcaParameterSource::FittedNeutral:       text = kSourceFittedNeutral;       break;
        case PcaParameterSource::ExpandedFromNeutral: text = kSourceExpandedFromNeutral; break;
        case PcaParameterSource::ExpandedByFit:       text = kSourceExpandedByFit;       break;
        case PcaParameterSource::Calibration:         text = kSourceCalibration;         break;
    }
    if (text == nullptr)
    {
        CARBON_CRITICAL("unhandled PcaParameterSource value {}", static_cast<int>(source));
    }
    return text;
}

bool PcaParameterSourceFromString(const std::string& text, PcaParameterSource& out)
{
    if (text == kSourceAutorigNeutral)      { out = PcaParameterSource::AutorigNeutral;      return true; }
    if (text == kSourceFittedNeutral)       { out = PcaParameterSource::FittedNeutral;       return true; }
    if (text == kSourceExpandedFromNeutral) { out = PcaParameterSource::ExpandedFromNeutral; return true; }
    if (text == kSourceExpandedByFit)       { out = PcaParameterSource::ExpandedByFit;       return true; }
    if (text == kSourceCalibration)         { out = PcaParameterSource::Calibration;         return true; }
    return false;
}

std::string SerializePcaBlock(const PcaParameterBlock& block)
{
    // JsonElement::operator[] throws on a missing key rather than inserting one, so an object is
    // always built up with Insert.
    JsonElement root(JsonElement::JsonType::Object);
    root.Insert("schema_version", JsonElement(static_cast<int64_t>(block.schemaVersion)));
    root.Insert("version_identifier", JsonElement(block.versionIdentifier));
    root.Insert("source", JsonElement(PcaParameterSourceToString(block.source)));

    if (CarriesGeneCode(block.source))
    {
        root.Insert("gene_code", VectorToJson(block.geneCode));
        root.Insert("identity_lambda", FloatToJson(block.identityLambda));
    }
    else
    {
        JsonElement expressions(JsonElement::JsonType::Object);
        for (const auto& [name, values] : block.expressions)
        {
            expressions.Insert(name, VectorToJson(values));
        }
        root.Insert("expressions", std::move(expressions));
    }

    return WriteJson(root, /*tabs=*/-1);
}

bool DeserializePcaBlock(const std::string& text, PcaParameterBlock& out)
{
    JsonElement root;
    try
    {
        root = ReadJson(text);
    }
    catch (const std::exception& e)
    {
        LOG_ERROR("[PCA-BLOCK] value is not valid JSON: {}", e.what());
        return false;
    }

    if (!root.IsObject())
    {
        LOG_ERROR("[PCA-BLOCK] top-level element is not an object");
        return false;
    }

    if (!root.Contains("schema_version") || !root["schema_version"].IsInt())
    {
        LOG_ERROR("[PCA-BLOCK] missing or non-integer 'schema_version'");
        return false;
    }

    PcaParameterBlock parsed;
    parsed.schemaVersion = static_cast<int>(root["schema_version"].Get<int64_t>());
    if (parsed.schemaVersion > kPcaParameterBlockSchemaVersion)
    {
        LOG_WARNING("[PCA-BLOCK] block declares schema_version {} but this build reads up to {}",
                    parsed.schemaVersion, kPcaParameterBlockSchemaVersion);
        return false;
    }

    if (!root.Contains("version_identifier") || !root["version_identifier"].IsString())
    {
        LOG_ERROR("[PCA-BLOCK] missing or non-string 'version_identifier'");
        return false;
    }
    parsed.versionIdentifier = root["version_identifier"].String();

    if (!root.Contains("source") || !root["source"].IsString())
    {
        LOG_ERROR("[PCA-BLOCK] missing or non-string 'source'");
        return false;
    }
    if (!PcaParameterSourceFromString(root["source"].String(), parsed.source))
    {
        LOG_ERROR("[PCA-BLOCK] 'source' is '{}', which is not one of '{}', '{}', '{}', '{}', '{}'",
                  root["source"].String(), kSourceAutorigNeutral, kSourceFittedNeutral,
                  kSourceExpandedFromNeutral, kSourceExpandedByFit, kSourceCalibration);
        return false;
    }

    if (CarriesGeneCode(parsed.source))
    {
        if (!root.Contains("gene_code") || !JsonToVector(root["gene_code"], parsed.geneCode))
        {
            LOG_ERROR("[PCA-BLOCK] source '{}' needs a 'gene_code' array of numbers",
                      PcaParameterSourceToString(parsed.source));
            return false;
        }
        if (!root.Contains("identity_lambda") || !JsonToFloat(root["identity_lambda"], parsed.identityLambda))
        {
            LOG_ERROR("[PCA-BLOCK] source '{}' needs a numeric 'identity_lambda'",
                      PcaParameterSourceToString(parsed.source));
            return false;
        }
    }
    else
    {
        if (!root.Contains("expressions") || !root["expressions"].IsObject())
        {
            LOG_ERROR("[PCA-BLOCK] source '{}' needs an 'expressions' object",
                      PcaParameterSourceToString(parsed.source));
            return false;
        }
        for (const auto& [name, element] : root["expressions"].Map())
        {
            Eigen::VectorXf values;
            if (!JsonToVector(element, values))
            {
                LOG_ERROR("[PCA-BLOCK] expression '{}' is not an array of numbers", name);
                return false;
            }
            parsed.expressions.emplace(name, std::move(values));
        }
    }

    out = std::move(parsed);
    return true;
}

// Call this on the FINAL writer, between its setFrom() and its write(). dna::Writer::setFrom
// copies the descriptor through clearMetaData(), so a setFrom issued after this call erases the
// block and leaves a perfectly valid DNA with nothing in it.
bool WritePcaBlockToDna(dna::Writer* writer, const char* key, const PcaParameterBlock& block)
{
    if (writer == nullptr)
    {
        LOG_ERROR("[PCA-BLOCK] WritePcaBlockToDna: null writer");
        return false;
    }
    if ((key == nullptr) || (*key == '\0'))
    {
        LOG_ERROR("[PCA-BLOCK] WritePcaBlockToDna: empty metadata key");
        return false;
    }

    const std::string json = SerializePcaBlock(block);
    const std::string versionKey = std::string(key) + kPcaMetaDataVersionSuffix;
    const std::string version = std::to_string(block.schemaVersion);

    writer->setMetaData(key, json.c_str());
    writer->setMetaData(versionKey.c_str(), version.c_str());
    return true;
}

bool ReadPcaBlockFromDna(const dna::Reader* reader, const char* key, PcaParameterBlock& out)
{
    if (reader == nullptr)
    {
        LOG_ERROR("[PCA-BLOCK] ReadPcaBlockFromDna: null reader");
        return false;
    }
    if ((key == nullptr) || (*key == '\0'))
    {
        LOG_ERROR("[PCA-BLOCK] ReadPcaBlockFromDna: empty metadata key");
        return false;
    }

    const auto value = reader->getMetaDataValue(key);
    if ((value.data() == nullptr) || (value.size() == 0u))
    {
        // Quiet, not a warning: getMetaDataValue reports an unknown key as a view over nullptr
        // with size 0, and a DNA written without a block is the ordinary case.
        return false;
    }

    if (!DeserializePcaBlock(std::string(value.data(), value.size()), out))
    {
        LOG_ERROR("[PCA-BLOCK] metadata key '{}' does not hold a readable block", key);
        return false;
    }
    return true;
}

const char* PcaMetaDataRetentionToString(PcaMetaDataRetention retention)
{
    const char* text = nullptr;
    switch (retention)
    {
        case PcaMetaDataRetention::None:        text = kRetentionNone;        break;
        case PcaMetaDataRetention::Calibration: text = kRetentionCalibration; break;
        case PcaMetaDataRetention::All:         text = kRetentionAll;         break;
    }
    if (text == nullptr)
    {
        CARBON_CRITICAL("unhandled PcaMetaDataRetention value {}", static_cast<int>(retention));
    }
    return text;
}

bool PcaMetaDataRetentionFromString(const std::string& text, PcaMetaDataRetention& out)
{
    if (text == kRetentionNone)        { out = PcaMetaDataRetention::None;        return true; }
    if (text == kRetentionCalibration) { out = PcaMetaDataRetention::Calibration; return true; }
    if (text == kRetentionAll)         { out = PcaMetaDataRetention::All;         return true; }
    return false;
}

std::vector<std::string> ApplyPcaMetaDataRetention(dna::Writer* writer,
                                                   const dna::Reader* reader,
                                                   PcaMetaDataRetention retention)
{
    if (writer == nullptr)
    {
        LOG_ERROR("[PCA-BLOCK] ApplyPcaMetaDataRetention: null writer");
        return {};
    }

    if (retention == PcaMetaDataRetention::All)
    {
        return {};
    }

    std::vector<std::string> toRemove =
    {
        kPcaCurrentMetaDataKey,
        std::string(kPcaCurrentMetaDataKey) + kPcaMetaDataVersionSuffix
    };
    if (retention == PcaMetaDataRetention::Calibration)
    {
        toRemove = { kPcaAutorigMetaDataKey, std::string(kPcaAutorigMetaDataKey) + kPcaMetaDataVersionSuffix };
    }
    else
    {
        toRemove.emplace_back(kPcaAutorigMetaDataKey);
        toRemove.emplace_back(std::string(kPcaAutorigMetaDataKey) + kPcaMetaDataVersionSuffix);
    }

    // Which keys were present is read from the reader's key list rather than from
    // getMetaDataValue, which reports a key holding an empty value exactly as it reports an absent
    // one. The deletion below is harmless either way; only the report needs to tell them apart.
    std::vector<std::string> present;
    if (reader != nullptr)
    {
        for (std::uint16_t i = 0; i < reader->getMetaDataCount(); ++i)
        {
            const auto key = reader->getMetaDataKey(i);
            present.emplace_back(key.data(), key.size());
        }
    }

    std::vector<std::string> removed;
    for (const std::string& key : toRemove)
    {
        // A null value deletes this one key. clearMetaData() would take the whole descriptor's
        // metadata with it, including entries this workstream never wrote.
        writer->setMetaData(key.c_str(), nullptr);

        if ((reader == nullptr) || (std::find(present.begin(), present.end(), key) != present.end()))
        {
            removed.push_back(key);
        }
    }

    return removed;
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)

#endif // TITAN_WITH_AUTORIGGING
