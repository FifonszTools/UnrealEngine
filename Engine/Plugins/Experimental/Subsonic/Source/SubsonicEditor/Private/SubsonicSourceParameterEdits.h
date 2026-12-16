// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Internationalization/Text.h"
#include "StructUtils/PropertyBag.h"
#include "UObject/NameTypes.h"

class UObject;
class USoundWave;

namespace UE::Subsonic
{
	struct FAvailableSourceParameter;
	struct FGeneratorSourceParameterStore;
}

// Source parameter store edits shared by the parameter store and sound context customizations and the scripting subsystem.
// Call each edit inside a transaction that modifies the owning collection.
namespace UE::Subsonic::Editor::SourceParameterEdits
{
	// The sound a store's candidates resolve against: a sound context's store (FGeneratorSourceContext, or a play context of
	// a sound kind, a MetaSound or a sound container) lists the sound's inputs and the built-ins, a bare store the built-ins
	// alone.
	struct FStoreSound
	{
		bool bIsContextStore = false;
		USoundWave* Sound = nullptr;
	};

	// The names the HiddenSourceParameters metadata of the store's owning property withholds.
	TSet<FName> ParseHiddenParameterNames(const FString& HiddenMetadata);

	// Available without the candidates Hidden names, and without the groups that leaves empty.
	TMap<FName, TArray<FAvailableSourceParameter>> FilterHidden(TMap<FName, TArray<FAvailableSourceParameter>> Available, const TSet<FName>& Hidden);

	// The parameters the store can still set, by group: those not set yet, less the Hidden ones.
	TMap<FName, TArray<FAvailableSourceParameter>> GetCandidates(const FGeneratorSourceParameterStore& Store, const FStoreSound& Sound, const TSet<FName>& Hidden);

	// Sets ParamName, a candidate of the store, at its default value: a context store's resolved from its sound where it can
	// be. Returns whether it was added.
	bool SetParameter(FGeneratorSourceParameterStore& Store, const FStoreSound& Sound, FName ParamName);

	// The scalar types a custom parameter takes; object types come from FGeneratorSourceParameterStore::GetObjectParameterTypes.
	TConstArrayView<EPropertyBagPropertyType> GetCustomScalarTypes();

	// Why Text can't name a custom parameter of the store, or empty text: a reserved, hidden, built-in or set name.
	FText GetCustomParameterNameError(const FGeneratorSourceParameterStore& Store, const FString& Text, const TSet<FName>& Hidden);

	// Adds a custom parameter. Returns whether it was added.
	bool AddCustomParameter(FGeneratorSourceParameterStore& Store, FName ParamName, EPropertyBagPropertyType Type, EPropertyBagContainerType Container, const UObject* ValueTypeObject, FName ObjectDataType);

	// Removes a parameter the store sets. Returns whether it was removed.
	bool RemoveParameter(FGeneratorSourceParameterStore& Store, FName SanitizedBagName);
} // namespace UE::Subsonic::Editor::SourceParameterEdits
