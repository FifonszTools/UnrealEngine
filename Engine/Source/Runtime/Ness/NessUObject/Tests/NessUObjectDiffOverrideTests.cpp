// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_TESTS

#include "CoreTypes.h"

#if WITH_EDITORONLY_DATA

#include "NessUObjectDiffInternal.h"
#include "Containers/Map.h"
#include "Serialization/ArchiveSerializedPropertyChain.h"
#include "Templates/Function.h"
#include "Tests/TestHarnessAdapter.h"
#include "UObject/Class.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"
#include "UObject/OverridableManager.h"
#include "UObject/OverriddenPropertySet.h"
#include "UObject/Package.h"
#include "UObject/PropertyOptional.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"

namespace Ness::UE
{

// A class with one member of each kind that the override diff treats differently
struct FDiffOverrideTestClass
{
	UClass* Class = nullptr;
	FProperty* Int = nullptr;
	FProperty* Deprecated = nullptr;
	FProperty* Inner = nullptr;
	FProperty* InnerX = nullptr;
	FProperty* InnerY = nullptr;
	FProperty* Optional = nullptr;
	FProperty* OptionalValue = nullptr;

	FDiffOverrideTestClass()
	{
		UScriptStruct* InnerStruct = NewStruct(TEXT("NessDiffOverrideInner"));
		InnerX = AddProperty<FIntProperty>(InnerStruct, TEXT("X"));
		InnerY = AddProperty<FIntProperty>(InnerStruct, TEXT("Y"));
		InnerStruct->StaticLink(/*bRelinkExistingProperties*/ true);

		// Never saved, so it has no override node after a load
		UScriptStruct* NeverSavedStruct = NewStruct(TEXT("NessDiffOverrideNeverSaved"));
		AddProperty<FIntProperty>(NeverSavedStruct, TEXT("Never"), CPF_ExperimentalNeverOverriden);
		NeverSavedStruct->StaticLink(/*bRelinkExistingProperties*/ true);

		Class = NewObject<UClass>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UClass::StaticClass(), TEXT("NessDiffOverrideTestClass")), RF_Transient);
		Class->SetSuperStruct(UObject::StaticClass());
		Int = AddProperty<FIntProperty>(Class, TEXT("Int"));
		AddProperty<FIntProperty>(Class, TEXT("Never"), CPF_ExperimentalNeverOverriden);
		AddProperty<FIntProperty>(Class, TEXT("Always"), CPF_ExperimentalAlwaysOverriden);
		Deprecated = AddProperty<FIntProperty>(Class, TEXT("Deprecated"), CPF_Deprecated);
		Inner = AddStructProperty(Class, TEXT("Inner"), InnerStruct);
		AddStructProperty(Class, TEXT("NeverSaved"), NeverSavedStruct);

		// Like UHT, name the value property after the optional
		FOptionalProperty* OptionalProperty = AddProperty<FOptionalProperty>(Class, TEXT("Optional"));
		OptionalValue = AddStructProperty(OptionalProperty, TEXT("Optional"), InnerStruct);
		Optional = OptionalProperty;
		Class->Bind();
		Class->StaticLink(/*bRelinkExistingProperties*/ true);
		Class->AssembleReferenceTokenStream();
	}

	static UScriptStruct* NewStruct(const TCHAR* BaseName)
	{
		return NewObject<UScriptStruct>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UScriptStruct::StaticClass(), BaseName), RF_Transient);
	}

	template<typename PropertyType>
	static PropertyType* AddProperty(UStruct* Owner, const TCHAR* Name, EPropertyFlags Flags = CPF_None)
	{
		PropertyType* Property = new PropertyType(Owner, Name);
		Property->SetPropertyFlags(Flags);
		Owner->AddCppProperty(Property);
		return Property;
	}

	template<typename OwnerType>
	static FStructProperty* AddStructProperty(OwnerType* Owner, const TCHAR* Name, UScriptStruct* Struct)
	{
		FStructProperty* Property = new FStructProperty(Owner, Name);
		Property->Struct = Struct;
		Owner->AddCppProperty(Property);
		return Property;
	}
};

// One side of a roundtrip: an asset in its own package, with overridable serialization enabled
struct FDiffOverrideTestAsset
{
	UPackage* Package = nullptr;
	UObject* Asset = nullptr;
	FOverriddenPropertySet* Overrides = nullptr;

	explicit FDiffOverrideTestAsset(UClass* Class)
	{
		Package = NewObject<UPackage>(nullptr, MakeUniqueObjectName(nullptr, UPackage::StaticClass(), TEXT("/Engine/Test/NessDiffOverride")), RF_Transient);
		Package->AddToRoot();
		Asset = NewObject<UObject>(Package, Class, TEXT("Asset"), RF_Standalone);
		FOverridableManager::Get().Enable(Asset);
		Overrides = FOverridableManager::Get().GetOverriddenProperties(Asset);
	}

	~FDiffOverrideTestAsset()
	{
		FOverridableManager::Get().Disable(Asset);
		Asset->ClearFlags(RF_Standalone);
		Package->RemoveFromRoot();
	}

	void Replace(FProperty* Property, FProperty* Owner = nullptr, FProperty* OuterOwner = nullptr)
	{
		FArchiveSerializedPropertyChain Chain;
		for (FProperty* ChainProperty : { OuterOwner, Owner })
		{
			if (ChainProperty)
			{
				Chain.PushProperty(ChainProperty, /*bIsEditorOnlyProperty*/ false);
			}
		}
		Overrides->RestoreOverriddenPropertyOperation(EOverriddenPropertyOperation::Replace, &Chain, Property);
	}

	void ReplaceRoot()
	{
		Overrides->GetRootOverriddenPropertyNode().SetOperation(EOverriddenPropertyOperation::Replace);
	}
};

// A is the original object and B is its Ness reload
static bool HasOverrideDiff(const FDiffOverrideTestClass& Types, TFunctionRef<void(FDiffOverrideTestAsset&)> SetupA, TFunctionRef<void(FDiffOverrideTestAsset&)> SetupB)
{
	FDiffOverrideTestAsset A(Types.Class);
	FDiffOverrideTestAsset B(Types.Class);
	// REQUIRE returns no value when the test is compiled as an automation test
	const bool bHasOverrides = A.Overrides && B.Overrides;
	CHECK(bHasOverrides);
	if (!bHasOverrides)
	{
		return false;
	}

	SetupA(A);
	SetupB(B);

	FDiffObjectFilter Filter;
	FDiffObjectContext Ctx = CreateDefaultDiffObjectContext(A.Package, B.Package, Filter, {});
	CHECK(!DiffObjects(Ctx));
	return !Ctx.OverrideDiffs.IsEmpty();
}

TEST_CASE_NAMED(FNessUObjectDiffOverrideTest, "System::Core::Serialization::Ness::UObject::DiffOverrides", "[Core][Ness]")
{
	using FAsset = FDiffOverrideTestAsset;
	FDiffOverrideTestClass Types;

	auto ReplaceInt = [&Types](FAsset& Asset) { Asset.Replace(Types.Int); };
	auto ReplaceIntAndInner = [&Types](FAsset& Asset) { Asset.Replace(Types.Int); Asset.Replace(Types.Inner); };
	auto ReplaceInnerX = [&Types](FAsset& Asset) { Asset.Replace(Types.InnerX, Types.Inner); };
	auto ReplaceInnerMembers = [&Types](FAsset& Asset)
	{
		Asset.Replace(Types.InnerX, Types.Inner);
		Asset.Replace(Types.InnerY, Types.Inner);
	};
	auto ReplaceOptional = [&Types](FAsset& Asset) { Asset.Replace(Types.Optional); };
	auto ReplaceValueX = [&Types](FAsset& Asset) { Asset.Replace(Types.InnerX, Types.OptionalValue, Types.Optional); };
	auto ReplaceValueMembers = [&Types](FAsset& Asset)
	{
		Asset.Replace(Types.InnerX, Types.OptionalValue, Types.Optional);
		Asset.Replace(Types.InnerY, Types.OptionalValue, Types.Optional);
	};
	auto ReplaceAllMembers = [&Types, &ReplaceInnerMembers](FAsset& Asset)
	{
		Asset.Replace(Types.Int);
		ReplaceInnerMembers(Asset);
		Asset.Replace(Types.Optional);
	};

	SECTION("Identical overrides")
	{
		CHECK(!HasOverrideDiff(Types, ReplaceInt, ReplaceInt));
		CHECK(HasOverrideDiff(Types, ReplaceIntAndInner, ReplaceInt));
		CHECK(HasOverrideDiff(Types, ReplaceInt, ReplaceIntAndInner));
	}

	// Ness restores a replaced object as modified with every saved member overridden. Never overridden,
	// always overridden and deprecated members have no operation after a load.
	SECTION("Replaced root")
	{
		auto ReplaceRoot = [](FAsset& Asset) { Asset.ReplaceRoot(); };

		CHECK(!HasOverrideDiff(Types, ReplaceRoot, ReplaceAllMembers));
		// Each lacks a single operation
		CHECK(HasOverrideDiff(Types, ReplaceRoot, [&](FAsset& Asset) { ReplaceInnerMembers(Asset); ReplaceOptional(Asset); }));
		CHECK(HasOverrideDiff(Types, ReplaceRoot, [&](FAsset& Asset) { Asset.Replace(Types.Int); Asset.Replace(Types.InnerX, Types.Inner); ReplaceOptional(Asset); }));
		CHECK(HasOverrideDiff(Types, ReplaceRoot, [&](FAsset& Asset) { Asset.Replace(Types.Int); ReplaceOptional(Asset); }));

		// A set optional is restored as modified down to the members of its value
		auto ReplaceAllButOptional = [&Types, &ReplaceInnerMembers](FAsset& Asset) { Asset.Replace(Types.Int); ReplaceInnerMembers(Asset); };
		CHECK(HasOverrideDiff(Types, ReplaceRoot, ReplaceAllButOptional));
		CHECK(!HasOverrideDiff(Types, ReplaceRoot, [&](FAsset& Asset) { ReplaceAllButOptional(Asset); ReplaceValueMembers(Asset); }));
		CHECK(HasOverrideDiff(Types, ReplaceRoot, [&](FAsset& Asset) { ReplaceAllButOptional(Asset); ReplaceValueX(Asset); }));
	}

	// The same for a struct that restores its overrides per member
	SECTION("Replaced struct")
	{
		auto ReplaceInner = [&Types](FAsset& Asset) { Asset.Replace(Types.Inner); };

		CHECK(!HasOverrideDiff(Types, ReplaceInner, ReplaceInnerMembers));
		CHECK(HasOverrideDiff(Types, ReplaceInner, ReplaceInnerX));
	}

	// The same for an optional that holds such a struct. The value is its own node under the optional.
	SECTION("Replaced optional")
	{
		auto ReplaceValue = [&Types](FAsset& Asset) { Asset.Replace(Types.OptionalValue, Types.Optional); };

		CHECK(!HasOverrideDiff(Types, ReplaceOptional, ReplaceOptional));
		CHECK(!HasOverrideDiff(Types, ReplaceOptional, ReplaceValueMembers));
		CHECK(HasOverrideDiff(Types, ReplaceOptional, ReplaceValueX));
		CHECK(!HasOverrideDiff(Types, ReplaceValue, ReplaceValueMembers));
		CHECK(HasOverrideDiff(Types, ReplaceValue, ReplaceValueX));
		CHECK(!HasOverrideDiff(Types, ReplaceValueX, ReplaceValueX));
	}

	// Ness saves no operation for a property it doesn't bind
	SECTION("Unbound member")
	{
		auto ReplaceIntAndDeprecated = [&Types](FAsset& Asset) { Asset.Replace(Types.Int); Asset.Replace(Types.Deprecated); };

		CHECK(!HasOverrideDiff(Types, ReplaceIntAndDeprecated, ReplaceInt));
		CHECK(HasOverrideDiff(Types, ReplaceInt, ReplaceIntAndDeprecated));
	}
}

} // namespace Ness::UE

#endif // WITH_EDITORONLY_DATA

#endif // WITH_TESTS
