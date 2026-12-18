// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Internationalization/Text.h"
#include "Math/MathFwd.h"
#include "UObject/NameTypes.h"

namespace UE::Audio::WidgetToolkit
{
	// The delivery shape of a provider, naming which provider interface a handle can be cast to.
	enum class EAudioDataProviderKind : uint8
	{
		Value,
		Range
	};

	/**
	 * Product-agnostic handle for a data provider that taps an audio source and fans transformed data out to receivers.
	 * Carries only the lifetime controls and identity accessors common to every data product.
	 * May be used to pass provider handle around without knowing the concrete type of the provider/receiver.
	 * GetDataTypeId may be used to identify what type of data is handled by this provider.
	 * GetProviderKind identifies which provider interface delivers that data (the same data type may be carried by either kind).
	 */
	class IAudioDataProviderHandle
	{
	public:
		virtual ~IAudioDataProviderHandle() = default;

		// Open identity of the data type this provider fans out.
		virtual FName GetDataTypeId() const = 0;

		// The provider interface behind this handle: GetDataTypeId names the product, this names the delivery shape.
		virtual EAudioDataProviderKind GetProviderKind() const = 0;

		// Names the audio this provider taps, for display (a submix or bus name); empty when the host gives none. Game thread only.
		virtual FText GetSourceDisplayName() const
		{
			return FText::GetEmpty();
		}

		// Begins polling the source - implementers are responsible for making this safe to call multiple times.
		virtual void Start() = 0;

		// Stops polling - implementers are responsible for making this safe to call multiple times.
		virtual void Stop() = 0;
	};

	/**
	 * Names the open identity of a data type carried by a provider.
	 * Every data type must specialize this. Add a specialization next to each data type
	 * to introduce a new data product without touching this plugin (see the float example below).
	 */
	template <typename T>
	struct TAudioDataTypeId
	{
		static_assert(!sizeof(T), "TAudioDataTypeId must be specialized for this data type; see the float example below.");
	};

	// Identity for a generic single float value.
	template <>
	struct TAudioDataTypeId<float>
	{
		static FName Get()
		{
			static const FName Id(TEXT("AudioWidgetToolkit.Float"));

			return Id;
		}
	};

	// Identity for a generic single double value.
	template <>
	struct TAudioDataTypeId<double>
	{
		static FName Get()
		{
			static const FName Id(TEXT("AudioWidgetToolkit.Double"));

			return Id;
		}
	};

	// Identity for a generic single bool value.
	template <>
	struct TAudioDataTypeId<bool>
	{
		static FName Get()
		{
			static const FName Id(TEXT("AudioWidgetToolkit.Bool"));

			return Id;
		}
	};

	// Identity for a generic single int32 value.
	template <>
	struct TAudioDataTypeId<int32>
	{
		static FName Get()
		{
			static const FName Id(TEXT("AudioWidgetToolkit.Int32"));

			return Id;
		}
	};

	// Identity for a generic single FVector2D value.
	template <>
	struct TAudioDataTypeId<FVector2D>
	{
		static FName Get()
		{
			static const FName Id(TEXT("AudioWidgetToolkit.Vector2D"));

			return Id;
		}
	};
}
