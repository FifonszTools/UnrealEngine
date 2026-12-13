// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// A material parameter collection without Engine: its parameters, the vector storage layout materials compile against,
// what it asks of the parameter collection host, a base collection, and a save and load.

#if WITH_LOW_LEVEL_TESTS

#include "HAL/IConsoleManager.h"
#include "Materials/IParameterCollectionHost.h"
#include "Materials/MaterialParameterCollection.h"
#include "Misc/App.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "ShaderParameterMetadata.h"
#include "TestHarness.h"
#include "UObject/GCObject.h"
#include "UObject/GarbageCollection.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

namespace UE::RenderAssets::Tests::MaterialParameterCollection
{

/** Records what a collection asks of its host, and hands out a placeholder default resource it never dereferences. */
struct FRecordingHost final : UE::Materials::IParameterCollectionHost
{
	struct FUpdate
	{
		FGuid StateId;
		TArray<FVector4f> Data;
		FName OwnerName;
		bool bCreating = false;
	};

	FRecordingHost()
		: Previous(UE::Materials::GetParameterCollectionHost())
	{
		UE::Materials::SetParameterCollectionHost(this);
	}

	~FRecordingHost()
	{
		UE::Materials::SetParameterCollectionHost(&Previous);
	}

	FMaterialParameterCollectionInstanceResource* Resource() { return reinterpret_cast<FMaterialParameterCollectionInstanceResource*>(&Placeholder); }

	virtual FMaterialParameterCollectionInstanceResource* CreateDefaultResource() override
	{
		++NumCreated;
		return Resource();
	}

	virtual void UpdateDefaultResource(FMaterialParameterCollectionInstanceResource& InResource, const FGuid& StateId, const TArray<FVector4f>& Data, FName OwnerName, bool bCreating) override
	{
		CHECK(&InResource == Resource());
		Updates.Add({ StateId, Data, OwnerName, bCreating });
	}

	virtual void DestroyDefaultResource(FMaterialParameterCollectionInstanceResource& InResource) override
	{
		CHECK(&InResource == Resource());
		++NumDestroyed;
	}

	virtual void AddCollectionToWorlds(UMaterialParameterCollection& Collection) override
	{
		AddedToWorlds.Add(&Collection);
	}

#if WITH_EDITOR
	virtual void UpdateUsersOfEditedCollection(UMaterialParameterCollection&, bool, TFunctionRef<void()> UpdateDefaultResources) override
	{
		UpdateDefaultResources();
	}
#endif

	UE::Materials::IParameterCollectionHost& Previous;
	uint8 Placeholder = 0;
	int32 NumCreated = 0;
	int32 NumDestroyed = 0;
	TArray<FUpdate> Updates;
	TArray<UMaterialParameterCollection*> AddedToWorlds;
};

/** Destroys unreferenced objects now. Creates the object referencer first, since an object can't be created during a collection. */
void CollectGarbageNow()
{
	FGCObject::StaticInit();
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
}

UMaterialParameterCollection* NewCollection()
{
	return NewObject<UMaterialParameterCollection>(GetTransientPackage(), NAME_None, RF_Transient);
}

void AddScalar(UMaterialParameterCollection& Collection, const TCHAR* Name, float DefaultValue)
{
	FCollectionScalarParameter& Parameter = Collection.ScalarParameters.AddDefaulted_GetRef();
	Parameter.ParameterName = FName(Name);
	Parameter.DefaultValue = DefaultValue;
}

void AddVector(UMaterialParameterCollection& Collection, const TCHAR* Name, const FLinearColor& DefaultValue)
{
	FCollectionVectorParameter& Parameter = Collection.VectorParameters.AddDefaulted_GetRef();
	Parameter.ParameterName = FName(Name);
	Parameter.DefaultValue = DefaultValue;
}

void CheckVector(const FVector4f& Actual, const FLinearColor& Expected)
{
	CHECK(Actual.X == Expected.R);
	CHECK(Actual.Y == Expected.G);
	CHECK(Actual.Z == Expected.B);
	CHECK(Actual.W == Expected.A);
}

/** Sets the private base of a collection through its reflected property, as loading a saved collection does. */
void SetBase(UMaterialParameterCollection& Collection, UMaterialParameterCollection* Base)
{
	FObjectProperty* Property = FindFProperty<FObjectProperty>(UMaterialParameterCollection::StaticClass(), TEXT("Base"));
	REQUIRE(Property);
	Property->SetObjectPropertyValue_InContainer(&Collection, Base);
}

/** Saves Source with tagged properties and loads the result into Target, as an uncooked package would. */
void SaveAndLoad(UObject& Source, UObject& Target)
{
	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes);
	FObjectAndNameAsStringProxyArchive SaveArchive(Writer, /*bInLoadIfFindFails*/ false);
	Source.Serialize(SaveArchive);

	FMemoryReader Reader(Bytes);
	FObjectAndNameAsStringProxyArchive LoadArchive(Reader, /*bInLoadIfFindFails*/ false);
	LoadArchive.SetCustomVersions(SaveArchive.GetCustomVersions());
	Target.Serialize(LoadArchive);
}

TEST_CASE("RenderAssets::MaterialParameterCollection::Parameters and their storage", "[RenderAssets][MaterialParameterCollection]")
{
	TStrongObjectPtr<UMaterialParameterCollection> Collection(NewCollection());
	REQUIRE(Collection);
	AddScalar(*Collection, TEXT("A"), 1.0f);
	AddScalar(*Collection, TEXT("B"), 2.0f);
	AddScalar(*Collection, TEXT("C"), 3.0f);
	AddScalar(*Collection, TEXT("D"), 4.0f);
	AddScalar(*Collection, TEXT("E"), 5.0f);
	AddVector(*Collection, TEXT("Tint"), FLinearColor(0.1f, 0.2f, 0.3f, 0.4f));
	AddVector(*Collection, TEXT("Glow"), FLinearColor(0.5f, 0.6f, 0.7f, 0.8f));

	SECTION("Lookups")
	{
		CHECK(Collection->GetScalarParameterIndexByName(TEXT("C")) == 2);
		CHECK(Collection->GetScalarParameterIndexByName(TEXT("Tint")) == -1);
		CHECK(Collection->GetVectorParameterIndexByName(TEXT("Glow")) == 1);
		CHECK(Collection->GetVectorParameterIndexByName(TEXT("A")) == -1);
		CHECK((Collection->GetScalarParameterNames() == TArray<FName>{ TEXT("A"), TEXT("B"), TEXT("C"), TEXT("D"), TEXT("E") }));
		CHECK((Collection->GetVectorParameterNames() == TArray<FName>{ TEXT("Tint"), TEXT("Glow") }));
		CHECK(Collection->GetBaseParameterCollection() == nullptr);

		bool bFound = false;
		CHECK(Collection->GetScalarParameterDefaultValue(TEXT("D"), bFound) == 4.0f);
		CHECK(bFound);
		CHECK(Collection->GetScalarParameterDefaultValue(TEXT("Missing"), bFound) == 0.0f);
		CHECK_FALSE(bFound);
		CHECK((Collection->GetVectorParameterDefaultValue(TEXT("Tint"), bFound) == FLinearColor(0.1f, 0.2f, 0.3f, 0.4f)));
		CHECK(bFound);
		CHECK((Collection->GetVectorParameterDefaultValue(TEXT("Missing"), bFound) == FLinearColor::Black));
		CHECK_FALSE(bFound);

		const FCollectionScalarParameter* Scalar = Collection->GetScalarParameterByName(TEXT("B"));
		REQUIRE(Scalar);
		CHECK(Scalar == &Collection->ScalarParameters[1]);
		CHECK(Collection->GetScalarParameterByName(TEXT("Glow")) == nullptr);
		const FCollectionVectorParameter* Vector = Collection->GetVectorParameterByName(TEXT("Glow"));
		REQUIRE(Vector);
		CHECK(Vector == &Collection->VectorParameters[1]);
		CHECK(Collection->GetVectorParameterByName(TEXT("B")) == nullptr);

		// Ids and names map to each other, for scalars and vectors alike.
		const FGuid ScalarId = Collection->GetParameterId(TEXT("B"));
		const FGuid VectorId = Collection->GetParameterId(TEXT("Glow"));
		CHECK((ScalarId == Collection->ScalarParameters[1].Id));
		CHECK((VectorId == Collection->VectorParameters[1].Id));
		CHECK((Collection->GetParameterName(ScalarId) == FName(TEXT("B"))));
		CHECK((Collection->GetParameterName(VectorId) == FName(TEXT("Glow"))));
		CHECK_FALSE(Collection->GetParameterId(TEXT("Missing")).IsValid());
		CHECK((Collection->GetParameterName(FGuid::NewGuid()) == NAME_None));
	}

	SECTION("Storage layout")
	{
		// Five scalars pack into two vectors, ahead of the two vector parameters.
		CHECK(Collection->GetTotalVectorStorage() == 4);

		int32 Index = 0;
		int32 Component = 0;
		Collection->GetParameterIndex(Collection->ScalarParameters[0].Id, Index, Component);
		CHECK(Index == 0);
		CHECK(Component == 0);
		Collection->GetParameterIndex(Collection->ScalarParameters[3].Id, Index, Component);
		CHECK(Index == 0);
		CHECK(Component == 3);
		Collection->GetParameterIndex(Collection->ScalarParameters[4].Id, Index, Component);
		CHECK(Index == 1);
		CHECK(Component == 0);
		Collection->GetParameterIndex(Collection->VectorParameters[1].Id, Index, Component);
		CHECK(Index == 3);
		CHECK(Component == -1);
		Collection->GetParameterIndex(FGuid::NewGuid(), Index, Component);
		CHECK(Index == -1);
		CHECK(Component == -1);

		// The data uploaded to the uniform buffer follows the same layout.
		TArray<FVector4f> Data;
		Collection->GetParameterData(Data, nullptr, nullptr);
		REQUIRE(Data.Num() == 4);
		CheckVector(Data[0], FLinearColor(1.0f, 2.0f, 3.0f, 4.0f));
		CHECK(Data[1].X == 5.0f);
		CheckVector(Data[2], FLinearColor(0.1f, 0.2f, 0.3f, 0.4f));
		CheckVector(Data[3], FLinearColor(0.5f, 0.6f, 0.7f, 0.8f));

		// Instance overrides replace a value by name; unknown names change nothing.
		const TMap<FName, float> ScalarOverrides{ { TEXT("B"), 20.0f }, { TEXT("Missing"), 99.0f } };
		const TMap<FName, FLinearColor> VectorOverrides{ { TEXT("Glow"), FLinearColor::Red } };
		Collection->GetParameterData(Data, &ScalarOverrides, &VectorOverrides);
		REQUIRE(Data.Num() == 4);
		CheckVector(Data[0], FLinearColor(1.0f, 20.0f, 3.0f, 4.0f));
		CHECK(Data[1].X == 5.0f);
		CheckVector(Data[2], FLinearColor(0.1f, 0.2f, 0.3f, 0.4f));
		CheckVector(Data[3], FLinearColor::Red);

		// The storage limit is the console variable's value.
		const IConsoleVariable* MaxVectorStorage = IConsoleManager::Get().FindConsoleVariable(TEXT("r.MPC.MaxVectorStorage"));
		REQUIRE(MaxVectorStorage);
		CHECK(UMaterialParameterCollection::GetMaxVectorStorage() == MaxVectorStorage->GetInt());
	}

	SECTION("State id")
	{
		Collection->StateId = FGuid::NewGuid();
		CHECK(Collection->IsInstanceOf(Collection->StateId));
		CHECK_FALSE(Collection->IsInstanceOf(FGuid::NewGuid()));
	}
}

TEST_CASE("RenderAssets::MaterialParameterCollection::What a collection asks of its host", "[RenderAssets][MaterialParameterCollection]")
{
	// Collections other tests left behind are destroyed before the host counts destructions.
	CollectGarbageNow();
	FRecordingHost Host;

	// The default resource comes from the host as the collection is created, in a process that can render.
	const bool bCanEverRender = FApp::CanEverRender();
	UMaterialParameterCollection* Collection = NewCollection();
	REQUIRE(Collection);
	const TWeakObjectPtr<UMaterialParameterCollection> WeakCollection(Collection);
	CHECK(Host.NumCreated == (bCanEverRender ? 1 : 0));
	CHECK(Host.Updates.IsEmpty());

	// Loading gives the collection a state id, a uniform buffer layout and world instances.
	AddScalar(*Collection, TEXT("Speed"), 2.0f);
	AddVector(*Collection, TEXT("Tint"), FLinearColor::Green);
	CHECK_FALSE(Collection->StateId.IsValid());
	CHECK_FALSE(Collection->HasValidUniformBufferStruct());
	Collection->PostLoad();
	CHECK(Collection->StateId.IsValid());
	REQUIRE(Collection->HasValidUniformBufferStruct());
	CHECK(Collection->GetUniformBufferStruct().GetSize() == 2 * sizeof(FVector4f));
	CHECK((Host.AddedToWorlds == TArray<UMaterialParameterCollection*>{ Collection }));

	// The default values go to the default resource, if there is one.
	if (bCanEverRender)
	{
		REQUIRE(Host.Updates.Num() == 1);
		const FRecordingHost::FUpdate& Update = Host.Updates[0];
		CHECK(Update.bCreating);
		CHECK((Update.StateId == Collection->StateId));
		CHECK((Update.OwnerName == Collection->GetFName()));
		REQUIRE(Update.Data.Num() == 2);
		CHECK(Update.Data[0].X == 2.0f);
		CheckVector(Update.Data[1], FLinearColor::Green);
	}
	else
	{
		CHECK(Host.Updates.IsEmpty());
	}

	// A second load keeps the state id and adds the collection to the worlds again.
	const FGuid StateId = Collection->StateId;
	Collection->PostLoad();
	CHECK((Collection->StateId == StateId));
	CHECK(Host.AddedToWorlds.Num() == 2);

	// Garbage collection destroys the collection, and with it any default resource the host created.
	Collection->MarkAsGarbage();
	CollectGarbageNow();
	CHECK_FALSE(WeakCollection.IsValid());
	CHECK(Host.NumDestroyed == Host.NumCreated);
	if (bCanEverRender)
	{
		CHECK(Host.NumDestroyed == 1);
	}
}

TEST_CASE("RenderAssets::MaterialParameterCollection::A base collection", "[RenderAssets][MaterialParameterCollection]")
{
	TStrongObjectPtr<UMaterialParameterCollection> Base(NewCollection());
	TStrongObjectPtr<UMaterialParameterCollection> Derived(NewCollection());
	REQUIRE(Base);
	REQUIRE(Derived);
	AddScalar(*Base, TEXT("Shared"), 1.0f);
	AddVector(*Base, TEXT("Tint"), FLinearColor::Blue);
	Base->PostLoad();
	AddScalar(*Derived, TEXT("Shared"), 2.0f);
	AddScalar(*Derived, TEXT("Own"), 3.0f);

	// Loading against a base it has not seen yet makes the derived collection's parameters fit the base's.
	SetBase(*Derived, Base.Get());
	Derived->PostLoad();
	REQUIRE(Derived->GetBaseParameterCollection() == Base.Get());
	CHECK(Derived->StateId.IsValid());

	SECTION("Parameters and storage include the base")
	{
		// A derived name that the base already uses is renumbered.
		CHECK((Derived->GetScalarParameterNames() == TArray<FName>{ TEXT("Shared"), TEXT("Shared1"), TEXT("Own") }));
		CHECK((Derived->GetVectorParameterNames() == TArray<FName>{ TEXT("Tint") }));

		bool bFound = false;
		CHECK(Derived->GetScalarParameterDefaultValue(TEXT("Shared"), bFound) == 1.0f);
		CHECK(bFound);
		CHECK(Derived->GetScalarParameterDefaultValue(TEXT("Shared1"), bFound) == 2.0f);
		CHECK(bFound);
		CHECK((Derived->GetVectorParameterDefaultValue(TEXT("Tint"), bFound) == FLinearColor::Blue));
		CHECK(bFound);
		CHECK(Derived->GetScalarParameterByName(TEXT("Shared")) == &Base->ScalarParameters[0]);
		CHECK(Derived->GetVectorParameterByName(TEXT("Tint")) == &Base->VectorParameters[0]);
		CHECK((Derived->GetParameterName(Base->VectorParameters[0].Id) == FName(TEXT("Tint"))));
		CHECK((Derived->GetParameterId(TEXT("Tint")) == Base->VectorParameters[0].Id));

		// The base's storage comes first, then the derived collection's.
		CHECK(Derived->GetTotalVectorStorage() == 3);
		CHECK(Derived->GetUniformBufferStruct().GetSize() == 3 * sizeof(FVector4f));
		int32 Index = 0;
		int32 Component = 0;
		Derived->GetParameterIndex(Base->ScalarParameters[0].Id, Index, Component);
		CHECK(Index == 0);
		CHECK(Component == 0);
		Derived->GetParameterIndex(Base->VectorParameters[0].Id, Index, Component);
		CHECK(Index == 1);
		CHECK(Component == -1);
		Derived->GetParameterIndex(Derived->ScalarParameters[1].Id, Index, Component);
		CHECK(Index == 2);
		CHECK(Component == 1);

		TArray<FVector4f> Data;
		Derived->GetParameterData(Data, nullptr, nullptr);
		REQUIRE(Data.Num() == 3);
		CHECK(Data[0].X == 1.0f);
		CheckVector(Data[1], FLinearColor::Blue);
		CHECK(Data[2].X == 2.0f);
		CHECK(Data[2].Y == 3.0f);

		// Instance overrides reach the base's parameters too.
		const TMap<FName, float> ScalarOverrides{ { TEXT("Shared"), 10.0f } };
		Derived->GetParameterData(Data, &ScalarOverrides, nullptr);
		REQUIRE(Data.Num() == 3);
		CHECK(Data[0].X == 10.0f);
		CHECK(Data[2].X == 2.0f);

		// A derived collection is an instance of its base, not the other way around.
		CHECK(Derived->IsInstanceOf(Base->StateId));
		CHECK(Derived->IsInstanceOf(Derived->StateId));
		CHECK_FALSE(Base->IsInstanceOf(Derived->StateId));
	}

	SECTION("A base that changed since the last load")
	{
		const FGuid DerivedStateId = Derived->StateId;

		// The same base loads without a change.
		Derived->PostLoad();
		CHECK((Derived->StateId == DerivedStateId));

		// A base with a new state gives the derived collection a new state too.
		Base->StateId = FGuid::NewGuid();
		Derived->PostLoad();
		CHECK((Derived->StateId != DerivedStateId));
		CHECK(Derived->IsInstanceOf(Base->StateId));
		CHECK((Derived->GetScalarParameterNames() == TArray<FName>{ TEXT("Shared"), TEXT("Shared1"), TEXT("Own") }));
	}

	SECTION("Save and load")
	{
		TStrongObjectPtr<UMaterialParameterCollection> Loaded(NewCollection());
		REQUIRE(Loaded);
		SaveAndLoad(*Derived, *Loaded);
		Loaded->PostLoad();

		CHECK(Loaded->GetBaseParameterCollection() == Base.Get());
		CHECK((Loaded->StateId == Derived->StateId));
		CHECK((Loaded->GetScalarParameterNames() == Derived->GetScalarParameterNames()));
		CHECK((Loaded->GetParameterId(TEXT("Own")) == Derived->GetParameterId(TEXT("Own"))));
		CHECK(Loaded->GetTotalVectorStorage() == 3);

		// A collection whose base is gone forgets it and gets a new state id.
		TStrongObjectPtr<UMaterialParameterCollection> Orphan(NewCollection());
		REQUIRE(Orphan);
		SaveAndLoad(*Derived, *Orphan);
		SetBase(*Orphan, nullptr);
		Orphan->PostLoad();
		CHECK((Orphan->StateId != Derived->StateId));
		CHECK_FALSE(Orphan->IsInstanceOf(Base->StateId));
		CHECK(Orphan->GetTotalVectorStorage() == 1);
		CHECK((Orphan->GetScalarParameterNames() == TArray<FName>{ TEXT("Shared1"), TEXT("Own") }));

		// Losing the base only happens once: a second load keeps the new state id.
		const FGuid OrphanStateId = Orphan->StateId;
		Orphan->PostLoad();
		CHECK((Orphan->StateId == OrphanStateId));
	}
}

} // namespace UE::RenderAssets::Tests::MaterialParameterCollection

#endif // WITH_LOW_LEVEL_TESTS
