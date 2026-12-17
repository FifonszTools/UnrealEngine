// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Iris/Serialization/SoftObjectNetSerializers.h"
#include "Iris/Core/NetObjectReference.h"
#include "Iris/ReplicationSystem/NameTokenStore.h"
#include "Iris/ReplicationSystem/ObjectReplicationBridge.h"
#include "Iris/ReplicationSystem/ReplicationSystem.h"
#include "Iris/Serialization/InternalNetSerializationContext.h"
#include "Iris/Serialization/InternalNetSerializer.h"
#include "Iris/Serialization/NetBitStreamReader.h"
#include "Iris/Serialization/NetBitStreamWriter.h"
#include "Iris/Serialization/NetExportContext.h"
#include "Iris/Serialization/NetReferenceCollector.h"
#include "Iris/Serialization/ObjectNetSerializer.h"
#include "Iris/Serialization/QuantizedObjectReference.h"
#include "Iris/Serialization/StringNetSerializerUtils.h"
#include "Templates/IsPODType.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/TopLevelAssetPath.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(SoftObjectNetSerializers)

namespace UE::Net::Private
{

// Zeroed memory represents a null FSoftObjectPath.
struct FSoftObjectPathNetSerializerQuantizedType
{
	// Invalid tokens mean there is no asset path.
	FNetToken PackageNameToken;
	FNetToken AssetNameToken;
	FStringNetSerializerBase::QuantizedType SubPath;
};

}

template<> struct TIsPODType<UE::Net::Private::FSoftObjectPathNetSerializerQuantizedType> { enum { Value = true }; };

static_assert(sizeof(UE::Net::Private::FSoftObjectPathNetSerializerQuantizedType) == 24U, "Unexpected padding in quantized soft object path");

namespace UE::Net::Private
{

/**
 * Shared implementation for the FSoftObjectPath based serializers.
 *
 * A FSoftObjectPath is a package FName plus an asset FName, and an optional subobject path. Instead of flattening the
 * asset path into a string for every replicated value the two FNames are registered in the NetTokenStore, so a repeated
 * path costs a token reference rather than the full text. Subobject paths keep the plain string encoding and are only
 * present on the wire when non-empty.
 */
struct FSoftObjectPathNetSerializerBase : public FStringNetSerializerBase
{
	// Traits
	static constexpr bool bHasDynamicState = true;

	// Types
	typedef FSoftObjectPathNetSerializerQuantizedType FQuantizedType;
	typedef FQuantizedType QuantizedType;

	static void Serialize(FNetSerializationContext&, const FNetSerializeArgs& Args);
	static void Deserialize(FNetSerializationContext&, const FNetDeserializeArgs& Args);

	static void CloneDynamicState(FNetSerializationContext&, const FNetCloneDynamicStateArgs&);
	static void FreeDynamicState(FNetSerializationContext&, const FNetFreeDynamicStateArgs&);

protected:
	typedef FStringNetSerializerBase StringBase;

	static void QuantizePath(FNetSerializationContext&, const FNetQuantizeArgs&, const FSoftObjectPath& Source);
	static void DequantizePath(FNetSerializationContext&, const FNetDequantizeArgs&, FSoftObjectPath& Target);

	static bool IsQuantizedEqual(FNetSerializationContext&, const FNetIsEqualArgs&);
	static bool ValidatePath(FNetSerializationContext&, const FNetValidateArgs&, const FSoftObjectPath& Source);

private:
	static bool AreNameTokensEqual(FNetSerializationContext&, FNetToken Token0, FNetToken Token1);
	static FName ResolveNameToken(FNetSerializationContext&, FNetToken);
};

}

namespace UE::Net
{

struct FFSoftObjectNetSerializerQuantizedData
{
	Private::FSoftObjectPathNetSerializerBase::QuantizedType Path;
	FQuantizedObjectReference ObjectReference;
	bool bIsObject;
	uint8 Padding[7];
};

}

template<> struct TIsPODType<UE::Net::FFSoftObjectNetSerializerQuantizedData> { enum { Value = true }; };

namespace UE::Net
{

struct FSoftObjectNetSerializer : public Private::FSoftObjectPathNetSerializerBase
{
	// Version
	static const uint32 Version = 0;

	// Traits
	static constexpr bool bIsForwardingSerializer = true;
	static constexpr bool bHasCustomNetReference = true;

	// Types
	typedef FSoftObjectPtr SourceType;
	typedef FFSoftObjectNetSerializerQuantizedData QuantizedType;
	typedef FSoftObjectNetSerializerConfig ConfigType;

	inline static const ConfigType DefaultConfig;

	// Implementation
	static void Quantize(FNetSerializationContext&, const FNetQuantizeArgs& Args);
	static void Dequantize(FNetSerializationContext&, const FNetDequantizeArgs& Args);

	static void Serialize(FNetSerializationContext&, const FNetSerializeArgs& Args);
	static void Deserialize(FNetSerializationContext&, const FNetDeserializeArgs& Args);

	static void SerializeDelta(FNetSerializationContext&, const FNetSerializeDeltaArgs& Args);
	static void DeserializeDelta(FNetSerializationContext&, const FNetDeserializeDeltaArgs& Args);

	static bool IsEqual(FNetSerializationContext&, const FNetIsEqualArgs& Args);
	static bool Validate(FNetSerializationContext&, const FNetValidateArgs& Args);

	static void CloneDynamicState(FNetSerializationContext&, const FNetCloneDynamicStateArgs&);
	static void FreeDynamicState(FNetSerializationContext&, const FNetFreeDynamicStateArgs&);
	static void CollectNetReferences(FNetSerializationContext&, const FNetCollectReferencesArgs&);

private:
	typedef Private::FSoftObjectPathNetSerializerBase Super;

	inline static const FNetSerializer* ObjectNetSerializer = &UE_NET_GET_SERIALIZER(FObjectNetSerializer);
	inline static const FNetSerializerConfig* ObjectNetSerializerConfig = UE_NET_GET_SERIALIZER_DEFAULT_CONFIG(FObjectNetSerializer);
};
UE_NET_IMPLEMENT_SERIALIZER_INTERNAL(FSoftObjectNetSerializer);

struct FSoftObjectPathNetSerializer : public Private::FSoftObjectPathNetSerializerBase
{
	// Version
	static const uint32 Version = 0;

	// Types
	typedef FSoftObjectPath SourceType;
	typedef FSoftObjectPathNetSerializerConfig ConfigType;

	inline static const ConfigType DefaultConfig;

	// Implementation
	static void Quantize(FNetSerializationContext&, const FNetQuantizeArgs& Args);
	static void Dequantize(FNetSerializationContext&, const FNetDequantizeArgs& Args);

	static bool IsEqual(FNetSerializationContext&, const FNetIsEqualArgs& Args);
	static bool Validate(FNetSerializationContext&, const FNetValidateArgs& Args);
};
UE_NET_IMPLEMENT_SERIALIZER_INTERNAL(FSoftObjectPathNetSerializer);

struct FSoftClassPathNetSerializer : public Private::FSoftObjectPathNetSerializerBase
{
	// Version
	static const uint32 Version = 0;

	// Types
	typedef FSoftClassPath SourceType;
	typedef FSoftClassPathNetSerializerConfig ConfigType;

	static const ConfigType DefaultConfig;

	// Implementation
	static void Quantize(FNetSerializationContext&, const FNetQuantizeArgs& Args);
	static void Dequantize(FNetSerializationContext&, const FNetDequantizeArgs& Args);

	static bool IsEqual(FNetSerializationContext&, const FNetIsEqualArgs& Args);
	static bool Validate(FNetSerializationContext&, const FNetValidateArgs& Args);
};
UE_NET_IMPLEMENT_SERIALIZER_INTERNAL(FSoftClassPathNetSerializer);
const FSoftClassPathNetSerializer::ConfigType FSoftClassPathNetSerializer::DefaultConfig;

}

namespace UE::Net::Private
{

// FSoftObjectPathNetSerializerBase
void FSoftObjectPathNetSerializerBase::Serialize(FNetSerializationContext& Context, const FNetSerializeArgs& Args)
{
	// NetTokens are connection specific and must not be baked into the default state.
	if (Context.IsInitializingDefaultState())
	{
		return;
	}

	const QuantizedType& Value = *reinterpret_cast<const QuantizedType*>(Args.Source);

	FNetBitStreamWriter* Writer = Context.GetBitStreamWriter();
	const bool bHasAssetPath = Value.PackageNameToken.IsValid() || Value.AssetNameToken.IsValid();
	if (Writer->WriteBool(bHasAssetPath))
	{
		FNetTokenStore* TokenStore = Context.GetNetTokenStore();
		TokenStore->WriteNetTokenWithKnownType<FNameTokenStore>(Context, Value.PackageNameToken);
		TokenStore->WriteNetTokenWithKnownType<FNameTokenStore>(Context, Value.AssetNameToken);

		FNetTokenStore::AppendExport(Context, Value.PackageNameToken);
		FNetTokenStore::AppendExport(Context, Value.AssetNameToken);
	}

	if (Writer->WriteBool(Value.SubPath.ElementCount > 0))
	{
		FNetSerializeArgs SubPathArgs = Args;
		SubPathArgs.NetSerializerConfig = 0;
		SubPathArgs.Source = reinterpret_cast<NetSerializerValuePointer>(&Value.SubPath);
		StringBase::Serialize(Context, SubPathArgs);
	}
}

void FSoftObjectPathNetSerializerBase::Deserialize(FNetSerializationContext& Context, const FNetDeserializeArgs& Args)
{
	if (Context.IsInitializingDefaultState())
	{
		return;
	}

	QuantizedType& Target = *reinterpret_cast<QuantizedType*>(Args.Target);

	FNetBitStreamReader* Reader = Context.GetBitStreamReader();

	FNetToken PackageNameToken;
	FNetToken AssetNameToken;
	if (Reader->ReadBool())
	{
		FNetTokenStore* TokenStore = Context.GetNetTokenStore();
		PackageNameToken = TokenStore->ReadNetTokenWithKnownType<FNameTokenStore>(Context);
		AssetNameToken = TokenStore->ReadNetTokenWithKnownType<FNameTokenStore>(Context);
	}

	const bool bHasSubPath = Reader->ReadBool();
	if (Reader->IsOverflown())
	{
		return;
	}

	Target.PackageNameToken = PackageNameToken;
	Target.AssetNameToken = AssetNameToken;

	if (bHasSubPath)
	{
		FNetDeserializeArgs SubPathArgs = Args;
		SubPathArgs.NetSerializerConfig = 0;
		SubPathArgs.Target = reinterpret_cast<NetSerializerValuePointer>(&Target.SubPath);
		StringBase::Deserialize(Context, SubPathArgs);
	}
	else
	{
		// An absent subpath must leave the canonical empty string behind.
		FNetFreeDynamicStateArgs FreeArgs = {};
		FreeArgs.Source = reinterpret_cast<NetSerializerValuePointer>(&Target.SubPath);
		StringBase::FreeDynamicState(Context, FreeArgs);
	}
}

void FSoftObjectPathNetSerializerBase::CloneDynamicState(FNetSerializationContext& Context, const FNetCloneDynamicStateArgs& Args)
{
	const QuantizedType& Source = *reinterpret_cast<const QuantizedType*>(Args.Source);
	QuantizedType& Target = *reinterpret_cast<QuantizedType*>(Args.Target);

	Target = Source;

	FNetCloneDynamicStateArgs CloneArgs = Args;
	CloneArgs.NetSerializerConfig = 0;
	CloneArgs.Source = NetSerializerValuePointer(&Source.SubPath);
	CloneArgs.Target = NetSerializerValuePointer(&Target.SubPath);
	StringBase::CloneDynamicState(Context, CloneArgs);
}

void FSoftObjectPathNetSerializerBase::FreeDynamicState(FNetSerializationContext& Context, const FNetFreeDynamicStateArgs& Args)
{
	QuantizedType& Value = *reinterpret_cast<QuantizedType*>(Args.Source);

	FNetFreeDynamicStateArgs FreeArgs = Args;
	FreeArgs.NetSerializerConfig = 0;
	FreeArgs.Source = NetSerializerValuePointer(&Value.SubPath);
	StringBase::FreeDynamicState(Context, FreeArgs);
}

void FSoftObjectPathNetSerializerBase::QuantizePath(FNetSerializationContext& Context, const FNetQuantizeArgs& Args, const FSoftObjectPath& Source)
{
	QuantizedType& Target = *reinterpret_cast<QuantizedType*>(Args.Target);

	const FTopLevelAssetPath AssetPath = Source.GetAssetPath();
	const FName PackageName = AssetPath.GetPackageName();
	const FName AssetName = AssetPath.GetAssetName();
	// Both names are none for a null path.
	const bool bHasAssetPath = !PackageName.IsNone() || !AssetName.IsNone();

	FNetToken PackageNameToken;
	FNetToken AssetNameToken;
	if (bHasAssetPath)
	{
		FNameTokenStore* NameTokenStore = Context.GetNetTokenStore()->GetDataStore<FNameTokenStore>();
		PackageNameToken = NameTokenStore->GetOrCreateToken(PackageName);
		AssetNameToken = NameTokenStore->GetOrCreateToken(AssetName);
		if (!PackageNameToken.IsValid() || !AssetNameToken.IsValid()) [[unlikely]]
		{
			PackageNameToken = FNetToken();
			AssetNameToken = FNetToken();
		}
	}

	// Quantized in place so any existing allocation is reused rather than leaked.
	FNetQuantizeArgs SubPathArgs = Args;
	SubPathArgs.NetSerializerConfig = 0;
	SubPathArgs.Source = 0;
	SubPathArgs.Target = reinterpret_cast<NetSerializerValuePointer>(&Target.SubPath);
	StringBase::Quantize(Context, SubPathArgs, FString(Source.GetSubPathUtf8String()));

	Target.PackageNameToken = PackageNameToken;
	Target.AssetNameToken = AssetNameToken;
}

void FSoftObjectPathNetSerializerBase::DequantizePath(FNetSerializationContext& Context, const FNetDequantizeArgs& Args, FSoftObjectPath& Target)
{
	const QuantizedType& Source = *reinterpret_cast<const QuantizedType*>(Args.Source);

	// An invalid token resolves to none.
	const FName PackageName = ResolveNameToken(Context, Source.PackageNameToken);
	const FName AssetName = ResolveNameToken(Context, Source.AssetNameToken);

	FString SubPathString;
	FNetDequantizeArgs SubPathArgs = Args;
	SubPathArgs.NetSerializerConfig = 0;
	SubPathArgs.Source = reinterpret_cast<NetSerializerValuePointer>(&Source.SubPath);
	SubPathArgs.Target = 0;
	StringBase::Dequantize(Context, SubPathArgs, SubPathString);

	// A null FTopLevelAssetPath and an empty subpath assign a null path.
	Target.SetPath(FTopLevelAssetPath(PackageName, AssetName), FUtf8String(MoveTemp(SubPathString)));
}

bool FSoftObjectPathNetSerializerBase::IsQuantizedEqual(FNetSerializationContext& Context, const FNetIsEqualArgs& Args)
{
	const QuantizedType& Value0 = *reinterpret_cast<const QuantizedType*>(Args.Source0);
	const QuantizedType& Value1 = *reinterpret_cast<const QuantizedType*>(Args.Source1);

	if (!AreNameTokensEqual(Context, Value0.PackageNameToken, Value1.PackageNameToken) ||
		!AreNameTokensEqual(Context, Value0.AssetNameToken, Value1.AssetNameToken))
	{
		return false;
	}

	FNetIsEqualArgs SubPathArgs = Args;
	SubPathArgs.NetSerializerConfig = 0;
	SubPathArgs.Source0 = reinterpret_cast<NetSerializerValuePointer>(&Value0.SubPath);
	SubPathArgs.Source1 = reinterpret_cast<NetSerializerValuePointer>(&Value1.SubPath);
	return StringBase::IsQuantizedEqual(Context, SubPathArgs);
}

bool FSoftObjectPathNetSerializerBase::ValidatePath(FNetSerializationContext& Context, const FNetValidateArgs& Args, const FSoftObjectPath& Source)
{
	// The asset path is replicated as FName tokens, so only the subobject path is constrained by the string encoding.
	FNetValidateArgs SubPathArgs = Args;
	SubPathArgs.NetSerializerConfig = 0;
	return StringBase::Validate(Context, SubPathArgs, FString(Source.GetSubPathUtf8String()));
}

bool FSoftObjectPathNetSerializerBase::AreNameTokensEqual(FNetSerializationContext& Context, FNetToken Token0, FNetToken Token1)
{
	if (Token0 == Token1)
	{
		return true;
	}

	// A locally assigned token and an authority assigned one can name the same FName, so they must be resolved to compare.
	if (Token0.IsAssignedByAuthority() != Token1.IsAssignedByAuthority())
	{
		return ResolveNameToken(Context, Token0) == ResolveNameToken(Context, Token1);
	}

	return false;
}

FName FSoftObjectPathNetSerializerBase::ResolveNameToken(FNetSerializationContext& Context, FNetToken NetToken)
{
	FInternalNetSerializationContext* InternalContext = Context.GetInternalContext();
	FNameTokenStore* NameTokenStore = Context.GetNetTokenStore()->GetDataStore<FNameTokenStore>();
	return NameTokenStore->ResolveToken(NetToken, InternalContext->ResolveContext.RemoteNetTokenStoreState);
}

}

namespace UE::Net
{

// FSoftObjectNetSerializer
void FSoftObjectNetSerializer::Quantize(FNetSerializationContext& Context, const FNetQuantizeArgs& Args)
{
	const SourceType& Source = *reinterpret_cast<const SourceType*>(Args.Source);
	QuantizedType& Target = *reinterpret_cast<QuantizedType*>(Args.Target);

	QuantizedType TempValue = {};

	const UObject* Object = Source.Get();
	// Use path whenever possible. Only resort to object serialization for non-stably named objects.
	const bool bIsObject = Object && !Object->IsFullNameStableForNetworking();
	if (bIsObject && !Target.bIsObject)
	{
		FNetFreeDynamicStateArgs FreeArgs;
		FreeArgs.Source = reinterpret_cast<NetSerializerValuePointer>(&Target.Path);
		Super::FreeDynamicState(Context, FreeArgs);
	}

	TempValue.bIsObject = bIsObject;
	if (bIsObject)
	{
		FNetQuantizeArgs QuantizeArgs = Args;
		QuantizeArgs.NetSerializerConfig = reinterpret_cast<NetSerializerConfigParam>(ObjectNetSerializerConfig);
		QuantizeArgs.Source = reinterpret_cast<NetSerializerValuePointer>(&Object);
		QuantizeArgs.Target = reinterpret_cast<NetSerializerValuePointer>(&TempValue.ObjectReference);
		ObjectNetSerializer->Quantize(Context, QuantizeArgs);
	}
	else
	{
		// Reuse memory.
		TempValue.Path = Target.Path;

		FNetQuantizeArgs QuantizeArgs = Args;
		QuantizeArgs.NetSerializerConfig = 0;
		QuantizeArgs.Source = 0;
		QuantizeArgs.Target = reinterpret_cast<NetSerializerValuePointer>(&TempValue.Path);

		bool bRemappedForPIE = false;

#if WITH_EDITOR
		// If the path we send has our PIE world prefix, Dequantize won't add the receiving world's prefix.
		UReplicationSystem* ReplicationSystem = Context.GetInternalContext() ? Context.GetInternalContext()->ReplicationSystem : nullptr;
		if (ReplicationSystem && ReplicationSystem->GetPIEInstanceID() != INDEX_NONE)
		{
			if (const UObjectReplicationBridge* ReplicationBridge = ReplicationSystem->GetReplicationBridgeAs<UObjectReplicationBridge>())
			{
				FString PathWithoutPIEPrefix = Source.GetUniqueID().ToString();

				constexpr bool bReading = false;
				if (ReplicationBridge->RemapPathForPIE(InvalidConnectionId, PathWithoutPIEPrefix, bReading))
				{
					Super::QuantizePath(Context, QuantizeArgs, FSoftObjectPath(PathWithoutPIEPrefix));
					bRemappedForPIE = true;
				}
			}
		}
#endif

		if (!bRemappedForPIE)
		{
			Super::QuantizePath(Context, QuantizeArgs, Source.GetUniqueID());
		}
	}

	Target = TempValue;
}

void FSoftObjectNetSerializer::Dequantize(FNetSerializationContext& Context, const FNetDequantizeArgs& Args)
{
	const QuantizedType& Source = *reinterpret_cast<const QuantizedType*>(Args.Source);
	SourceType& Target = *reinterpret_cast<SourceType*>(Args.Target);

	if (Source.bIsObject)
	{
		UObject* Object = nullptr;

		FNetDequantizeArgs DequantizeArgs = Args;
		DequantizeArgs.NetSerializerConfig = ObjectNetSerializerConfig;
		DequantizeArgs.Source = reinterpret_cast<NetSerializerValuePointer>(&Source.ObjectReference);
		DequantizeArgs.Target = reinterpret_cast<NetSerializerValuePointer>(&Object);
		ObjectNetSerializer->Dequantize(Context, DequantizeArgs);

		// This will release any previous weak object and create the unique ID as well.
		Target = Object;
	}
	else
	{
		FNetDequantizeArgs DequantizeArgs = Args;
		DequantizeArgs.NetSerializerConfig = 0;
		DequantizeArgs.Source = reinterpret_cast<NetSerializerValuePointer>(&Source.Path);
		DequantizeArgs.Target = 0;

		Target.ResetWeakPtr();
		Super::DequantizePath(Context, DequantizeArgs, Target.GetUniqueID());
	}

#if WITH_EDITOR
	if (const UReplicationSystem* ReplicationSystem = Context.GetInternalContext() ? Context.GetInternalContext()->ReplicationSystem : nullptr)
	{
		Target.GetUniqueID().FixupForPIE(ReplicationSystem->GetPIEInstanceID());
	}
	else
#endif
	{
		Target.GetUniqueID().FixupForPIE();
	}
}

void FSoftObjectNetSerializer::Serialize(FNetSerializationContext& Context, const FNetSerializeArgs& Args)
{
	const QuantizedType& Source = *reinterpret_cast<const QuantizedType*>(Args.Source);

	FNetBitStreamWriter* Writer = Context.GetBitStreamWriter();
	if (Writer->WriteBool(Source.bIsObject))
	{
		FNetSerializeArgs SerializeArgs = Args;
		SerializeArgs.NetSerializerConfig = ObjectNetSerializerConfig;
		SerializeArgs.Source = reinterpret_cast<NetSerializerValuePointer>(&Source.ObjectReference);
		ObjectNetSerializer->Serialize(Context, SerializeArgs);
	}
	else
	{
		FNetSerializeArgs SerializeArgs = Args;
		SerializeArgs.NetSerializerConfig = 0;
		SerializeArgs.Source = reinterpret_cast<NetSerializerValuePointer>(&Source.Path);
		Super::Serialize(Context, SerializeArgs);
	}
}

void FSoftObjectNetSerializer::Deserialize(FNetSerializationContext& Context, const FNetDeserializeArgs& Args)
{
	QuantizedType& Target = *reinterpret_cast<QuantizedType*>(Args.Target);

	FNetBitStreamReader* Reader = Context.GetBitStreamReader();
	QuantizedType TempValue = {};
	TempValue.bIsObject = Reader->ReadBool();
	if (TempValue.bIsObject)
	{
		FNetDeserializeArgs DeserializeArgs = Args;
		DeserializeArgs.NetSerializerConfig = ObjectNetSerializerConfig;
		DeserializeArgs.Target = reinterpret_cast<NetSerializerValuePointer>(&TempValue.ObjectReference);
		ObjectNetSerializer->Deserialize(Context, DeserializeArgs);

		// Free previous path allocation
		if (!Target.bIsObject)
		{
			FNetFreeDynamicStateArgs FreeArgs = {};
			FreeArgs.Source = reinterpret_cast<NetSerializerValuePointer>(&Target.Path);
			Super::FreeDynamicState(Context, FreeArgs);
		}
	}
	else
	{
		// Reuse memory.
		TempValue.Path = Target.Path;

		FNetDeserializeArgs DeserializeArgs = Args;
		DeserializeArgs.NetSerializerConfig = 0;
		DeserializeArgs.Target = reinterpret_cast<NetSerializerValuePointer>(&TempValue.Path);
		Super::Deserialize(Context, DeserializeArgs);
	}

	Target = TempValue;
}

void FSoftObjectNetSerializer::SerializeDelta(FNetSerializationContext& Context, const FNetSerializeDeltaArgs& Args)
{
	NetSerializeDeltaDefault<FSoftObjectNetSerializer::Serialize, FSoftObjectNetSerializer::IsEqual>(Context, Args);
}

void FSoftObjectNetSerializer::DeserializeDelta(FNetSerializationContext& Context, const FNetDeserializeDeltaArgs& Args)
{
	NetDeserializeDeltaDefault<sizeof(QuantizedType), FSoftObjectNetSerializer::Deserialize, FSoftObjectNetSerializer::FreeDynamicState, FSoftObjectNetSerializer::CloneDynamicState>(Context, Args);
}

bool FSoftObjectNetSerializer::IsEqual(FNetSerializationContext& Context, const FNetIsEqualArgs& Args)
{
	if (Args.bStateIsQuantized)
	{
		const QuantizedType& Source0 = *reinterpret_cast<const QuantizedType*>(Args.Source0);
		const QuantizedType& Source1 = *reinterpret_cast<const QuantizedType*>(Args.Source1);

		if (Source0.bIsObject != Source1.bIsObject)
		{
			return false;
		}

		if (Source0.bIsObject)
		{
			FNetIsEqualArgs EqualArgs = Args;
			EqualArgs.NetSerializerConfig = ObjectNetSerializerConfig;
			EqualArgs.Source0 = reinterpret_cast<NetSerializerValuePointer>(&Source0.ObjectReference);
			EqualArgs.Source1 = reinterpret_cast<NetSerializerValuePointer>(&Source1.ObjectReference);
			return ObjectNetSerializer->IsEqual(Context, EqualArgs);
		}
		else
		{
			FNetIsEqualArgs EqualArgs = Args;
			EqualArgs.NetSerializerConfig = 0;
			EqualArgs.Source0 = reinterpret_cast<NetSerializerValuePointer>(&Source0.Path);
			EqualArgs.Source1 = reinterpret_cast<NetSerializerValuePointer>(&Source1.Path);
			return Super::IsQuantizedEqual(Context, EqualArgs);
		}
	}
	else
	{
		const SourceType& Source0 = *reinterpret_cast<const SourceType*>(Args.Source0);
		const SourceType& Source1 = *reinterpret_cast<const SourceType*>(Args.Source1);
		const FString& SoftObjectPathString0 = Source0.GetUniqueID().ToString();
		const FString& SoftObjectPathString1 = Source1.GetUniqueID().ToString();
		// Case sensitive, unlike the quantized comparison, which folds the asset path's case via FName.
		return SoftObjectPathString0.Equals(SoftObjectPathString1, ESearchCase::CaseSensitive);
	}
}

bool FSoftObjectNetSerializer::Validate(FNetSerializationContext& Context, const FNetValidateArgs& Args)
{
	const SourceType& Source = *reinterpret_cast<const SourceType*>(Args.Source);
	return Super::ValidatePath(Context, Args, Source.GetUniqueID());
}

void FSoftObjectNetSerializer::CloneDynamicState(FNetSerializationContext& Context, const FNetCloneDynamicStateArgs& Args)
{
	const QuantizedType& Source = *reinterpret_cast<const QuantizedType*>(Args.Source);
	QuantizedType& Target = *reinterpret_cast<QuantizedType*>(Args.Target);

	Target = Source;
	if (!Source.bIsObject)
	{
		FNetCloneDynamicStateArgs CloneArgs = Args;
		CloneArgs.NetSerializerConfig = 0;
		CloneArgs.Source = NetSerializerValuePointer(&Source.Path);
		CloneArgs.Target = NetSerializerValuePointer(&Target.Path);
		Super::CloneDynamicState(Context, CloneArgs);
	}
}

void FSoftObjectNetSerializer::FreeDynamicState(FNetSerializationContext& Context, const FNetFreeDynamicStateArgs& Args)
{
	QuantizedType& Source = *reinterpret_cast<QuantizedType*>(Args.Source);

	if (!Source.bIsObject)
	{
		FNetFreeDynamicStateArgs FreeArgs = Args;
		FreeArgs.NetSerializerConfig = 0;
		FreeArgs.Source = NetSerializerValuePointer(&Source.Path);
		Super::FreeDynamicState(Context, FreeArgs);
	}
}

void FSoftObjectNetSerializer::CollectNetReferences(FNetSerializationContext&, const FNetCollectReferencesArgs& Args)
{
	const QuantizedType& Source = *reinterpret_cast<const QuantizedType*>(Args.Source);

	if (Source.bIsObject)
	{
		const QuantizedType& Value = *reinterpret_cast<const QuantizedType*>(Args.Source);
		FNetReferenceCollector& Collector = *reinterpret_cast<FNetReferenceCollector*>(Args.Collector);

		const FNetReferenceInfo ReferenceInfo(FNetReferenceInfo::EResolveType::ResolveOnClient);
		Collector.Add(ReferenceInfo, Value.ObjectReference, Args.ChangeMaskInfo);
	}
}

// FSoftObjectPathNetSerializer
void FSoftObjectPathNetSerializer::Quantize(FNetSerializationContext& Context, const FNetQuantizeArgs& Args)
{
	const SourceType& Source = *reinterpret_cast<const SourceType*>(Args.Source);
	return QuantizePath(Context, Args, Source);
}

void FSoftObjectPathNetSerializer::Dequantize(FNetSerializationContext& Context, const FNetDequantizeArgs& Args)
{
	SourceType& Target = *reinterpret_cast<SourceType*>(Args.Target);
	DequantizePath(Context, Args, Target);
}

bool FSoftObjectPathNetSerializer::IsEqual(FNetSerializationContext& Context, const FNetIsEqualArgs& Args)
{
	if (Args.bStateIsQuantized)
	{
		return IsQuantizedEqual(Context, Args);
	}
	else
	{
		const SourceType& Source0 = *reinterpret_cast<const SourceType*>(Args.Source0);
		const SourceType& Source1 = *reinterpret_cast<const SourceType*>(Args.Source1);
		const FString& SoftObjectPathString0 = Source0.ToString();
		const FString& SoftObjectPathString1 = Source1.ToString();
		return SoftObjectPathString0.Equals(SoftObjectPathString1, ESearchCase::CaseSensitive);
	}
}

bool FSoftObjectPathNetSerializer::Validate(FNetSerializationContext& Context, const FNetValidateArgs& Args)
{
	const SourceType& Source = *reinterpret_cast<const SourceType*>(Args.Source);
	return ValidatePath(Context, Args, Source);
}

// FSoftClassPathNetSerializer
void FSoftClassPathNetSerializer::Quantize(FNetSerializationContext& Context, const FNetQuantizeArgs& Args)
{
	const SourceType& Source = *reinterpret_cast<const SourceType*>(Args.Source);
	return QuantizePath(Context, Args, Source);
}

void FSoftClassPathNetSerializer::Dequantize(FNetSerializationContext& Context, const FNetDequantizeArgs& Args)
{
	SourceType& Target = *reinterpret_cast<SourceType*>(Args.Target);
	DequantizePath(Context, Args, Target);
}

bool FSoftClassPathNetSerializer::IsEqual(FNetSerializationContext& Context, const FNetIsEqualArgs& Args)
{
	if (Args.bStateIsQuantized)
	{
		return IsQuantizedEqual(Context, Args);
	}
	else
	{
		const SourceType& Source0 = *reinterpret_cast<const SourceType*>(Args.Source0);
		const SourceType& Source1 = *reinterpret_cast<const SourceType*>(Args.Source1);
		const FString& SoftClassPathString0 = Source0.ToString();
		const FString& SoftClassPathString1 = Source1.ToString();
		return SoftClassPathString0.Equals(SoftClassPathString1, ESearchCase::CaseSensitive);
	}
}

bool FSoftClassPathNetSerializer::Validate(FNetSerializationContext& Context, const FNetValidateArgs& Args)
{
	const SourceType& Source = *reinterpret_cast<const SourceType*>(Args.Source);
	return ValidatePath(Context, Args, Source);
}

}
