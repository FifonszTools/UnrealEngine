// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// uLang Parser Public API

#pragma once
#include "Compiler/Legacy/VerseLegacyPrelude.h"

#include "AutoRTFM/Defines.h"
#include "uLang/Common/Algo/Cases.h"
#include "uLang/Common/Containers/Map.h"
#include "uLang/Common/Containers/SharedPointerArray.h"
#include "uLang/Common/Misc/Event.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"

namespace VerseLegacy
{
enum class EBuildPhase : uint8_t
{
    Parse,
    SemanticAnalysis,
    Localization,
    IrGeneration,
    CodeGen,
    Link,
    // Additional build phases should go above this line.
    Num,
};

enum class EBuildEvent
{
    EntitlementSubclassDefinition,
    FunctionDefinition,
    ClassDefinition,
    TopLevelDefinition,
    PredictsFunctionDefinition,
    PredictsVarDefinition,
    UseOfExperimentalDefinition,
    UseOfDeprecatedDefinition,
    UseOfDiscontinuedDefinition,
    MissingEntitlement,
    ExportedMetadata,
    PhaseStarted,
    PhaseCompleted,
    DeprecatedTypeMarker,
};

struct SBuildEventInfo
{
    SBuildEventInfo(EBuildEvent Type, uint32_t Int32)
        : Type{Type}
        , Int32{Int32}
    {
    }

    SBuildEventInfo(EBuildEvent Type, CUTF8String String)
        : Type{Type}
        , String{Move(String)}
    {
    }

    SBuildEventInfo() = delete;

    SBuildEventInfo(const SBuildEventInfo&) = delete;

    SBuildEventInfo(SBuildEventInfo&&) = delete;

    SBuildEventInfo& operator=(const SBuildEventInfo&) = delete;

    SBuildEventInfo& operator=(SBuildEventInfo&&) = delete;

    ~SBuildEventInfo()
    {
        if (Type == Cases<EBuildEvent::UseOfExperimentalDefinition, EBuildEvent::UseOfDeprecatedDefinition, EBuildEvent::UseOfDiscontinuedDefinition, EBuildEvent::MissingEntitlement, EBuildEvent::ExportedMetadata, EBuildEvent::DeprecatedTypeMarker>)
        {
            String.~CUTF8String();
        }
        else
        {
            Int32.~uint32_t();
        }
    }

    EBuildEvent Type;
    union
    {
        uint32_t Int32;
        CUTF8String String;
    };
};

/// A single piece of exported metadata from a Verse definition annotated with @export_metadata.
struct AUTORTFM_ENABLE SExportedMetadata
{
    CUTF8String Category;
    CUTF8String Key;
    CUTF8String Value;
    // TODO: (yiliang.siew) Deprecate this and store the Verse path of the immediate enclosing scope that is actually referencing said definition.
    CUTF8String SourceFilePath; // Filesystem path of the .verse file that *referenced* the annotated definition (not the file declaring it).

    bool operator==(const SExportedMetadata& Other) const
    {
        return Category == Other.Category
            && Key == Other.Key
            && Value == Other.Value
            && SourceFilePath == Other.SourceFilePath;
    }

    /// Serialize to a pipe-delimited string for real-time event broadcasting only.
    /// The build-event channel (SBuildEventInfo's tagged union) carries only uint32 or
    /// CUTF8String, so structured payloads must be encoded.  Fields are NOT escaped:
    /// the producer is expected to have rejected '|' inside any user-controlled field
    /// at semantic-analysis time (see ErrSemantic_ExportMetadataFieldContainsDelimiter).
    /// FromEventString is the canonical inverse and is the only supported decoder --
    /// persistent consumers should read SBuildStatistics::ExportedMetadata directly.
    CUTF8String ToEventString() const { return CUTF8String("%s|%s|%s|%s", Category.AsCString(), Key.AsCString(), Value.AsCString(), SourceFilePath.AsCString()); }

    /// Inverse of ToEventString.  Returns empty TOptional if the payload does not
    /// contain exactly three '|' separators (would indicate format drift between
    /// producer and consumer; if it ever fires in practice, treat as a bug).
    static TOptional<SExportedMetadata> FromEventString(const CUTF8StringView Payload)
    {
        const UTF8Char* const Data = Payload.Data();
        const int32_t Len = Payload.ByteLen();
        int32_t Sep[3];
        int32_t NumFound = 0;
        for (int32_t I = 0; I < Len; ++I)
        {
            if (Data[I] == '|')
            {
                if (NumFound >= 3)
                {
                    // Excess separator -- producer/consumer format drift.
                    return {};
                }
                Sep[NumFound++] = I;
            }
        }
        if (NumFound != 3)
        {
            return {};
        }
        SExportedMetadata Result;
        Result.Category       = CUTF8String(CUTF8StringView(Data,                Data + Sep[0]));
        Result.Key            = CUTF8String(CUTF8StringView(Data + Sep[0] + 1,   Data + Sep[1]));
        Result.Value          = CUTF8String(CUTF8StringView(Data + Sep[1] + 1,   Data + Sep[2]));
        Result.SourceFilePath = CUTF8String(CUTF8StringView(Data + Sep[2] + 1,   Data + Len));
        return Result;
    }
};

/// A @deprecated/@discontinued type definition (class/struct/interface/enum), recorded as the
/// definition is analyzed. Consumers join these against reflected UE types for the serialized-usage
/// telemetry; the naming inputs are carried raw - deriving the reflected type's cooked name from
/// them is the consumer's concern.
struct SDeprecatedTypeMarker
{
    CUTF8String PackageName;           ///< Name of the defining package.
    CUTF8String PackageRelativePath;   ///< Parametric-type scope path, '/'-separated, package-relative.
    CUTF8String QualifiedName;         ///< Telemetry identity (MakeQualifiedNameForUsageTelemetry).
    CUTF8String ImportAsPath;          ///< Reflected type path named by @import_as, which replaces the derived cooked name.
    bool bPackageAllowsNative = false; ///< The defining package allows native types (a cooked-name input).
    bool bDiscontinuedAtUploadVersion = false;  ///< The cutoff is reached at UploadedAtFNVersion. A use is an error.
    bool bDiscontinuedAtCurrentVersion = false; ///< The cutoff is reached at CurrentFNVersion. Telemetry reports this.

    bool operator==(const SDeprecatedTypeMarker& Other) const
    {
        return PackageName == Other.PackageName
            && PackageRelativePath == Other.PackageRelativePath
            && QualifiedName == Other.QualifiedName
            && ImportAsPath == Other.ImportAsPath
            && bPackageAllowsNative == Other.bPackageAllowsNative
            && bDiscontinuedAtUploadVersion == Other.bDiscontinuedAtUploadVersion
            && bDiscontinuedAtCurrentVersion == Other.bDiscontinuedAtCurrentVersion;
    }

    /// Serialize to a pipe-delimited string for real-time event broadcasting only (the build-event
    /// channel carries only uint32 or CUTF8String; see SExportedMetadata::ToEventString). Fields are
    /// not escaped: the scope-path and qualified-name fields are joined Verse identifiers (the lexer
    /// rejects '|'), package names are mount/file names and @import_as paths are UE object paths,
    /// where '|' is likewise invalid.
    CUTF8String ToEventString() const
    {
        return CUTF8String("%s|%s|%s|%s|%c|%c|%c",
            PackageName.AsCString(),
            PackageRelativePath.AsCString(),
            QualifiedName.AsCString(),
            ImportAsPath.AsCString(),
            bPackageAllowsNative ? '1' : '0',
            bDiscontinuedAtUploadVersion ? '1' : '0',
            bDiscontinuedAtCurrentVersion ? '1' : '0');
    }

    /// Inverse of ToEventString. Returns empty on any format mismatch - producer/consumer drift or a
    /// field violating the no-'|' expectation above; if it ever fires in practice, treat as a bug.
    static TOptional<SDeprecatedTypeMarker> FromEventString(const CUTF8StringView Payload)
    {
        const UTF8Char* const Data = Payload.Data();
        const int32_t Len = Payload.ByteLen();
        int32_t Sep[6];
        int32_t NumFound = 0;
        for (int32_t I = 0; I < Len; ++I)
        {
            if (Data[I] == '|')
            {
                if (NumFound >= 6)
                {
                    return {};
                }
                Sep[NumFound++] = I;
            }
        }
        if (NumFound != 6)
        {
            return {};
        }
        const CUTF8StringView AllowsNative(Data + Sep[3] + 1, Data + Sep[4]);
        const CUTF8StringView DiscontinuedAtUpload(Data + Sep[4] + 1, Data + Sep[5]);
        const CUTF8StringView DiscontinuedAtCurrent(Data + Sep[5] + 1, Data + Len);
        const auto IsFlag = [](const CUTF8StringView& Field) { return Field == "0" || Field == "1"; };
        if (!IsFlag(AllowsNative) || !IsFlag(DiscontinuedAtUpload) || !IsFlag(DiscontinuedAtCurrent))
        {
            return {};
        }
        SDeprecatedTypeMarker Result;
        Result.PackageName                  = CUTF8String(CUTF8StringView(Data,              Data + Sep[0]));
        Result.PackageRelativePath          = CUTF8String(CUTF8StringView(Data + Sep[0] + 1, Data + Sep[1]));
        Result.QualifiedName                = CUTF8String(CUTF8StringView(Data + Sep[1] + 1, Data + Sep[2]));
        Result.ImportAsPath                 = CUTF8String(CUTF8StringView(Data + Sep[2] + 1, Data + Sep[3]));
        Result.bPackageAllowsNative         = AllowsNative == "1";
        Result.bDiscontinuedAtUploadVersion  = DiscontinuedAtUpload == "1";
        Result.bDiscontinuedAtCurrentVersion = DiscontinuedAtCurrent == "1";
        return Result;
    }
};

/// Various statistics for a given build that can be used in analytics.
struct SBuildStatistics
{
    uint32_t NumEntitlementSubclasses = 0;
    uint32_t NumFunctions = 0;
    uint32_t NumClasses = 0;
    uint32_t NumTopLevelDefinitions = 0;
    /// User-authored functions with the `<predicts>` effect, a subset of NumFunctions; overriding functions count, like in NumFunctions.
    uint32_t NumPredictsFunctions = 0;
    /// User-authored data members with the `<predicts>` attribute, one per field: an `<override>` only changes an inherited field's default and is not counted.
    uint32_t NumPredictsVars = 0;
    TArray<CUTF8String> UsesOfExperimentalDefinitions;
    TArray<CUTF8String> UsesOfDeprecatedDefinitions;
    TArray<CUTF8String> UsesOfDiscontinuedDefinitions;
    TArray<CUTF8String> MissingEntitlements;
    TArray<SExportedMetadata> ExportedMetadata;
    TArray<SDeprecatedTypeMarker> DeprecatedTypeMarkers;
};

// Accumulated issues for full set of compilation passes
class CDiagnostics : public CSharedMix
{
public:

    // Just warnings (no info or errors)
    int32_t                         GetWarningNum() const;

    // Just errors (no info or warnings)
    bool                            HasErrors() const { return _Glitches.ContainsByPredicate([](const SGlitch* Glitch) -> bool { return Glitch->_Result.IsError(); }); }
    int32_t                         GetErrorNum() const;

    // Any type of glitch including info, warnings and errors
    bool                            HasGlitches() const { return _Glitches.IsFilled(); }
    int32_t                         GetGlitchNum() const { return _Glitches.Num(); }
    const TSRefArray<SGlitch>&      GetGlitches() const { return _Glitches; }

    bool HasUseOfExperimentalDefinition() const { return !_Statistics.UsesOfExperimentalDefinitions.IsEmpty(); }
    bool HasUseOfDeprecatedDefinition() const { return !_Statistics.UsesOfDeprecatedDefinitions.IsEmpty(); }
    bool HasUseOfDiscontinuedDefinition() const { return !_Statistics.UsesOfDiscontinuedDefinitions.IsEmpty(); }
    const SBuildStatistics& GetStatistics() const
    {
        return _Statistics;
    }

    /// What one package contributed, or null if it contributed nothing. Cached and replayed on a build that skips it.
    const SBuildStatistics* FindStatisticsForPackage(const CUTF8String& PackageName) const
    {
        return _StatisticsByPackage.Find(PackageName);
    }

    void Reset()
    {
        _Glitches.Empty();
    }

    void AppendGlitch(const TSRef<SGlitch>& Glitch)
    {
        _Glitches.Add(Glitch);
        _OnGlitchEvent.Broadcast(Glitch);
    }

    void AppendGlitch(const TSPtr<SGlitch>& Glitch)
    {
        AppendGlitch(Glitch.AsRef());
    }

    void AppendGlitch(SGlitchResult&& Result, SGlitchLocus&& Locus)
    {
        AppendGlitch(TSRef<SGlitch>::New(Move(Result), Move(Locus)));
    }

    void AppendGlitch(SGlitchResult&& Result)
    {
        AppendGlitch(TSRef<SGlitch>::New(Move(Result), SGlitchLocus()));
    }

    void AppendGlitches(TSRefArray<SGlitch>& Glitches)
    {
        for (const TSRef<SGlitch>& NewGlitch : Glitches)
        {
            _OnGlitchEvent.Broadcast(NewGlitch);
        }
        _Glitches.Append(Glitches);
    }

    void Append(CDiagnostics&& Other)
    {
        for (const TSRef<SGlitch>& NewGlitch : Other._Glitches)
        {
            _OnGlitchEvent.Broadcast(NewGlitch);
        }
        _Glitches.Append(Move(Other._Glitches));

        if (_bStatisticsSuppressed)
        {
            return;
        }

        _OnBuildStatisticEvent.Broadcast({EBuildEvent::EntitlementSubclassDefinition, Other._Statistics.NumEntitlementSubclasses});
        _Statistics.NumEntitlementSubclasses += Other._Statistics.NumEntitlementSubclasses;

        _Statistics.NumClasses += Other._Statistics.NumClasses;

        _Statistics.NumFunctions += Other._Statistics.NumFunctions;

        _Statistics.NumTopLevelDefinitions += Other._Statistics.NumTopLevelDefinitions;

        _Statistics.NumPredictsFunctions += Other._Statistics.NumPredictsFunctions;
        _Statistics.NumPredictsVars += Other._Statistics.NumPredictsVars;

        for (CUTF8String UseOfExperimentalDefinition : Other._Statistics.UsesOfExperimentalDefinitions)
        {
            _OnBuildStatisticEvent.Broadcast({EBuildEvent::UseOfExperimentalDefinition, Move(UseOfExperimentalDefinition)});
        }
        _Statistics.UsesOfExperimentalDefinitions.Append(Other._Statistics.UsesOfExperimentalDefinitions);

        for (CUTF8String UseOfDeprecatedDefinition : Other._Statistics.UsesOfDeprecatedDefinitions)
        {
            _OnBuildStatisticEvent.Broadcast({EBuildEvent::UseOfDeprecatedDefinition, Move(UseOfDeprecatedDefinition)});
        }
        _Statistics.UsesOfDeprecatedDefinitions.Append(Other._Statistics.UsesOfDeprecatedDefinitions);

        for (CUTF8String UseOfDiscontinuedDefinition : Other._Statistics.UsesOfDiscontinuedDefinitions)
        {
            _OnBuildStatisticEvent.Broadcast({EBuildEvent::UseOfDiscontinuedDefinition, Move(UseOfDiscontinuedDefinition)});
        }
        _Statistics.UsesOfDiscontinuedDefinitions.Append(Other._Statistics.UsesOfDiscontinuedDefinitions);

        for (const CUTF8String& MissingEntitlement : Other._Statistics.MissingEntitlements)
        {
            _OnBuildStatisticEvent.Broadcast({EBuildEvent::MissingEntitlement, MissingEntitlement});
        }
        _Statistics.MissingEntitlements.Append(Other._Statistics.MissingEntitlements);

        for (const SExportedMetadata& Entry : Other._Statistics.ExportedMetadata)
        {
            if (!_Statistics.ExportedMetadata.ContainsByPredicate([&Entry](const SExportedMetadata& Existing) { return Existing == Entry; }))
            {
                _OnBuildStatisticEvent.Broadcast({EBuildEvent::ExportedMetadata, Entry.ToEventString()});
                _Statistics.ExportedMetadata.Emplace(Entry);
            }
        }

        for (const SDeprecatedTypeMarker& Marker : Other._Statistics.DeprecatedTypeMarkers)
        {
            if (!_Statistics.DeprecatedTypeMarkers.ContainsByPredicate([&Marker](const SDeprecatedTypeMarker& Existing) { return Existing == Marker; }))
            {
                _OnBuildStatisticEvent.Broadcast({EBuildEvent::DeprecatedTypeMarker, Marker.ToEventString()});
                _Statistics.DeprecatedTypeMarkers.Emplace(Marker);
            }
        }

        for (const auto& Pair : Other._StatisticsByPackage)
        {
            const SBuildStatistics& Source = Pair._Value;
            SBuildStatistics& Destination = _StatisticsByPackage[Pair._Key];
            Destination.NumFunctions += Source.NumFunctions;
            Destination.NumClasses += Source.NumClasses;
            Destination.NumTopLevelDefinitions += Source.NumTopLevelDefinitions;
            Destination.NumPredictsFunctions += Source.NumPredictsFunctions;
            Destination.NumPredictsVars += Source.NumPredictsVars;
            Destination.UsesOfExperimentalDefinitions.Append(Source.UsesOfExperimentalDefinitions);
            Destination.UsesOfDeprecatedDefinitions.Append(Source.UsesOfDeprecatedDefinitions);
            Destination.UsesOfDiscontinuedDefinitions.Append(Source.UsesOfDiscontinuedDefinitions);
        }
    }

    class CStatisticsSuppressor
    {
    public:
        CStatisticsSuppressor(const CStatisticsSuppressor&) = delete;
        CStatisticsSuppressor& operator=(const CStatisticsSuppressor&) = delete;

        explicit CStatisticsSuppressor(CDiagnostics& InDiagnostics)
            : _Diagnostics(InDiagnostics)
            , _bWasSuppressed(InDiagnostics._bStatisticsSuppressed)
        {
            _Diagnostics._bStatisticsSuppressed = true;
        }
        ~CStatisticsSuppressor() { _Diagnostics._bStatisticsSuppressed = _bWasSuppressed; }

    private:
        CDiagnostics& _Diagnostics;
        bool _bWasSuppressed;
    };

    void AppendEntitlementSubclasses(uint32_t Count)
    {
        if (_bStatisticsSuppressed) { return; }
        _Statistics.NumEntitlementSubclasses += Count;
        _OnBuildStatisticEvent.Broadcast({EBuildEvent::EntitlementSubclassDefinition, Count});
    }

    void AppendFunctionDefinition(const uint32_t Count, const CUTF8String& PackageName)
    {
        if (_bStatisticsSuppressed) { return; }
        _Statistics.NumFunctions += Count;
        if (SBuildStatistics* PackageStatistics = FindOrAddStatisticsForPackage(PackageName))
        {
            PackageStatistics->NumFunctions += Count;
        }
        _OnBuildStatisticEvent.Broadcast({EBuildEvent::FunctionDefinition, Count});
    }

    void AppendClassDefinition(const uint32_t Count, const CUTF8String& PackageName)
    {
        if (_bStatisticsSuppressed) { return; }
        _Statistics.NumClasses += Count;
        if (SBuildStatistics* PackageStatistics = FindOrAddStatisticsForPackage(PackageName))
        {
            PackageStatistics->NumClasses += Count;
        }
        _OnBuildStatisticEvent.Broadcast({EBuildEvent::ClassDefinition, Count});
    }

    void AppendTopLevelDefinition(const uint32_t Count, const CUTF8String& PackageName)
    {
        if (_bStatisticsSuppressed) { return; }
        _Statistics.NumTopLevelDefinitions += Count;
        if (SBuildStatistics* PackageStatistics = FindOrAddStatisticsForPackage(PackageName))
        {
            PackageStatistics->NumTopLevelDefinitions += Count;
        }
        _OnBuildStatisticEvent.Broadcast({EBuildEvent::TopLevelDefinition, Count});
    }

    void AppendPredictsFunctionDefinition(const uint32_t Count, const CUTF8String& PackageName)
    {
        if (_bStatisticsSuppressed) { return; }
        _Statistics.NumPredictsFunctions += Count;
        if (SBuildStatistics* PackageStatistics = FindOrAddStatisticsForPackage(PackageName))
        {
            PackageStatistics->NumPredictsFunctions += Count;
        }
        _OnBuildStatisticEvent.Broadcast({EBuildEvent::PredictsFunctionDefinition, Count});
    }

    void AppendPredictsVarDefinition(const uint32_t Count, const CUTF8String& PackageName)
    {
        if (_bStatisticsSuppressed) { return; }
        _Statistics.NumPredictsVars += Count;
        if (SBuildStatistics* PackageStatistics = FindOrAddStatisticsForPackage(PackageName))
        {
            PackageStatistics->NumPredictsVars += Count;
        }
        _OnBuildStatisticEvent.Broadcast({EBuildEvent::PredictsVarDefinition, Count});
    }

    void AppendUseOfExperimentalDefinition(CUTF8String UseOfExperimentalDefinition, const CUTF8String& PackageName)
    {
        if (_bStatisticsSuppressed) { return; }
        _Statistics.UsesOfExperimentalDefinitions.Emplace(UseOfExperimentalDefinition);
        if (SBuildStatistics* PackageStatistics = FindOrAddStatisticsForPackage(PackageName))
        {
            PackageStatistics->UsesOfExperimentalDefinitions.Emplace(UseOfExperimentalDefinition);
        }
        _OnBuildStatisticEvent.Broadcast({EBuildEvent::UseOfExperimentalDefinition, Move(UseOfExperimentalDefinition)});
    }

    void AppendUseOfDeprecatedDefinition(CUTF8String UseOfDeprecatedDefinition, const CUTF8String& PackageName)
    {
        if (_bStatisticsSuppressed) { return; }
        _Statistics.UsesOfDeprecatedDefinitions.Emplace(UseOfDeprecatedDefinition);
        if (SBuildStatistics* PackageStatistics = FindOrAddStatisticsForPackage(PackageName))
        {
            PackageStatistics->UsesOfDeprecatedDefinitions.Emplace(UseOfDeprecatedDefinition);
        }
        _OnBuildStatisticEvent.Broadcast({EBuildEvent::UseOfDeprecatedDefinition, Move(UseOfDeprecatedDefinition)});
    }

    void AppendUseOfDiscontinuedDefinition(CUTF8String UseOfDiscontinuedDefinition, const CUTF8String& PackageName)
    {
        if (_bStatisticsSuppressed) { return; }
        _Statistics.UsesOfDiscontinuedDefinitions.Emplace(UseOfDiscontinuedDefinition);
        if (SBuildStatistics* PackageStatistics = FindOrAddStatisticsForPackage(PackageName))
        {
            PackageStatistics->UsesOfDiscontinuedDefinitions.Emplace(UseOfDiscontinuedDefinition);
        }
        _OnBuildStatisticEvent.Broadcast({EBuildEvent::UseOfDiscontinuedDefinition, Move(UseOfDiscontinuedDefinition)});
    }

    void AppendMissingEntitlement(CUTF8String MissingEntitlement)
    {
        if (_bStatisticsSuppressed) { return; }
        _Statistics.MissingEntitlements.Emplace(MissingEntitlement);
        _OnBuildStatisticEvent.Broadcast({EBuildEvent::MissingEntitlement, Move(MissingEntitlement)});
    }

    void AppendExportedMetadata(CUTF8String Category, CUTF8String Key, CUTF8String Value, CUTF8String SourceFilePath)
    {
        if (_bStatisticsSuppressed) { return; }
        SExportedMetadata Entry{Move(Category), Move(Key), Move(Value), Move(SourceFilePath)};
        if (!_Statistics.ExportedMetadata.ContainsByPredicate([&Entry](const SExportedMetadata& Existing) { return Existing == Entry; }))
        {
            _OnBuildStatisticEvent.Broadcast({EBuildEvent::ExportedMetadata, Entry.ToEventString()});
            _Statistics.ExportedMetadata.Emplace(Move(Entry));
        }
    }

    void AppendDeprecatedTypeMarker(SDeprecatedTypeMarker Marker)
    {
        if (_bStatisticsSuppressed) { return; }
        if (!_Statistics.DeprecatedTypeMarkers.ContainsByPredicate([&Marker](const SDeprecatedTypeMarker& Existing) { return Existing == Marker; }))
        {
            _OnBuildStatisticEvent.Broadcast({EBuildEvent::DeprecatedTypeMarker, Marker.ToEventString()});
            _Statistics.DeprecatedTypeMarkers.Emplace(Move(Marker));
        }
    }

    void BeginPhase(EBuildPhase Phase)
    {
        _OnBuildStatisticEvent.Broadcast({EBuildEvent::PhaseStarted, static_cast<uint32_t>(Phase)});
    }

    void EndPhase(EBuildPhase Phase)
    {
        _OnBuildStatisticEvent.Broadcast({EBuildEvent::PhaseCompleted, static_cast<uint32_t>(Phase)});
    }

    using COnGlitchEvent = TEvent<const TSRef<SGlitch>&>;
    COnGlitchEvent::Registrar& OnGlitchEvent() { return _OnGlitchEvent; }

    using COnBuildStatisticEvent = TEvent<const SBuildEventInfo&>;
    COnBuildStatisticEvent::Registrar& OnBuildStatisticEvent() { return _OnBuildStatisticEvent; }

protected:
    SBuildStatistics* FindOrAddStatisticsForPackage(const CUTF8String& PackageName)
    {
        if (PackageName.IsEmpty())
        {
            return nullptr;
        }
        return &_StatisticsByPackage[PackageName];
    }

    // All the issues encountered across all the phases (Parser and SemanticAnalyzer)
    TSRefArray<SGlitch> _Glitches;

    SBuildStatistics _Statistics;

    // _Statistics split by producing package, keyed by CAstPackage::_Name. Only attributed fields are populated.
    TMap<CUTF8String, SBuildStatistics> _StatisticsByPackage;

    // Set by CStatisticsSuppressor while a throwaway analysis pass runs.
    bool _bStatisticsSuppressed = false;

    COnGlitchEvent _OnGlitchEvent;
    COnBuildStatisticEvent _OnBuildStatisticEvent;
};
}
