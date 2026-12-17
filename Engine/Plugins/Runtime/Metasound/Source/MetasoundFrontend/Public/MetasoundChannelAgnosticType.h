// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MetasoundPolymorphic.h"
#include "ChannelAgnostic/ChannelAgnosticType.h"
#include "ChannelAgnostic/ChannelAgnosticTranscoding.h"
#include "MetasoundAudioBuffer.h"
#include "MetasoundDataTypeRegistrationMacro.h"

#define UE_API METASOUNDFRONTEND_API

namespace Metasound
{
	class FChannelAgnosticType : public Audio::FChannelAgnosticType
	{
	public:
		UE_NONCOPYABLE(FChannelAgnosticType)
		using Super = Audio::FChannelAgnosticType;

		static FName GetRegisteredTypeName()
		{
			static const FName Name("Cat");			
			return Name;
		}				
		
		PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS		
				
		// Metasound Polymorphic Type Id+Name. (required for intrusive references to work).
		const FName& GetDataTypeName() const { return GetType().GetName(); }
		const void* GetDataTypeId() const { return &GetType(); }

		bool TranscodeTo(const Audio::ChannelAgnosticTranscoder::FTranscoder& InTranscoder, TArrayView<FAudioBuffer* const> InOutDestinations) const
		{
			Audio::FAudioBufferTable* ChannelTable = GetTable();
			if (ChannelTable == nullptr)
			{
				return false;
			}

			Audio::TStackAudioBufferWriteHandles<> DestinationHandles;
			if (!FAudioBuffer::GatherHandlesForWrite(InOutDestinations, *ChannelTable, DestinationHandles))
			{
				return false;
			}

			Audio::TStackAudioBufferHandles<> SourceHandles;
			GatherHandlesForRead(SourceHandles);

			const Audio::ChannelAgnosticTranscoder::FTranscodeParams Params
			{
				SourceHandles,
				DestinationHandles,
				*ChannelTable,
				NumFrames()
			};

			InTranscoder(Params);
			return true;
		}

		// Re-exported so central delivery links via MetasoundFrontend, not CAT's own module.
		UE_API void SetAudioBufferTable(Audio::FAudioBufferTable* InTable);
		UE_API void NotifyConsumerFinished() const;

		using Super::ForwardChannelFrom;

		// False when there's no row to share, and the caller copies instead.
		bool ForwardChannelFrom(const FAudioBuffer& InSource, const int32 InChannelIndex)
		{
			Audio::FAudioBufferTable* ChannelTable = GetTable();
			if (ChannelTable != nullptr && InSource.IsTableBacked())
			{
				FAudioBuffer::ForwardTo(InSource, *ChannelTable, GetMutableChannelHandle(InChannelIndex));
				return true;
			}

			return false;
		}

		bool ForwardChannelTo(const int32 InChannelIndex, FAudioBuffer& InOutDestination) const
		{
			if (Audio::FAudioBufferTable* ChannelTable = GetTable())
			{
				FAudioBuffer::ForwardFrom(*ChannelTable, GetChannelHandle(InChannelIndex), InOutDestination);
				return true;
			}

			return false;
		}

		// A channel whose row another buffer also holds, so writing it would clone rather than write in place.
		[[nodiscard]] bool SharesAnyRow() const
		{
			if (const Audio::FAudioBufferTable* ChannelTable = GetTable())
			{
				for (int32 Channel = 0; Channel < NumChannels(); ++Channel)
				{
					if (ChannelTable->GetShareCount(GetChannelHandle(Channel)) > 1)
					{
						return true;
					}
				}
			}

			return false;
		}

		UE_EXPERIMENTAL(6.0, "Channel Agnostic Types are Experimental")
		UE_API static const Audio::FChannelTypeFamily* FindConcreteFormat(const FName InDerivedType);

		UE_API static FName GetCatDefaultCatFormat();

		// Throwing factory: routes through Audio::GetChannelRegistry().FindConcreteChannelChecked
		// and asserts on miss. Skips the frontend data type registry entirely.
		UE_API static TSharedRef<FChannelAgnosticType> CreateNew(const FOperatorSettings& InSettings, const FName InDerivedType=GetCatDefaultCatFormat());
public:
		// No FOperatorSettings here to read the table from.
		UE_API FChannelAgnosticType(const int32 InNumFramesPerBlock, const FName& InChannelTypeName, Audio::FAudioBufferTable* InTable = nullptr);
		UE_API FChannelAgnosticType(const FOperatorSettings& InSettings, const FName& InChannelTypeName);
	private:
		PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS
	};

	class FDiscreteChannelAgnosticType : public FChannelAgnosticType
	{
	public:
		UE_NONCOPYABLE(FDiscreteChannelAgnosticType)
		
		static FName GetRegisteredTypeName()
		{
			static const FName Name("Cat:Discrete");			
			return Name;
		}				
		using Super = FChannelAgnosticType;
			
		UE_API static FName GetDefaultCatFormat();

		// Safe before the channel registry exists, for CDO constructors and config initializers.
		UE_API static FName GetDefaultCatFormatName();

		// The default for nodes that output a bed, so one name changes them all.
		UE_API static FName GetDefaultStereoCatFormatName();
		
		// Factory function for the default case.
		UE_API static TSharedRef<FDiscreteChannelAgnosticType> CreateNew(const FOperatorSettings& InSettings, const FName InDerivedType=GetDefaultCatFormat());
		
	public:
		FDiscreteChannelAgnosticType(const FOperatorSettings& InSettings, const FName InDerivedType)
			: Super(InSettings, InDerivedType) {}
	};
	class FSoundfieldChannelAgnosticType : public FChannelAgnosticType
	{
	public:
		UE_NONCOPYABLE(FSoundfieldChannelAgnosticType)
		
		static FName GetRegisteredTypeName()
		{
			static const FName Name("Cat:Soundfield");			
			return Name;
		}		
		using Super = FChannelAgnosticType;
		
		UE_API static FName GetDefaultCatFormat();
		UE_API static FName GetDefaultCatFormatName();
		UE_API static TSharedRef<FSoundfieldChannelAgnosticType> CreateNew(const FOperatorSettings& InSettings, const FName InDerivedType=GetDefaultCatFormat());
		
	public:
		FSoundfieldChannelAgnosticType(const FOperatorSettings& InSettings, const FName InDerivedType)
			: Super(InSettings, InDerivedType) 
		{}
	};
	class FCompositeChannelAgnosticType : public FChannelAgnosticType
	{
	public:
		UE_NONCOPYABLE(FCompositeChannelAgnosticType)
		
		static FName GetRegisteredTypeName()
		{
			static const FName Name("Cat:Composite");			
			return Name;
		}
		using Super = FChannelAgnosticType;
		
		UE_API static FName GetDefaultCatFormat();
		UE_API static FName GetDefaultCatFormatName();
		UE_API static TSharedRef<FCompositeChannelAgnosticType> CreateNew(const FOperatorSettings& InSettings, const FName InDerivedType=GetDefaultCatFormat());
	public:
		FCompositeChannelAgnosticType(const FOperatorSettings& InSettings, const FName InDerivedType)
			: Super(InSettings, InDerivedType) 
		{}	
	};
	
}

namespace Metasound
{
	// Declare Metasound Data reference Types. 
	DECLARE_METASOUND_DATA_REFERENCE_TYPES(Metasound::FChannelAgnosticType,				UE_API, FChannelAgnosticTypeTypeInfo,				FChannelAgnosticTypeReadRef,			FChannelAgnosticTypeWriteRef);
	DECLARE_METASOUND_DATA_REFERENCE_TYPES(Metasound::FCompositeChannelAgnosticType,	UE_API, FCompositeChannelAgnosticTypeTypeInfo,	FCompositeChannelAgnosticTypeReadRef,	FCompositeChannelAgnosticTypeWriteRef);
	DECLARE_METASOUND_DATA_REFERENCE_TYPES(Metasound::FDiscreteChannelAgnosticType,		UE_API, FDiscreteChannelAgnosticTypeTypeInfo,		FDiscreteChannelAgnosticTypeReadRef,	FDiscreteChannelAgnosticTypeWriteRef);
	DECLARE_METASOUND_DATA_REFERENCE_TYPES(Metasound::FSoundfieldChannelAgnosticType,	UE_API, FSoundfieldChannelAgnosticTypeTypeInfo,	FSoundfieldChannelAgnosticTypeReadRef,	FSoundChannelAgnosticTypeWriteRef);

	// Declare Polymorphic DataTypes.
	// The family data types name their defaults by name, because the CAT schemas register them at runtime.
	DECLARE_METASOUND_ABSTRACT_POLY_TYPE(Metasound::FChannelAgnosticType,					void, Metasound::FDiscreteChannelAgnosticType);
	DECLARE_METASOUND_ABSTRACT_POLY_TYPE_BY_NAME(Metasound::FCompositeChannelAgnosticType,	Metasound::FChannelAgnosticType, TEXT("Cat:CompositePlaceholder"));
	DECLARE_METASOUND_ABSTRACT_POLY_TYPE_BY_NAME(Metasound::FDiscreteChannelAgnosticType,	Metasound::FChannelAgnosticType, TEXT("Cat:Mono1Dot0"));
	DECLARE_METASOUND_ABSTRACT_POLY_TYPE_BY_NAME(Metasound::FSoundfieldChannelAgnosticType,	Metasound::FChannelAgnosticType, TEXT("Cat:Ambisonics"));

	// Disable auto-generated array nodes. CAT types are polymorphic/abstract and
	// should not expose array variants in the MetaSound editor.
	template<> struct TEnableAutoArrayTypeRegistration<FChannelAgnosticType> { static constexpr bool Value = false; };
	template<> struct TEnableAutoArrayTypeRegistration<FCompositeChannelAgnosticType> { static constexpr bool Value = false; };
	template<> struct TEnableAutoArrayTypeRegistration<FDiscreteChannelAgnosticType> { static constexpr bool Value = false; };
	template<> struct TEnableAutoArrayTypeRegistration<FSoundfieldChannelAgnosticType> { static constexpr bool Value = false; };
}

#undef UE_API