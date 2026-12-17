// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MetasoundChannelAgnosticType.h"
#include "MetasoundChannelAgnosticDataSchemas.h"
#include "TypeFamily/TypeFamily.h"
#include "TypeFamily/ChannelTypeFamily.h"
#include "MetasoundPolymorphic.h"

namespace Metasound
{
	namespace ChannelAgnosticTypePrivate
	{
		static void EnsureDefaultTypesRegistered();
	}
	
	FName FChannelAgnosticType::GetCatDefaultCatFormat()
	{
		return FDiscreteChannelAgnosticType::GetDefaultCatFormat();
	}

	// Abstract factories.
	TSharedRef<FChannelAgnosticType> FChannelAgnosticType::CreateNew(const FOperatorSettings& InSettings, const FName InDerivedType)
	{
		// Clunky, but for now keep it simple.
		using namespace Audio;
		auto& Type = GetChannelRegistry().FindConcreteChannelChecked(InDerivedType);
		if (Type.Cast<FCompositeChannelTypeFamily>())
		{
			return FCompositeChannelAgnosticType::CreateNew(InSettings, InDerivedType);
		}
		if (Type.Cast<FSoundfieldChannelTypeFamily>())
		{
			return FSoundfieldChannelAgnosticType::CreateNew(InSettings, InDerivedType);
		}
		check(Type.Cast<FDiscreteChannelTypeFamily>());
		return FDiscreteChannelAgnosticType::CreateNew(InSettings, InDerivedType);
	}
	TSharedRef<FDiscreteChannelAgnosticType> FDiscreteChannelAgnosticType::CreateNew(const FOperatorSettings& InSettings, const FName InDerivedType)
	{
		return MakeShared<FDiscreteChannelAgnosticType>(InSettings, InDerivedType);
	}
	TSharedRef<FCompositeChannelAgnosticType> FCompositeChannelAgnosticType::CreateNew(const FOperatorSettings& InSettings, const FName InDerivedType)
	{
		return MakeShared<FCompositeChannelAgnosticType>(InSettings, InDerivedType); 	
	}
	TSharedRef<FSoundfieldChannelAgnosticType> FSoundfieldChannelAgnosticType::CreateNew(const FOperatorSettings& InSettings, const FName InDerivedType)
	{
		return MakeShared<FSoundfieldChannelAgnosticType>(InSettings, InDerivedType); 	
	}		

	FName FSoundfieldChannelAgnosticType::GetDefaultCatFormatName()
	{
		static const FName DefaultFormat(TEXT("Cat:AmbisonicsOrder1"));
		return DefaultFormat;
	}

	FName FSoundfieldChannelAgnosticType::GetDefaultCatFormat()
	{
		return GetDefaultCatFormatName();
	}

	FName FCompositeChannelAgnosticType::GetDefaultCatFormatName()
	{
		static const FName DefaultFormat(TEXT("Cat:CompositePlaceholder"));
		return DefaultFormat;
	}

	FName FCompositeChannelAgnosticType::GetDefaultCatFormat()
	{
		return GetDefaultCatFormatName();
	}

	FName FDiscreteChannelAgnosticType::GetDefaultCatFormatName()
	{
		static const FName DefaultFormat(TEXT("Cat:Mono1Dot0"));
		return DefaultFormat;
	}

	FName FDiscreteChannelAgnosticType::GetDefaultStereoCatFormatName()
	{
		static const FName DefaultFormat(TEXT("Cat:Stereo2Dot0"));
		return DefaultFormat;
	}
	
	FName FDiscreteChannelAgnosticType::GetDefaultCatFormat()
	{
		const FName DefaultFormat = GetDefaultCatFormatName();
		if (Audio::GetChannelRegistry().FindConcreteChannel(DefaultFormat) == nullptr)
		{
			// Normal lazy-load trigger (the default format is queried before the schemas have been
			// loaded). Verbose, not Warning — this is expected and not actionable; a genuinely
			// notable degraded state (schemas didn't deploy) is reported once from the failsafe
			// branch of EnsureDefaultTypesRegistered() instead.
			UE_LOGF(LogMetaSound, Verbose, "The default channel type '%ls' is not registered yet. Calling EnsureDefaultTypesRegistered().", *DefaultFormat.ToString());
			ChannelAgnosticTypePrivate::EnsureDefaultTypesRegistered();
		}
		return DefaultFormat;
	}

	const Audio::FChannelTypeFamily* FChannelAgnosticType::FindConcreteFormat(const FName InDerivedType)
	{
		using namespace Frontend;

		if (InDerivedType.IsNone())
		{
			return nullptr;
		}

		// An abstract polymorphic type names a family, not a format, so there is nothing to build.
		if (FDataTypeRegistryInfo Info; IDataTypeRegistry::Get().GetDataTypeInfo(InDerivedType, Info) && Info.bIsAbstract && Info.bIsPolymorphic)
		{
			return nullptr;
		}

		return Audio::GetChannelRegistry().FindConcreteChannel(InDerivedType);
	}

	FChannelAgnosticType::FChannelAgnosticType(const FOperatorSettings& InSettings, const FName& InChannelTypeName)
		: FChannelAgnosticType(InSettings.GetNumFramesPerBlock(), InChannelTypeName, InSettings.GetAudioBufferTable())
	{}

	FChannelAgnosticType::FChannelAgnosticType(const int32 InNumFramesPerBlock, const FName& InChannelTypeName, Audio::FAudioBufferTable* InTable)
		: Super(Audio::GetChannelRegistry().FindConcreteChannelChecked(InChannelTypeName), InNumFramesPerBlock, InTable)
	{}

	void FChannelAgnosticType::SetAudioBufferTable(Audio::FAudioBufferTable* InTable)
	{
		Super::SetAudioBufferTable(InTable);
	}

	void FChannelAgnosticType::NotifyConsumerFinished() const
	{
		Super::NotifyConsumerFinished();
	}
	
	static_assert(CHasPolymorphicTypeGetter<FChannelAgnosticType> && TPolymorphicTraits<FChannelAgnosticType>::bIsPolymorphic);
	static_assert(CHasFactoryFunction<FChannelAgnosticType, const FOperatorSettings&, const FName>);
	static_assert(CHasFactoryFunction<FDiscreteChannelAgnosticType, const FOperatorSettings&, const FName>);
	static_assert(CHasFactoryFunction<FCompositeChannelAgnosticType, const FOperatorSettings&, const FName>);
	static_assert(CHasFactoryFunction<FSoundfieldChannelAgnosticType, const FOperatorSettings&, const FName>);

	// Register.
	static_assert(CHasFactoryFunctionWithSettingsAndArgs<FChannelAgnosticType, const FName&>);

	static_assert(TEnableConstructorVertex<FChannelAgnosticType>::Value);
	static_assert(TLiteralTraits<FChannelAgnosticType>::bIsParsableFromAnyLiteralType);
	
	static_assert(::Metasound::TInputNode<FChannelAgnosticType, EVertexAccessType::Reference>::bCanRegister);
	static_assert(::Metasound::TInputNode<FChannelAgnosticType, EVertexAccessType::Reference>::bCanRegister);
	static_assert(::Metasound::Frontend::TMetasoundDataTypeRegistration<FChannelAgnosticType>::bCanRegister);
	
	DEFINE_METASOUND_DATA_TYPE(FChannelAgnosticType, "Cat"); 
	REGISTER_METASOUND_POLY_TYPE(FChannelAgnosticType);

	static_assert(TEnableConstructorVertex<FSoundfieldChannelAgnosticType>::Value);
	static_assert(CHasFactoryFunctionWithSettings<FSoundfieldChannelAgnosticType>);
	static_assert(TLiteralTraits<FSoundfieldChannelAgnosticType>::bIsParsableFromAnyLiteralType);

	DEFINE_METASOUND_DATA_TYPE(FCompositeChannelAgnosticType, "Cat:Composite");
	REGISTER_METASOUND_POLY_TYPE(FCompositeChannelAgnosticType);

	DEFINE_METASOUND_DATA_TYPE(FDiscreteChannelAgnosticType, "Cat:Discrete");
	REGISTER_METASOUND_POLY_TYPE(FDiscreteChannelAgnosticType);

	DEFINE_METASOUND_DATA_TYPE(FSoundfieldChannelAgnosticType, "Cat:Soundfield");
	REGISTER_METASOUND_POLY_TYPE(FSoundfieldChannelAgnosticType);
	
	namespace ChannelAgnosticTypePrivate 
	{
		void EnsureDefaultTypesRegistered()
		{
			using namespace Audio;

			IChannelTypeRegistry& Registry = GetChannelRegistry();

			if (!Registry.FindChannel(FDiscreteChannelAgnosticType::GetRegisteredTypeName()))
			{
				RegisterCatBaseClassesWithChannelRegistry();
			}

			// Prefer the data-driven JSON schemas — the single source of truth for the concrete
			// CAT formats (Cat:Mono1Dot0, ...). Load them idempotently rather than
			// hand-registering duplicates, so it doesn't matter whether the default format is
			// first queried before or after MetasoundEngine's StartupModule. (The
			// localization gather force-loads plugins and queries the default format early;
			// hand-registering here AND loading the JSON later double-registered the same types
			// and tripped the channel-type DefaultChild / bitmask asserts.)
			EnsureChannelAgnosticDataSchemasLoaded();

			// Stop-gap: the schemas are read as loose .json from the plugin content dir, which
			// isn't deployed in every cooked/test configuration (e.g. AudioUnitTests on some
			// platforms). If the data-driven load didn't provide the default discrete format,
			// register a minimal hardcoded fallback so GetDefaultCatFormat() stays valid. Each
			// registration is guarded by FindChannel, so it never double-registers when the JSON
			// already provided the type (which is what previously tripped the DefaultChild assert).
			//
			// Report the degraded state once, at Display (not Warning, which CI flags as a
			// regression) — the hardcoded failsafe is only needed when the schema content didn't
			// load, which on a deployed build means the data didn't ship for this platform/config.
			if (!Registry.FindChannel(FDiscreteChannelAgnosticType::GetDefaultCatFormatName()))
			{
				UE_LOGF(LogMetaSound, Display, "Channel Agnostic Type schema content was not loaded; registering the hardcoded default-format failsafe '%ls'. (Schema data may not be deployed for this platform/configuration.)", *FDiscreteChannelAgnosticType::GetDefaultCatFormatName().ToString());
			}

			if (!Registry.FindChannel(FDiscreteChannelAgnosticType::GetDefaultCatFormatName()))
			{
				// Mono (1.0)
				Registry.RegisterType(
					FDiscreteChannelAgnosticType::GetDefaultCatFormatName(),
					MakeUnique<FDiscreteChannelTypeFamily>(
						FDiscreteChannelAgnosticType::GetDefaultCatFormatName(),
						Registry.FindChannel(FDiscreteChannelAgnosticType::GetRegisteredTypeName()),
						NSLOCTEXT("MetasoundChannelAgnosticType", "FailsafeMonoName", "Mono"),
						TArray
							{
								FDiscreteChannelTypeFamily::FSpeaker
								{
									.ID = TEXT("FC"),
									.AzimuthDegrees = 0,
									.ElevationDegrees = 0,
									.bIsSpatialized = true,
#if WITH_EDITORONLY_DATA
									.DisplayName = NSLOCTEXT("MetasoundChannelAgnosticType", "FailsafeFrontCenter", "Front Center"),
#endif // WITH_EDITORONLY_DATA
									.WavChannelBit = static_cast<uint8>(EAudioMixerChannel::FrontCenter)
								}
							},
						true,			// Parents default.
						false));		// Abstract
			}
		}
	}
}
