// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UObject/UObjectPartials.h"
#include "Algo/Sort.h"
#include "AutoRTFM.h"
#include "Modules/ModuleManager.h"
#include "UObject/AssetRegistryTagsContext.h"
#include "UObject/Class.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/UnrealType.h"

////////////////////////////////////////////////////////////////////////////////////////////////////

namespace UECodeGen_Private
{
	FProperty* ConstructFProperty(FFieldVariant Outer, const FPropertyParamsBase* const*& PropertyArray, int32& NumProperties);
}

namespace UE::CoreUObject::Private
{
	// Find the partial of Class or one of its base classes that owns the given static PartialOffset member
	static FPartialClass* FindPartialByOffsetPtr(const UClass& Class, const int32* PartialOffsetPtr)
	{
		for (const UClass* It = &Class; It; It = It->GetSuperClass())
		{
			for (FPartialClass* Partial = It->Partials; Partial; Partial = Partial->NextPartial)
			{
				if (Partial->PartialOffsetPtr == PartialOffsetPtr && !Partial->bOverridesBasePartial)
				{
					return Partial;
				}
			}
		}
		return nullptr;
	}

	void ConstructUClassPartials(UClass& Class)
	{
		if (!Class.HasAnyClassFlags(CLASS_Partial) || Class.PropertiesStartOffset < 0)
		{
			return;
		}

		UClass* SuperClass = Class.GetSuperClass();
		check(SuperClass); // No root class will have CLASS_Partial set
		ConstructUClassPartials(*SuperClass);

		// UHT sets CLASS_HasInstancedReference from the properties declared in the class and its base classes. It leaves out the
		// properties of partials, which can be in modules the generated code of the class must not depend on. So the flag is
		// completed here: from the partials of the class further down, and from the base class for the partials of base classes
		Class.ClassFlags |= SuperClass->ClassFlags & CLASS_HasInstancedReference;

		// Overriding partials are constructed in the memory of the base class partial they override
		for (FPartialClass** Link = &Class.Partials; *Link; )
		{
			FPartialClass* It = *Link;
			if (It->bOverridesBasePartial)
			{
				// The overriding partial inherits the static PartialOffset member of the partial it derives from
				if (!It->PartialOffsetPtr)
				{
					It->PartialOffsetPtr = It->GetPartialOffsetPtr(); // The overridden partial is in another module
				}
				It->OverriddenPartial = FindPartialByOffsetPtr(*SuperClass, It->PartialOffsetPtr);

				// UHT validates the override, so the overridden partial is only missing when LinkToClass rejected it for being
				// registered too late. Then there's no memory for the override either, and it is left out the same way
				if (!ensureAlwaysMsgf(It->OverriddenPartial, TEXT("Partial '%s' of class '%s' overrides a partial that no base class has, so the partial must not be used"), It->Name, *Class.GetName()))
				{
					*Link = It->NextPartial;
					It->NextPartial = nullptr;
					continue;
				}
			}
			Link = &It->NextPartial;
		}

		FPartialClass* FirstPartial = Class.Partials;
		if (!FirstPartial)
		{
			if (SuperClass->PropertiesStartOffset < 0)
			{
				Class.MinAlignment = FMath::Max(Class.MinAlignment, SuperClass->MinAlignment); // Update alignment in case there are partials that increased alignment in base class
				Class.PropertiesStartOffset = -Align(-SuperClass->PropertiesStartOffset, (int32)Class.MinAlignment); // Pad in front of the partials in case this class increased alignment
				Class.SetPropertiesSize(Class.GetPropertiesSize() - Class.PropertiesStartOffset);
			}
			return;
		}

		check(Class.HasAnyClassFlags(CLASS_Partial));

		if (IsReloadActive())
		{
			UE_LOGF(LogClass, Error, "Class '%ls' has partials, which don't support hot reload or live coding reinstancing", *Class.GetName());
		}

		int32 PropertiesStartOffset = SuperClass->PropertiesStartOffset;
		int16 MemoryMinAlignment = FMath::Max(Class.MinAlignment, SuperClass->MinAlignment);

		// Calculated needed size based on partials size and alignments
		// Every partial gets memory, not just the ones with reflected properties, since native members, vtable pointers and
		// interfaces live in it too. Empty partials report a size of zero. Overriding partials live in the memory of the partial they override.
		int32 NeededSize = 0;
		int32 PartialsAlignment = MemoryMinAlignment;
		for (FPartialClass* It = FirstPartial; It ; It = It->NextPartial)
		{
			if (It->bOverridesBasePartial)
			{
				continue;
			}
			NeededSize = Align(NeededSize, It->Alignment);
			NeededSize += It->Size;
			PartialsAlignment = FMath::Max(PartialsAlignment, (int32)It->Alignment);
		}
		// A negative PropertiesStartOffset is what marks the class and the classes derived from it as having partials, so reserve
		// a minimal slot when the hierarchy only has empty partials
		if (PropertiesStartOffset == 0 && NeededSize == 0)
		{
			NeededSize = 1;
		}
		// PropertiesStartOffset must take alignment of data stored after current partials in to account. Aligning it to the largest
		// partial alignment too places the partials below the same way NeededSize was computed, so they end before the base class's partials
		PropertiesStartOffset = -Align(-PropertiesStartOffset + NeededSize, PartialsAlignment);



		// Create the properties/functions of partials

		// Partial properties go after the class's own properties, ordered by partial name instead of the layout order.
		// Replication indices follow the property order, and UHT doesn't know the partial alignments when it generates ENetFields_Private.
		FField* OwnerProperties = Class.ChildProperties;
		Class.ChildProperties = nullptr;
		TArray<FPartialClass*, TInlineAllocator<16>> PartialsByName;

		int32 PartialOffset = PropertiesStartOffset;

		for (FPartialClass* It = FirstPartial; It ; It = It->NextPartial)
		{
			PartialsByName.Add(It);

			if (It->bOverridesBasePartial)
			{
				It->OverriddenPartial->bIsOverridden = true;
				It->PartialOffset = It->OverriddenPartial->PartialOffset;
			}
			else
			{
				PartialOffset = Align(PartialOffset, It->Alignment);
				It->PartialOffset = PartialOffset;
				*It->PartialOffsetPtr = PartialOffset;
				PartialOffset += It->Size;
			}

#if UE_WITH_CONSTINIT_UOBJECT
			if (It->FirstChild)
			{
				UField* LastChild = nullptr;
				for (UField* Child = It->FirstChild; Child; Child = Child->Next)
				{
					LastChild = Child;
				}
				It->EndChild = Class.Children;
				LastChild->Next = Class.Children;
				Class.Children = It->FirstChild;
			}
#else
			if (It->NumFunctions > 0)
			{
				if (It->NumNativeFunctions > 0)
				{
					const UE::CodeGen::FClassNativeFunction* NativeFuncs = static_cast<const UE::CodeGen::FClassNativeFunction*>(It->NativeFunctions);
					FNativeFunctionRegistrar::RegisterFunctions(&Class, MakeConstArrayView(NativeFuncs, It->NumNativeFunctions));
				}

				// Hook up functions 
				for (int32 FuncIdx = 0; FuncIdx < It->NumFunctions; ++FuncIdx)
				{
					UFunction* (*FuncConstructor)(ETypeConstructPhase) = It->FunctionConstructors[FuncIdx];
					check(FuncConstructor);
					UFunction* Func = FuncConstructor(ETypeConstructPhase::Outer);
					check(Func);
					Func->Next = Class.Children;
					Class.Children = Func;
					Class.AddFunctionToFunctionMap(Func, Func->GetFName());
				}
			}
#endif
		}

		// Prepend the properties in reverse name order so they end up in name order
		Algo::Sort(PartialsByName, [](const FPartialClass* A, const FPartialClass* B) { return FCString::Strcmp(A->Name, B->Name) > 0; });

		// Keep the name order for the forwarded calls, which can't follow the layout (see ForEachPartialOfClass)
		FPartialClass* FirstPartialByName = nullptr;
		for (FPartialClass* It : PartialsByName)
		{
			if (!It->bOverridesBasePartial)
			{
				It->NextPartialByName = FirstPartialByName;
				FirstPartialByName = It;
			}
		}
		for (FPartialClass* It = FirstPartial; It; It = It->NextPartial)
		{
			It->FirstPartialByName = FirstPartialByName;
		}

		bool bHasInstancedReference = false; // Same test as UHT does for the properties of the class
		for (FPartialClass* It : PartialsByName)
		{
#if UE_WITH_CONSTINIT_UOBJECT
			if (It->FirstProperty)
			{
				FProperty* LastProperty = It->FirstProperty;
				for (FProperty* P = It->FirstProperty; P; P = (FProperty*)(P->Next))
				{
					UEProperty_Private::FProperty_DoNotUse::Unsafe_AlterOffset(*P, It->PartialOffset + P->GetOffset_ForInternal());
					bHasInstancedReference |= P->HasAnyPropertyFlags(CPF_InstancedReference | CPF_ContainsInstancedReference);
					LastProperty = P;
				}
				if (LastProperty)
				{
					LastProperty->Next = Class.ChildProperties;
					Class.ChildProperties = It->FirstProperty;
				}
			}
#else
			if (int32 NumProperties = It->NumProperties)
			{
				const UECodeGen_Private::FPropertyParamsBase* const* PropertyArray = It->Properties + NumProperties;
				while (PropertyArray > It->Properties)
				{
					FProperty* Property = UECodeGen_Private::ConstructFProperty(&Class, PropertyArray, NumProperties);
					UEProperty_Private::FProperty_DoNotUse::Unsafe_AlterOffset(*Property, It->PartialOffset + Property->GetOffset_ForInternal());
					bHasInstancedReference |= Property->HasAnyPropertyFlags(CPF_InstancedReference | CPF_ContainsInstancedReference);
				}
			}
#endif
		}

		if (bHasInstancedReference)
		{
			Class.ClassFlags |= CLASS_HasInstancedReference;
		}

		if (OwnerProperties)
		{
			FField* LastOwnerProperty = OwnerProperties;
			while (LastOwnerProperty->Next)
			{
				LastOwnerProperty = LastOwnerProperty->Next;
			}
			LastOwnerProperty->Next = Class.ChildProperties;
			Class.ChildProperties = OwnerProperties;
		}

		// The partials live in front of the object in the same allocation, so the class needs the alignment of its most aligned
		// partial. Otherwise a partial with more alignment than the class only lands on its alignment when the size of the
		// partials happens to be a multiple of it
		MemoryMinAlignment = (int16)PartialsAlignment;

		check(((-PropertiesStartOffset) % MemoryMinAlignment) == 0);
		check(PartialOffset <= SuperClass->PropertiesStartOffset);

		Class.SetPropertiesSize(Class.GetPropertiesSize() - PropertiesStartOffset);
		Class.PropertiesStartOffset = PropertiesStartOffset;
		Class.MinAlignment = MemoryMinAlignment;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////

	void FPartialClass::LinkToClass(UClass& PartialClass)
	{
		// Partials can be in other modules than their class as long as the modules are loaded and initialized together.
		// The layout of a constructed class is final, so a partial registered after that (from a module loaded after the class
		// was constructed, or by a reload) would have no memory in objects of the class. It's reported and left unlinked.
		// A negative PropertiesStartOffset means the partials are laid out already, which happens before the class is flagged as constructed
		bool bIsLate = PartialClass.HasAnyClassFlags(CLASS_Constructed) || PartialClass.GetPropertiesStartOffset() < 0;
#if UE_WITH_CONSTINIT_UOBJECT
		// An earlier registration pass (a module loaded before object processing started) added the class and initialized its
		// properties without flagging it as constructed
		bIsLate |= !PartialClass.HasAnyFlags(RF_NeedInitialization);
#endif
		if (bIsLate)
		{
			if (IsReloadActive())
			{
				UE_LOGF(LogClass, Error, "Class '%ls' has partials, which don't support hot reload or live coding reinstancing", *PartialClass.GetName());
			}
			else
			{
				ensureAlwaysMsgf(false, TEXT("Partial '%s' was registered after its class '%s' was constructed, so objects of the class have no memory for it and the partial must not be used. Load the module of the partial together with the module of its class (same loading phase), or move the partial to the module of its class"), Name, *PartialClass.GetName());
			}
			return;
		}

		// Sort in partials based on alignment first and then name
		FPartialClass* PrevPartial = nullptr;
		for (FPartialClass* It = PartialClass.Partials; It; It = It->NextPartial)
		{
			if (Alignment < It->Alignment || (Alignment == It->Alignment && FCString::Strcmp(Name, It->Name) < 0))
			{
				break;
			}
			PrevPartial = It;
		}
		if (!PrevPartial)
		{
			NextPartial = PartialClass.Partials;
			PartialClass.Partials = this;
		}
		else
		{
			NextPartial = PrevPartial->NextPartial;
			PrevPartial->NextPartial = this;
		}
	}

	bool FPartialClass::RelinkUnchanged(const UClass& PartialClass)
	{
		if (!PartialClass.HasAnyClassFlags(CLASS_Constructed))
		{
			return false;
		}

		// The class keeps the partial it was constructed with, the registration only needs the offset for GetPartial<>()
		for (const FPartialClass* It = PartialClass.Partials; It; It = It->NextPartial)
		{
			if (FCString::Strcmp(Name, It->Name) == 0)
			{
				PartialOffset = It->PartialOffset;
				OverriddenPartial = It->OverriddenPartial;
				bIsOverridden = It->bIsOverridden;
				if (PartialOffsetPtr)
				{
					*PartialOffsetPtr = It->PartialOffset;
				}
				return true;
			}
		}
		return false;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////

	void AddPartialInterfaces(UClass& Class)
	{
		for (const FPartialClass* It = Class.Partials; It; It = It->NextPartial)
		{
			for (int32 Index = 0; Index < It->NumInterfaces; ++Index)
			{
				check(It->PartialOffset != MAX_int32);
#if UE_WITH_CONSTINIT_UOBJECT
				const UE::CodeGen::ConstInit::FClassImplementedInterface& Interface = It->Interfaces[Index];
				Class.Interfaces.Emplace((UClass*)Interface.Class, It->PartialOffset + Interface.PointerOffset, false);
#else
				const UECodeGen_Private::FImplementedInterfaceParams& Interface = It->Interfaces[Index];
				Class.Interfaces.Emplace(Interface.ClassFunc(ETypeConstructPhase::Outer), It->PartialOffset + Interface.Offset, false);
#endif
			}
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////

	// Find the partial that lives in Partial's memory in objects of ObjectClass: the override of the most derived class that has one, or Partial itself.
	// OwnerClass is the class that Partial belongs to.
	static const FPartialClass& FindMostDerivedOverride(const UClass& ObjectClass, const UClass& OwnerClass, const FPartialClass& Partial)
	{
		if (Partial.bIsOverridden)
		{
			for (const UClass* Class = &ObjectClass; Class != &OwnerClass; Class = Class->GetSuperClass())
			{
				for (const FPartialClass* It = Class->Partials; It; It = It->NextPartial)
				{
					if (It->OverriddenPartial == &Partial)
					{
						return *It;
					}
				}
			}
		}
		return Partial;
	}

	// The walks below stop at the first base class without partials. Classes derived at runtime from a partial class
	// (e.g. Blueprint generated classes) have no partials of their own but inherit the partial memory, so they are walked through.
	// Class must have partials, the public functions leave that check to their callers.

	// Calls Func(Partial, PartialMemory) for the partials of Class and its base classes, base classes first.
	// Overriding partials are called in place of the partial they override.
	template<typename FuncType>
	static void ForEachPartialBaseFirst(const UClass& ObjectClass, const UClass& Class, UObject* Obj, const FuncType& Func)
	{
		const UClass& SuperClass = *Class.GetSuperClass();
		if (SuperClass.HasPartials())
		{
			ForEachPartialBaseFirst(ObjectClass, SuperClass, Obj, Func);
		}
		for (const FPartialClass* It = Class.Partials; It; It = It->NextPartial)
		{
			if (!It->bOverridesBasePartial)
			{
				Func(FindMostDerivedOverride(ObjectClass, Class, *It), (uint8*)Obj + It->PartialOffset);
			}
		}
	}

	// Calls Func(Partial, PartialMemory) for the partials of ObjectClass and its base classes, base classes last.
	template<typename FuncType>
	static void ForEachPartialDerivedFirst(const UClass& ObjectClass, UObject* Obj, const FuncType& Func)
	{
		const UClass* Class = &ObjectClass;
		do
		{
			for (const FPartialClass* It = Class->Partials; It; It = It->NextPartial)
			{
				if (!It->bOverridesBasePartial)
				{
					Func(FindMostDerivedOverride(ObjectClass, *Class, *It), (uint8*)Obj + It->PartialOffset);
				}
			}
			Class = Class->GetSuperClass();
		}
		while (Class->HasPartials());
	}

	void ConstructPartials(const UClass& Class, UObject* Obj, const FObjectInitializer& ObjectInitializer)
	{
		// The UObject constructors run open, but the partials are constructed closed like the owner's constructors, so an aborted
		// transaction rolls them back. Destruction skips the partials of aborted objects. The open caller has nothing to undo and
		// continues the abort when it returns, so the status can be ignored
		(void)AutoRTFM::CloseIfTransactional([&Class, Obj, &ObjectInitializer]
		{
			ForEachPartialBaseFirst(Class, Class, Obj, [&ObjectInitializer](const FPartialClass& Partial, uint8* Memory)
			{
				check(Partial.PartialOffset != MAX_int32);
				Partial.Constructor(Memory, ObjectInitializer);
			});
		});
	}

	void CreateDefaultSubobjectsPartials(const UClass& Class, UObject* Obj, const FObjectInitializer& ObjectInitializer)
	{
		// Closed like the owner's constructors, which create their subobjects closed too
		(void)AutoRTFM::CloseIfTransactional([&Class, Obj, &ObjectInitializer]
		{
			ForEachPartialBaseFirst(Class, Class, Obj, [&ObjectInitializer](const FPartialClass& Partial, uint8* Memory)
			{
				if (Partial.CreateDefaultSubobjects)
				{
					Partial.CreateDefaultSubobjects(Memory, ObjectInitializer);
				}
			});
		});
	}

	void PostInitPropertiesPartials(const UClass& Class, UObject* Obj)
	{
		ForEachPartialBaseFirst(Class, Class, Obj, [](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.PostInitProperties)
			{
				Partial.PostInitProperties(Memory);
			}
		});
	}

	void PostLoadPartials(const UClass& Class, UObject* Obj)
	{
		ForEachPartialBaseFirst(Class, Class, Obj, [](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.PostLoad)
			{
				Partial.PostLoad(Memory);
			}
		});
	}

	void BeginDestroyPartials(const UClass& Class, UObject* Obj)
	{
		ForEachPartialDerivedFirst(Class, Obj, [](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.BeginDestroy)
			{
				Partial.BeginDestroy(Memory);
			}
		});
	}

	void DestructPartials(const UClass& Class, UObject* Obj)
	{
		ForEachPartialDerivedFirst(Class, Obj, [](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.Destructor)
			{
				Partial.Destructor(Memory);
			}
		});
	}

	void CallPartialsGetLifetimeReplicatedProps(const UClass& Class, UObject* Obj, TArray<FLifetimeProperty>& OutLifetimeProps)
	{
		ForEachPartialBaseFirst(Class, Class, Obj, [&OutLifetimeProps](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.GetLifetimeReplicatedProps)
			{
				Partial.GetLifetimeReplicatedProps(Memory, OutLifetimeProps);
			}
		});
	}

	// Calls Func(Partial, PartialMemory) for the partials of Class only, ordered by partial name. Overriding partials are called in place of
	// the partial they override, and are skipped as partials of their own class since they live in the memory of the partial they override.
	// The order doesn't follow the layout: alignments can differ between builds (e.g. editor-only members), and the cook's editor writes
	// what a game reads. The name order is kept when the class is laid out.
	// Class must be the class of Obj or one of its base classes.
	template<typename FuncType>
	static void ForEachPartialOfClass(const UClass& Class, UObject& Obj, const FuncType& Func)
	{
		if (!Class.Partials)
		{
			return;
		}
		const UClass& ObjectClass = *Obj.GetClass();
		checkSlow(ObjectClass.IsChildOf(&Class));
		for (const FPartialClass* It = Class.Partials->FirstPartialByName; It; It = It->NextPartialByName)
		{
			Func(FindMostDerivedOverride(ObjectClass, Class, *It), (uint8*)&Obj + It->PartialOffset);
		}
	}

} // UE::CoreUObject::Private

////////////////////////////////////////////////////////////////////////////////////////////////////

namespace UE::CoreUObject::Partials
{
	using Private::FPartialClass;
	using Private::ForEachPartialOfClass;

	void Serialize(const UClass& Class, UObject& Object, FArchive& Ar)
	{
		ForEachPartialOfClass(Class, Object, [&Ar](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.Serialize)
			{
				Partial.Serialize(Memory, Ar);
			}
		});
	}

	void PreSave(const UClass& Class, UObject& Object, FObjectPreSaveContext SaveContext)
	{
		ForEachPartialOfClass(Class, Object, [&SaveContext](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.PreSave)
			{
				Partial.PreSave(Memory, SaveContext);
			}
		});
	}

	void GetAssetRegistryTags(const UClass& Class, const UObject& Object, FAssetRegistryTagsContext Context)
	{
		// The partials' GetAssetRegistryTags is const, the wrapper only takes mutable memory
		ForEachPartialOfClass(Class, const_cast<UObject&>(Object), [&Context](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.GetAssetRegistryTags)
			{
				Partial.GetAssetRegistryTags(Memory, Context);
			}
		});
	}

	bool IsReadyForFinishDestroy(const UClass& Class, UObject& Object)
	{
		// Every partial is asked, since asking is what moves the cleanup of some of them forward
		bool bAllReady = true;
		ForEachPartialOfClass(Class, Object, [&bAllReady](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.IsReadyForFinishDestroy)
			{
				bAllReady &= Partial.IsReadyForFinishDestroy(Memory);
			}
		});
		return bAllReady;
	}

#if WITH_EDITOR
	void BeginCacheForCookedPlatformData(const UClass& Class, UObject& Object, const ITargetPlatform* TargetPlatform)
	{
		ForEachPartialOfClass(Class, Object, [TargetPlatform](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.BeginCacheForCookedPlatformData)
			{
				Partial.BeginCacheForCookedPlatformData(Memory, TargetPlatform);
			}
		});
	}

	bool IsCachedCookedPlatformDataLoaded(const UClass& Class, UObject& Object, const ITargetPlatform* TargetPlatform)
	{
		// Every partial is asked, since asking is what moves the caching of some of them forward
		bool bAllLoaded = true;
		ForEachPartialOfClass(Class, Object, [TargetPlatform, &bAllLoaded](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.IsCachedCookedPlatformDataLoaded)
			{
				bAllLoaded &= Partial.IsCachedCookedPlatformDataLoaded(Memory, TargetPlatform);
			}
		});
		return bAllLoaded;
	}

	void ClearCachedCookedPlatformData(const UClass& Class, UObject& Object, const ITargetPlatform* TargetPlatform)
	{
		ForEachPartialOfClass(Class, Object, [TargetPlatform](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.ClearCachedCookedPlatformData)
			{
				Partial.ClearCachedCookedPlatformData(Memory, TargetPlatform);
			}
		});
	}

	void ClearAllCachedCookedPlatformData(const UClass& Class, UObject& Object)
	{
		ForEachPartialOfClass(Class, Object, [](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.ClearAllCachedCookedPlatformData)
			{
				Partial.ClearAllCachedCookedPlatformData(Memory);
			}
		});
	}

	void WillNeverCacheCookedPlatformDataAgain(const UClass& Class, UObject& Object)
	{
		ForEachPartialOfClass(Class, Object, [](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.WillNeverCacheCookedPlatformDataAgain)
			{
				Partial.WillNeverCacheCookedPlatformDataAgain(Memory);
			}
		});
	}

	void OnCookEvent(const UClass& Class, UObject& Object, UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext)
	{
		ForEachPartialOfClass(Class, Object, [CookEvent, &CookContext](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.OnCookEvent)
			{
				Partial.OnCookEvent(Memory, CookEvent, CookContext);
			}
		});
	}

	void PostEditChangeProperty(const UClass& Class, UObject& Object, FPropertyChangedEvent& PropertyChangedEvent)
	{
		ForEachPartialOfClass(Class, Object, [&PropertyChangedEvent](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.PostEditChangeProperty)
			{
				Partial.PostEditChangeProperty(Memory, PropertyChangedEvent);
			}
		});
	}

	void PreEditChange(const UClass& Class, UObject& Object, FProperty* PropertyAboutToChange)
	{
		ForEachPartialOfClass(Class, Object, [PropertyAboutToChange](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.PreEditChange)
			{
				Partial.PreEditChange(Memory, PropertyAboutToChange);
			}
		});
	}

	void PostEditUndo(const UClass& Class, UObject& Object)
	{
		ForEachPartialOfClass(Class, Object, [](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.PostEditUndo)
			{
				Partial.PostEditUndo(Memory);
			}
		});
	}

	EDataValidationResult IsDataValid(const UClass& Class, const UObject& Object, FDataValidationContext& Context)
	{
		// The partials' IsDataValid is const, the wrapper only takes mutable memory
		EDataValidationResult Result = EDataValidationResult::NotValidated;
		ForEachPartialOfClass(Class, const_cast<UObject&>(Object), [&Context, &Result](const FPartialClass& Partial, uint8* Memory)
		{
			if (Partial.IsDataValid)
			{
				Result = CombineDataValidationResults(Result, Partial.IsDataValid(Memory, Context));
			}
		});
		return Result;
	}
#endif // WITH_EDITOR

#if WITH_EDITORONLY_DATA
	// Calls the static function Member of the partials of Class that declare it themselves, see UHT.
	// There is no object, so an overriding partial can't be called in place of the partial it overrides. The class's own partials are
	// called, then the partials it declares to override those of its base classes, whose forwarding the base classes call
	template<typename FuncType, typename... ArgTypes>
	static void CallStaticPartialsOfClass(const UClass& Class, FuncType* FPartialClass::* Member, ArgTypes&&... Args)
	{
		if (!Class.Partials)
		{
			return;
		}
		for (const FPartialClass* It = Class.Partials->FirstPartialByName; It; It = It->NextPartialByName)
		{
			if (It->*Member)
			{
				(It->*Member)(Args...);
			}
		}

		// Only overriding partials that declare the function themselves have it. In order of their names, like the others
		TArray<const FPartialClass*, TInlineAllocator<4>> Overrides;
		for (const FPartialClass* It = Class.Partials; It; It = It->NextPartial)
		{
			if (It->bOverridesBasePartial && It->*Member)
			{
				Overrides.Add(It);
			}
		}
		Algo::Sort(Overrides, [](const FPartialClass* A, const FPartialClass* B) { return FCString::Strcmp(A->Name, B->Name) < 0; });
		for (const FPartialClass* It : Overrides)
		{
			(It->*Member)(Args...);
		}
	}

	void AppendToClassSchema(const UClass& Class, FAppendToClassSchemaContext& Context)
	{
		CallStaticPartialsOfClass(Class, &FPartialClass::AppendToClassSchema, Context);
	}

	void DeclareConstructClasses(const UClass& Class, TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass)
	{
		CallStaticPartialsOfClass(Class, &FPartialClass::DeclareConstructClasses, OutConstructClasses, SpecificSubclass);
	}
#endif // WITH_EDITORONLY_DATA

} // UE::CoreUObject::Partials

////////////////////////////////////////////////////////////////////////////////////////////////////
