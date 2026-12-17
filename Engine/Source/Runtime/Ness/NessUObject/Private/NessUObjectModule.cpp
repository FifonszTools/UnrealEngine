// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessBindEnum.h"
#include "NessBindInstancedStruct.h"
#include "NessBindStruct.h"
#include "NessDrainBinding.h"
#include "NessLog.h"
#include "NessRegister.h"
#include "NessThreadCheck.h"
#include "NessUObjectBindingsInternal.h"
#include "NessUObjectDynamicIdsInternal.h"
#include "NessUObjectGlobals.h"
#include "NessUObjectHooks.h"
#include "NessUObjectMetaBindingsInternal.h"
#include "NessUObjectRuntime.h"
#include "NessVisualize.h"
#include "Ness/NessUObjectHooksInternal.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "HAL/IConsoleManager.h"
#include "Logging/StructuredLog.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Parse.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Serialization/AsyncPackageLoader.h"
#include "StructUtils/InstancedStructContainer.h"
#include "StructUtils/PropertyBag.h"
#include "StructUtils/UserDefinedStruct.h"
#include "Templates/SubclassOf.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/AnsiStrProperty.h"
#include "UObject/Class.h"
#include "UObject/FieldPathProperty.h"
#include "UObject/Package.h"
#include "UObject/PropertyBagRepository.h"
#include "UObject/StrProperty.h"
#include "UObject/TextProperty.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"
#include "UObject/Utf8StrProperty.h"
#include "UObject/VerseClassProperty.h"
#include "UObject/VerseStringProperty.h"
#include "VerseVM/VBPVMDynamicProperty.h"
#include "VerseVM/LegacyFunctionProperty.h"

DEFINE_LOG_CATEGORY(LogNessUObject);

namespace Ness::UE
{

////////////////////////////////////////////////////////////////////////////////////////////////

static bool IsRunningNessCommandlet()
{
	if (!IsRunningCommandlet())
	{
		return false;
	}

	FString CommandletName = GetCommandletNameFromCmdline();
	return CommandletName.StartsWith(TEXT("Ness")) || CommandletName.StartsWith(TEXT("/Script/Ness"));
}

static bool IsRunningResaveCommandlet()
{
	return GetCommandletNameFromCmdline().Contains(TEXT("NessResave"));
}

// -ness       : type, load and save hooks
// -ness=none  : no hooks, Ness disabled
// -ness=bind  : type hook only
// -ness=load  : type and load hooks
// -ness=save  : type and save hooks
// The ness roundtrip commandlets ignore -ness and pick the hooks they rely on.
// The NessResave commandlet defaults to the save hook, -ness=bind resaves without the Ness payload, e.g. as a size baseline.
static EHookMode GetStartupHookMode()
{
	static const EHookMode Mode = []()
	{
	#if WITH_EDITOR
		if (IsRunningNessCommandlet() && !IsRunningResaveCommandlet())
		{
			return EHookMode::Bind;
		}

		const TCHAR* Params = FCommandLine::Get();
		if (FString Value; FParse::Value(Params, TEXT("-ness="), Value))
		{
			if (Value.Equals(TEXT("none"), ESearchCase::IgnoreCase))
			{
				return EHookMode::None;
			}
			if (Value.Equals(TEXT("bind"), ESearchCase::IgnoreCase))
			{
				return EHookMode::Bind;
			}
			if (Value.Equals(TEXT("load"), ESearchCase::IgnoreCase))
			{
				return EHookMode::Load;
			}
			if (Value.Equals(TEXT("save"), ESearchCase::IgnoreCase))
			{
				return EHookMode::Save;
			}
			if (!Value.Equals(TEXT("all"), ESearchCase::IgnoreCase))
			{
				UE_LOGFMT(LogNessUObject, Warning, "Unknown '-ness={Value}', expected none, bind, load, save or all; using all.", Value);
			}
			return EHookMode::All;
		}

		if (FParse::Param(Params, TEXT("ness")))
		{
			return EHookMode::All;
		}

		if (IsRunningResaveCommandlet())
		{
			return EHookMode::Save;
		}
	#endif // WITH_EDITOR
		return EHookMode::None;
	}();
	return Mode;
}

bool IsNessCommandlineEnabled()
{
	return GetStartupHookMode() != EHookMode::None;
}

////////////////////////////////////////////////////////////////////////////////////////////////

static void InitBatchedProperties()
{
	GUE.Defaults.BindZeroes(GIds.Structs.FieldPath, sizeof(FFieldPath), alignof(FFieldPath));
	GUE.Defaults.BindZeroes(GIds.Structs.Name, sizeof(FName), alignof(FName));
	GUE.Defaults.BindStatic(GIds.Structs.Text, &FText::GetEmpty());
	GUE.Defaults.BindZeroes(GIds.Structs.ClassPtr, sizeof(TSubclassOf<UClass>), alignof(TSubclassOf<UClass>));
	GUE.Defaults.BindZeroes(GIds.Structs.ObjectPtr, sizeof(FObjectPtr), alignof(FObjectPtr));
	GUE.Defaults.BindZeroes(GIds.Structs.WeakObjectPtr, sizeof(FWeakObjectPtr), alignof(FWeakObjectPtr));
	GUE.Defaults.BindZeroes(GIds.Structs.SoftObjectPtr, sizeof(FSoftObjectPtr), alignof(FSoftObjectPtr));
	GUE.Defaults.BindZeroes(GIds.Structs.LazyObjectPtr, sizeof(FLazyObjectPtr), alignof(FLazyObjectPtr));
}

////////////////////////////////////////////////////////////////////////////////////////////////

static void PatchUeLoadSaveSettings()
{
	// Ness currently needs to adjust some operational settings of the
	// engine, which we do here implicitly.

	FAsyncLoadingThreadSettings::Get().bAsyncLoadingThreadEnabled = false;

	// While there is a CVar, GConfig is also used to set the CVar's storage
	// and thus overrides. So we adjust config without leaving it dirty
	if (FConfigFile* EngineConfig = GConfig->FindConfigFile(GEngineIni))
	{
		bool bWasDirty = EngineConfig->Dirty;
		EngineConfig->SetBool(
			TEXT("/Script/Engine.EditorStreamingSettings"),
			TEXT("s.AllowMultithreadedLoading"),
			false);
		EngineConfig->Dirty = bWasDirty;
	}

	if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("save.PackageOffsetTableEnabled")); Var != nullptr)
	{
		Var->Set(true);
	}
}

class FPendingLockScope
{
public:
	UE_NONCOPYABLE(FPendingLockScope);
	FPendingLockScope()
		: bLocked(!AreGUELocksBypassed())
	{
		if (bLocked)
		{
			GUE.PendingLock.Lock();
		}
	}

	~FPendingLockScope()
	{
		if (bLocked)
		{
			GUE.PendingLock.Unlock();
		}
	}

private:
	bool bLocked;
};

#define NESS_PENDING_LOCK() FPendingLockScope UE_JOIN(NessPendingLock, __COUNTER__); NESS_PENDING_PROBE()

class FNessBindingCapture
{
public:
							FNessBindingCapture();
							~FNessBindingCapture();

	void					SchemaBindPendingDataDefinedTypes();
	bool					HasPendingDataDefinedTypes() const;
	void					DispatchDefaultBinds();
	bool					HasPendingDefaultBinds() const { return NumPendingDefaultBinds.load(std::memory_order_acquire) > 0; }
	void					OnTypeRegistered(const UField* Field);
	void					OnTypeUnregistered(const UField* Field);
	void					QueueDefaultBind(FIndexedStruct Bound);

protected:
	void					OnNewCompiledInTypes();
	void					BindStaticRegistrations();

private:
	void					OnNewEnums(TConstArrayView<const UEnum*> NewEnums);
	static void				DropField(const UField* Field);
	static bool				IsBound(const UField* Field);
	void					UpdateNumPending();

	FDelegateHandle			PostCDODelegateHandle;

	TSet<TWeakObjectPtr<const UField>>	PendingDataDefinedTypes;
	TSet<const UField*>		PendingDrops;
	int32					NumBindingPending = 0;
	std::atomic<int32>		NumPending{0};
	TSet<FBindId>			PendingDefaultBinds;
	int32					NumBuildingDefaults = 0;
	std::atomic<int32>		NumPendingDefaultBinds{0};
	TSet<FName>				CompletedCompiledInPackages;
};

FNessBindingCapture::FNessBindingCapture()
{
	auto CompiledInThunk = [this] (FName, ECompiledInUObjectsRegisteredStatus Status)
	{
		// Reflected types of a delayed module aren't registered yet, a later notification covers them and their custom bindings
		if (Status == ECompiledInUObjectsRegisteredStatus::Delayed)
		{
			return;
		}

		// Schema bind new reflected types before statically registered custom bindings replace or extend some of them.
		// PreCDO is only broadcast for modules with reflected classes, others can have reflected structs and custom bindings too.
		{
			NESS_WRITE_LOCK(FNessBindingCapture);
			OnNewCompiledInTypes();
			BindStaticRegistrations();
		}

		if (Status == ECompiledInUObjectsRegisteredStatus::PostCDO)
		{
			DispatchDefaultBinds();
		}
	};
	PostCDODelegateHandle = FCoreUObjectDelegates::CompiledInUObjectsRegisteredDelegate.AddLambda(CompiledInThunk);

	UE_LOGFMT(LogNessUObject, Display, "Automatic schema binding registration enabled");
}

FNessBindingCapture::~FNessBindingCapture()
{
	FCoreUObjectDelegates::CompiledInUObjectsRegisteredDelegate.Remove(PostCDODelegateHandle);
}

void FNessBindingCapture::UpdateNumPending()
{
	NumPending.store(PendingDataDefinedTypes.Num() + PendingDrops.Num() + NumBindingPending, std::memory_order_release);
}

void FNessBindingCapture::OnTypeRegistered(const UField* Field)
{
	check(Field);
	check(Field->HasAnyCastFlags(CASTCLASS_UClass | CASTCLASS_UScriptStruct | CASTCLASS_UEnum | CASTCLASS_UFunction));
	
	if (Field->IsNative())
	{
		return;
	}

	// A placeholder stands in for a missing type under that type's name. Binding its synthesized layout would
	// claim the missing type's id, and saved schemas of the real type would then be planned against it.
	if (::UE::FPropertyBagRepository::IsPropertyBagPlaceholderType(Cast<UStruct>(Field)))
	{
		return;
	}

	NESS_PENDING_LOCK();
	PendingDataDefinedTypes.Add(Field);
	UpdateNumPending();
}

bool FNessBindingCapture::IsBound(const UField* Field)
{
	NESS_ASSERT_READING();

	if (const UEnum* Enum = Cast<UEnum>(Field))
	{
		return !!FindDynamicEnum(Enum);
	}
	return !!FindDynamicStruct(CastChecked<UStruct>(Field));
}

void FNessBindingCapture::OnTypeUnregistered(const UField* Field)
{
	// The layout is going away, so anything queued for it is stale.
	{
		NESS_PENDING_LOCK();
		PendingDataDefinedTypes.Remove(Field);
		UpdateNumPending();
	}

	// Compiled-in types stay bound for the whole process
	if (Field->IsNative())
	{
		return;
	}

	if (IsGUELockHeld())
	{
		// The held lock can't be retaken. The next schema bind drops it, which is exact for enums (dropped by pointer
		// alone) but unbinds a struct against whatever layout it has by then.
		UE_CLOGFMT(!Field->IsA<UEnum>(), LogNessUObject, Warning,
			"Deferring the drop of {Struct}, unregistered while this thread holds GUE.Lock; its bindings are released against its new layout",
			*Field->GetPathName());
		NESS_PENDING_LOCK();
		PendingDrops.Add(Field);
		UpdateNumPending();
		return;
	}

	// Drop before the property chain goes: unbinding walks it, and the write lock
	// waits out any binder still reading it
	// Most links are of types that were never bound (a struct links once after it loads), keep those off the write lock
	bool bBound;
	{
		NESS_READ_LOCK(OnTypeUnregistered);
		bBound = IsBound(Field);
	}
	if (bBound)
	{
		NESS_WRITE_LOCK(OnTypeRegistered);
		DropField(Field);
	}

	NESS_PENDING_LOCK();
	PendingDrops.Remove(Field);
	UpdateNumPending();
}

void FNessBindingCapture::DropField(const UField* Field)
{
	if (const UEnum* Enum = Cast<UEnum>(Field))
	{
		DropEnum(Enum);
	}
	else
	{
		DropStruct(CastChecked<UStruct>(Field));
	}
}

void FNessBindingCapture::SchemaBindPendingDataDefinedTypes()
{
	NESS_ASSERT_WRITING();

	TSet<const UField*> Drops;
	TArray<TWeakObjectPtr<const UField>> Pendings;
	{
		NESS_PENDING_LOCK();
		Drops = MoveTemp(PendingDrops);
		PendingDrops.Reset();

		const EInternalObjectFlags InternalExclusionFlags = GetObjectIteratorDefaultInternalExclusionFlags(EInternalObjectFlags::None);
		for (auto It = PendingDataDefinedTypes.CreateIterator(); It; ++It)
		{
			const UStruct* Struct = Cast<UStruct>(It->Get());
			if (Struct && Struct->HasAnyInternalFlags(InternalExclusionFlags))
			{
				UE_LOGFMT(LogNessUObject, Verbose, "Deferring schema bind of {Struct}, still loading (internal flags {Flags})",
					*Struct->GetPathName(), static_cast<int32>(Struct->GetInternalFlags() & InternalExclusionFlags));
				continue;
			}
			Pendings.Add(*It);
			It.RemoveCurrent();
		}
		NumBindingPending = Pendings.Num();
		UpdateNumPending();
	}
	for (const UField* Field : Drops)
	{
		DropField(Field);
	}
	if (Pendings.IsEmpty())
	{
		return;
	}

	// Counted until bound, so a loader that sees none pending sees the new generation
	ON_SCOPE_EXIT
	{
		NESS_PENDING_LOCK();
		NumBindingPending = 0;
		UpdateNumPending();
	};

	TRACE_CPUPROFILER_EVENT_SCOPE(SchemaBindPendingDataDefinedTypes);

	TArray<const UEnum*> NewEnums;
	TArray<const UStruct*> NewStructs;

	for (const TWeakObjectPtr<const UField>& WeakField : Pendings)
	{
		const UField* Field = WeakField.Get();
		if (!Field)
		{
			continue;
		}

		if (const UEnum* Enum = Cast<UEnum>(Field))
		{
			NewEnums.Add(Enum);
			continue;
		}

		NewStructs.Add(CastChecked<UStruct>(Field));
	}

	OnNewEnums(NewEnums);
	BindStructs(NewStructs);
}

bool FNessBindingCapture::HasPendingDataDefinedTypes() const
{
	return NumPending.load(std::memory_order_acquire) > 0;
}

void FNessBindingCapture::OnNewEnums(TConstArrayView<const UEnum*> NewEnums)
{
	DeclareNewEnums(NewEnums);
}


void FNessBindingCapture::QueueDefaultBind(FIndexedStruct Bound)
{
	NESS_ASSERT_WRITING();

	if (!Bound.Struct->HasAnyCastFlags(CASTCLASS_UScriptStruct))
	{
		return;
	}

	PendingDefaultBinds.Add(Bound.Id);
	NumPendingDefaultBinds.store(PendingDefaultBinds.Num() + NumBuildingDefaults, std::memory_order_release);
}

void FNessBindingCapture::OnNewCompiledInTypes()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(OnNewCompiledInTypes);
	NESS_ASSERT_WRITING();

	TArray<const UEnum*> NewEnums;
	TArray<const UStruct*> NewStructs;
	EInternalObjectFlags InternalExclusionFlags = GetObjectIteratorDefaultInternalExclusionFlags(EInternalObjectFlags::None);

	ForEachObjectOfClass(UPackage::StaticClass(), [&](UObject* Pkg)
	{
		UPackage* Package = static_cast<UPackage*>(Pkg);
		if (!Package->HasAnyPackageFlags(PKG_CompiledIn))
		{
			return;
		}
		if (CompletedCompiledInPackages.Contains(Package->GetFName()))
		{
			return;
		}

		bool bAllStructsReady = true;
		ForEachObjectWithPackage(Package, [InternalExclusionFlags, &NewEnums, &NewStructs, &bAllStructsReady](UObject* Obj)
		{
			// A compiled-in package also holds the types the Verse build generates into it, which are
			// reported by the type hook instead. Only the types the C++ module registered belong here.
			if (!Obj->IsNative())
			{
				return true;
			}

			if (UEnum* Enum = Cast<UEnum>(Obj))
			{
				NewEnums.Add(Enum);
			}
			else if (UStruct* Struct = Cast<UStruct>(Obj))
			{
				if (Struct->HasAnyInternalFlags(InternalExclusionFlags))
				{
					bAllStructsReady = false;
				}
				else
				{
					NewStructs.Add(Struct);
				}
			}
			return true;
		}, EGetObjectsFlags::None, RF_ClassDefaultObject);

		if (bAllStructsReady)
		{
			CompletedCompiledInPackages.Add(Package->GetFName());
		}
	});

	OnNewEnums(NewEnums);
	BindStructs(NewStructs);
}

void FNessBindingCapture::BindStaticRegistrations()
{
	const uint32 Num = Ness::DrainAndBind(GStaticRegistrations);
	UE_LOGFMT(LogNessUObject, Verbose, "Bound {Num} statically registered enums and structs", Num);
}

void FNessBindingCapture::DispatchDefaultBinds()
{
	NESS_ASSERT_UNLOCKED();
	if (!IsInGameThread() || NumPendingDefaultBinds.load(std::memory_order_acquire) == 0)
	{
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(DispatchDefaultBinds);

	TArray<FBindId> Ready;
	{
		NESS_WRITE_LOCK(DispatchDefaultBinds_0);
		TSet<FBindId> Queued;
		Swap(Queued, PendingDefaultBinds);
		Ready.Reserve(Queued.Num());
		for (FBindId Id : Queued)
		{
			const UStruct* Struct = FindDynamicStructOwner(Id);
			if (!Struct)
			{
				continue;
			}
			// Bound directly in the meantime, like a property bag the loader rebinds under a dropped id
			if (GUE.Defaults.IsBound(Id))
			{
				continue;
			}
			if (Struct->HasAnyFlags(RF_NeedLoad) || Struct->HasAnyInternalFlags(EInternalObjectFlags_AsyncLoading))
			{
				PendingDefaultBinds.Add(Id);
				continue;
			}
			Ready.Add(Id);
		}
		NumBuildingDefaults += Ready.Num();
		NumPendingDefaultBinds.store(PendingDefaultBinds.Num() + NumBuildingDefaults, std::memory_order_release);
	}

	// Built apart from the runtime globals: constructors are foreign code, some load or create objects (even though they
	// probably shouldn't), and a load binds, relinks and drops structs
	struct FPrepared
	{
		FBindId				Id;
		const UStruct*		Struct;
		FPreparedDefault	Default;
	};
	TArray<FPrepared> Prepared;
	Prepared.Reserve(Ready.Num());
	for (FBindId Id : Ready)
	{
		const UStruct* Struct;
		{
			// Dropped or rebound by an earlier constructor
			NESS_READ_LOCK(DispatchDefaultBinds_1);
			Struct = FindDynamicStructOwner(Id);
		}
		if (Struct)
		{
			Prepared.Add({Id, Struct, PrepareStructDefault(Struct)});
		}
	}

	{
		// Closed before Prepared goes away, so defaults left uncommitted are
		// destroyed outside the region
		NESS_WRITE_LOCK(DispatchDefaultBinds_2);

		for (FPrepared& Item : Prepared)
		{
			if (FindDynamicStructOwner(Item.Id) != Item.Struct || PendingDefaultBinds.Contains(Item.Id) || GUE.Defaults.IsBound(Item.Id))
			{
				continue;
			}
			CommitStructDefault(Item.Id, MoveTemp(Item.Default));
		}
		NumBuildingDefaults -= Ready.Num();
		NumPendingDefaultBinds.store(PendingDefaultBinds.Num() + NumBuildingDefaults, std::memory_order_release);
	}
}



struct FNessBindingScope
	: public FNessBindingCapture
{
	// Default properties
	const FIntProperty DefaultProperty{FFieldVariant{}, FName{}};			// FProperty is abstract in client config
	const FBoolProperty DefaultBoolProperty{FFieldVariant{}, FName{}};
	const FByteProperty DefaultByteProperty{FFieldVariant{}, FName{}};
	const FStructProperty DefaultStructProperty{FFieldVariant{}, FName{}};
	const FClassProperty DefaultClassProperty{FFieldVariant{}, FName{}};
	const FObjectProperty DefaultObjectProperty{FFieldVariant{}, FName{}};	// FObjectPropertyBase is abstract in client config
	const FSoftClassProperty DefaultSoftClassProperty{FFieldVariant{}, FName{}};
	const FVerseStringProperty DefaultVerseStringProperty{FFieldVariant{}, FName{}};
	const FVerseFunctionProperty DefaultVerseFunctionProperty{FFieldVariant{}, FName{}};
	const FVerseClassProperty DefaultVerseClassProperty{FFieldVariant{}, FName{}};

	const FScriptDelegate DefaultDelegate;
	const TPair<FName, FText> DefaultNameTextPair;

	FNessBindingScope()
	: FNessBindingCapture()
	{
		GUE.Defaults.BindZeroes<FMulticastScriptDelegate>(InlineMulticast.BindId);

		// An unbound delegate isn't saved. Not zeroes since comparing delegates updates their access detector.
		GUE.Defaults.BindStatic(GIds.Structs.Delegate, &DefaultDelegate);

		GUE.Defaults.BindZeroes<FInstancedStructContainerItem>(InstancedStructContainerItem.BindId);
		GUE.Defaults.BindZeroes<TPair<FName, FString>>(NameStringPair.BindId);
		GUE.Defaults.BindZeroes<TPair<FName, int64>>(NameInt64Pair.BindId);
		GUE.Defaults.BindStatic(NameTextPair.BindId, &DefaultNameTextPair);

		// Base properties; with unique schemas for saving/loading
		GUE.Defaults.BindStatic(GIds.Properties.Property, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.BoolProperty, &DefaultBoolProperty);
		GUE.Defaults.BindStatic(GIds.Properties.ByteProperty, &DefaultByteProperty);
		GUE.Defaults.BindStatic(GIds.Properties.StructProperty, &DefaultStructProperty);
		GUE.Defaults.BindStatic(GIds.Properties.ClassProperty, &DefaultClassProperty);
		GUE.Defaults.BindStatic(GIds.Properties.ObjectPropertyBase, &DefaultObjectProperty);
		GUE.Defaults.BindStatic(GIds.Properties.InterfaceProperty, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.SoftClassProperty, &DefaultSoftClassProperty);
		GUE.Defaults.BindStatic(GIds.Properties.DelegateProperty, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.MulticastDelegateProperty, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.FieldPathProperty, &DefaultProperty);

		// MulticastDelegate properties; re-using FMulticastDelegatePropertyBinding with unique bind ids
		GUE.Defaults.BindStatic(GIds.Properties.MulticastInlineDelegateProperty, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.MulticastSparseDelegateProperty, &DefaultProperty);

		// Numeric properties
		GUE.Defaults.BindStatic(GIds.Properties.Int8Property, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.IntProperty, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.FloatProperty, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.UInt64Property, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.UInt32Property, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.UInt16Property, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.Int64Property, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.Int16Property, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.DoubleProperty, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.NumericProperty, &DefaultProperty);

		// Misc properties; re-using FPropertyBinding with unique bind ids
		GUE.Defaults.BindStatic(GIds.Properties.NameProperty, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.StrProperty, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.TextProperty, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.Utf8StrProperty, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.AnsiStrProperty, &DefaultProperty);

		// Object reference properties; re-using FObjectPropertyBaseBinding with unique bind ids
		GUE.Defaults.BindStatic(GIds.Properties.ObjectProperty, &DefaultObjectProperty);
		GUE.Defaults.BindStatic(GIds.Properties.WeakObjectProperty, &DefaultObjectProperty);
		GUE.Defaults.BindStatic(GIds.Properties.LazyObjectProperty, &DefaultObjectProperty);
		GUE.Defaults.BindStatic(GIds.Properties.SoftObjectProperty, &DefaultObjectProperty);

		// Verse properties
		GUE.Defaults.BindStatic(GIds.Properties.VerseStringProperty, &DefaultVerseStringProperty);
		GUE.Defaults.BindStatic(GIds.Properties.VerseFunctionProperty, &DefaultVerseFunctionProperty);
		GUE.Defaults.BindStatic(GIds.Properties.VerseDynamicProperty, &DefaultProperty);
		GUE.Defaults.BindStatic(GIds.Properties.VerseClassProperty, &DefaultVerseClassProperty);
		GUE.Defaults.BindStatic(GIds.Properties.ReferenceProperty, &DefaultProperty);
	}

	void BindCompiledIn()
	{
		OnNewCompiledInTypes();
		BindStaticRegistrations();
	}

	~FNessBindingScope()
	{
		GUE.Defaults.Drop(InlineMulticast.BindId);
		GUE.Defaults.Drop(GIds.Structs.Delegate);
		GUE.Defaults.Drop(InstancedStructContainerItem.BindId);
		GUE.Defaults.Drop(NameStringPair.BindId);
		GUE.Defaults.Drop(NameInt64Pair.BindId);
		GUE.Defaults.Drop(NameTextPair.BindId);

		// Base properties; with unique schemas for saving/loading
		GUE.Defaults.Drop(GIds.Properties.Property);
		GUE.Defaults.Drop(GIds.Properties.BoolProperty);
		GUE.Defaults.Drop(GIds.Properties.ByteProperty);
		GUE.Defaults.Drop(GIds.Properties.StructProperty);
		GUE.Defaults.Drop(GIds.Properties.ClassProperty);
		GUE.Defaults.Drop(GIds.Properties.ObjectPropertyBase);
		GUE.Defaults.Drop(GIds.Properties.InterfaceProperty);
		GUE.Defaults.Drop(GIds.Properties.SoftClassProperty);
		GUE.Defaults.Drop(GIds.Properties.DelegateProperty);
		GUE.Defaults.Drop(GIds.Properties.MulticastDelegateProperty);
		GUE.Defaults.Drop(GIds.Properties.FieldPathProperty);

		// MulticastDelegate properties; re-using FMulticastDelegatePropertyBinding with unique bind ids
		GUE.Defaults.Drop(GIds.Properties.MulticastInlineDelegateProperty);
		GUE.Defaults.Drop(GIds.Properties.MulticastSparseDelegateProperty);

		// Numeric properties
		GUE.Defaults.Drop(GIds.Properties.Int8Property);
		GUE.Defaults.Drop(GIds.Properties.IntProperty);
		GUE.Defaults.Drop(GIds.Properties.FloatProperty);
		GUE.Defaults.Drop(GIds.Properties.UInt64Property);
		GUE.Defaults.Drop(GIds.Properties.UInt32Property);
		GUE.Defaults.Drop(GIds.Properties.UInt16Property);
		GUE.Defaults.Drop(GIds.Properties.Int64Property);
		GUE.Defaults.Drop(GIds.Properties.Int16Property);
		GUE.Defaults.Drop(GIds.Properties.DoubleProperty);
		GUE.Defaults.Drop(GIds.Properties.NumericProperty);

		// Misc properties; re-using FPropertyBinding with unique bind ids
		GUE.Defaults.Drop(GIds.Properties.NameProperty);
		GUE.Defaults.Drop(GIds.Properties.StrProperty);
		GUE.Defaults.Drop(GIds.Properties.TextProperty);
		GUE.Defaults.Drop(GIds.Properties.Utf8StrProperty);
		GUE.Defaults.Drop(GIds.Properties.AnsiStrProperty);

		// Object reference properties; re-using FObjectPropertyBaseBinding with unique bind ids
		GUE.Defaults.Drop(GIds.Properties.ObjectProperty);
		GUE.Defaults.Drop(GIds.Properties.WeakObjectProperty);
		GUE.Defaults.Drop(GIds.Properties.LazyObjectProperty);
		GUE.Defaults.Drop(GIds.Properties.SoftObjectProperty);

		// Verse properties
		GUE.Defaults.Drop(GIds.Properties.VerseStringProperty);
		GUE.Defaults.Drop(GIds.Properties.VerseFunctionProperty);
		GUE.Defaults.Drop(GIds.Properties.VerseDynamicProperty);
		GUE.Defaults.Drop(GIds.Properties.VerseClassProperty);
		GUE.Defaults.Drop(GIds.Properties.ReferenceProperty);
	}

	TScopedStructBinding<FTransform, FDefaultRuntime> Transform;
	TScopedStructBinding<FGuid, FDefaultRuntime> Guid;
	TScopedStructBinding<FColor, FDefaultRuntime> Color;
	TScopedStructBinding<FLinearColor, FDefaultRuntime> LinearColor;
	TScopedStructBinding<FFrameNumber, FDefaultRuntime> FrameNumber;
	TScopedStructBinding<FFieldPath, FDefaultRuntime> FieldPath{GIds.Structs.FieldPath};
	TScopedStructBinding<FScriptDelegate, FDefaultRuntime> Delegate{GIds.Structs.Delegate};
	TScopedStructBinding<FInstancedStruct, FDefaultRuntime> InstancedStruct{GIds.Structs.InstancedStruct};
	TScopedStructBinding<FInstancedStructContainer, FDefaultRuntime> InstancedStructContainer{GIds.Structs.InstancedStructContainer};
	TScopedStructBinding<FInstancedStructContainerItem, FDefaultRuntime, FInstancedStructContainerItemBinding> InstancedStructContainerItem{GIds.Structs.InstancedStructContainerItem};
	TScopedStructBinding<FStructChildProperty, FDefaultRuntime, FStructChildPropertyBinding> StructChildProperty;
	TScopedStructBinding<FPropertyBagContainerTypes, FDefaultRuntime> PropertyBagContainerTypes{GIds.Structs.PropertyBagContainerTypes};
	TScopedStructBinding<FPropertyBagMeta, FDefaultRuntime> PropertyBagMeta{GIds.Structs.PropertyBagMeta};
	// MulticastDelegate declaration is shared with MulticastSparseDelegate
	TScopedStructBinding<FMulticastScriptDelegate, FDefaultRuntime> InlineMulticast{FSplitStructId{GIds.Structs.MulticastInlineDelegate, GIds.Structs.MulticastDelegate}};

	TScopedEnumDeclaration<EClassFlags, EEnumMode::Flag, FDefaultRuntime> ClassFlags;
	TScopedEnumDeclaration<EFunctionFlags, EEnumMode::Flag, FDefaultRuntime> FunctionFlags;
	TScopedEnumDeclaration<EStructFlags, EEnumMode::Flag, FDefaultRuntime> StructFlags;
	TScopedEnumDeclaration<EPropertyFlags, EEnumMode::Flag, FDefaultRuntime> PropertyFlags;
	TScopedEnumDeclaration<UEnum::ECppForm, EEnumMode::Flat, FDefaultRuntime> EnumCppForms;
	TScopedEnumDeclaration<UEnum::EUnderlyingType, EEnumMode::Flat, FDefaultRuntime> EnumUnderlyingTypes;

	TScopedStructBinding<UStruct, FDefaultRuntime> Struct{GIds.Structs.Struct};
	TScopedStructBinding<UClass, FDefaultRuntime> Class{GIds.Structs.Class};
	TScopedStructBinding<UFunction, FDefaultRuntime> Function{GIds.Structs.Function};
	TScopedStructBinding<UScriptStruct, FDefaultRuntime> ScriptStruct{GIds.Structs.ScriptStruct};
	TScopedStructBinding<UEnum, FDefaultRuntime> Enum{GIds.Structs.Enum};
	TScopedStructBinding<UUserDefinedStruct, FDefaultRuntime, FUserDefinedStructDefaultInstanceBinding> UserDefinedStructDefaultInstance{GIds.Structs.UserDefinedStructDefaultInstance};
	TScopedStructBinding<UClass, FDefaultRuntime, FClassDefaultInstanceBinding> ClassDefaultInstance{GIds.Structs.ClassDefaultInstance};
	TScopedStructBinding<FImplementedInterface, FDefaultRuntime> ImplementedInterface;
	TScopedStructBinding<TPair<FName, FString>, FDefaultRuntime> NameStringPair;
	TScopedStructBinding<TPair<FName, int64>, FDefaultRuntime> NameInt64Pair;
	TScopedStructBinding<TPair<FName, FText>, FDefaultRuntime> NameTextPair;

	// Base properties; with unique schemas for saving/loading
	TScopedStructBinding<FProperty, FDefaultRuntime, FPropertyBinding> Property{GIds.Properties.Property};
	TScopedStructBinding<FBoolProperty, FDefaultRuntime, FBoolPropertyBinding> BoolProperty{GIds.Properties.BoolProperty};
	TScopedStructBinding<FByteProperty, FDefaultRuntime, FBytePropertyBinding> ByteProperty{GIds.Properties.ByteProperty};
	TScopedStructBinding<FStructProperty, FDefaultRuntime, FStructPropertyBinding> StructProperty{GIds.Properties.StructProperty};
	TScopedStructBinding<FClassProperty, FDefaultRuntime, FClassPropertyBinding> ClassProperty{GIds.Properties.ClassProperty};
	TScopedStructBinding<FObjectPropertyBase, FDefaultRuntime, FObjectPropertyBaseBinding> ObjectPropertyBase{GIds.Properties.ObjectPropertyBase};
	TScopedStructBinding<FInterfaceProperty, FDefaultRuntime, FInterfacePropertyBinding> InterfaceProperty{ GIds.Properties.InterfaceProperty };
	TScopedStructBinding<FSoftClassProperty, FDefaultRuntime, FSoftClassPropertyBinding> SoftClassProperty{GIds.Properties.SoftClassProperty};
	TScopedStructBinding<FDelegateProperty, FDefaultRuntime, FDelegatePropertyBinding> DelegateProperty{GIds.Properties.DelegateProperty};
	TScopedStructBinding<FMulticastDelegateProperty, FDefaultRuntime, FMulticastDelegatePropertyBinding> MulticastDelegateProperty{GIds.Properties.MulticastDelegateProperty};
	TScopedStructBinding<FFieldPathProperty, FDefaultRuntime, FFieldPathPropertyBinding> FieldPathProperty{GIds.Properties.FieldPathProperty};

	// MulticastDelegate properties; re-using FMulticastDelegatePropertyBinding with unique bind ids
	TScopedStructBinding<FMulticastInlineDelegateProperty, FDefaultRuntime, FMulticastDelegatePropertyBinding> MulticastInlineDelegateProperty{GIds.Properties.MulticastInlineDelegateProperty};
	TScopedStructBinding<FMulticastSparseDelegateProperty, FDefaultRuntime, FMulticastDelegatePropertyBinding> MulticastSparseDelegateProperty{GIds.Properties.MulticastSparseDelegateProperty};

	// Numeric properties; re-using FPropertyBinding with unique bind ids
	TScopedStructBinding<FInt8Property, FDefaultRuntime, FPropertyBinding> Int8Property{GIds.Properties.Int8Property};
	TScopedStructBinding<FIntProperty, FDefaultRuntime, FPropertyBinding> IntProperty{GIds.Properties.IntProperty};
	TScopedStructBinding<FFloatProperty, FDefaultRuntime, FPropertyBinding> FloatProperty{GIds.Properties.FloatProperty};
	TScopedStructBinding<FUInt64Property, FDefaultRuntime, FPropertyBinding> UInt64Property{GIds.Properties.UInt64Property};
	TScopedStructBinding<FUInt32Property, FDefaultRuntime, FPropertyBinding> UInt32Property{GIds.Properties.UInt32Property};
	TScopedStructBinding<FUInt16Property, FDefaultRuntime, FPropertyBinding> UInt16Property{GIds.Properties.UInt16Property};
	TScopedStructBinding<FInt64Property, FDefaultRuntime, FPropertyBinding> Int64Property{GIds.Properties.Int64Property};
	TScopedStructBinding<FInt16Property, FDefaultRuntime, FPropertyBinding> Int16Property{GIds.Properties.Int16Property};
	TScopedStructBinding<FDoubleProperty, FDefaultRuntime, FPropertyBinding> DoubleProperty{GIds.Properties.DoubleProperty};

	// Misc properties; re-using FPropertyBinding with unique bind ids
	TScopedStructBinding<FNameProperty, FDefaultRuntime, FPropertyBinding> NameProperty{GIds.Properties.NameProperty};
	TScopedStructBinding<FStrProperty, FDefaultRuntime, FPropertyBinding> StrProperty{GIds.Properties.StrProperty};
	TScopedStructBinding<FTextProperty, FDefaultRuntime, FPropertyBinding> TextProperty{GIds.Properties.TextProperty};
	TScopedStructBinding<FUtf8StrProperty, FDefaultRuntime, FPropertyBinding> Utf8StrProperty{GIds.Properties.Utf8StrProperty};
	TScopedStructBinding<FAnsiStrProperty, FDefaultRuntime, FPropertyBinding> AnsiStrProperty{GIds.Properties.AnsiStrProperty};

	// Object reference properties; re-using FObjectPropertyBaseBinding with unique bind ids
	TScopedStructBinding<FObjectProperty, FDefaultRuntime, FObjectPropertyBaseBinding> ObjectProperty{GIds.Properties.ObjectProperty};
	TScopedStructBinding<FWeakObjectProperty, FDefaultRuntime, FObjectPropertyBaseBinding> WeakObjectProperty{GIds.Properties.WeakObjectProperty};
	TScopedStructBinding<FLazyObjectProperty, FDefaultRuntime, FObjectPropertyBaseBinding> LazyObjectProperty{GIds.Properties.LazyObjectProperty};
	TScopedStructBinding<FSoftObjectProperty, FDefaultRuntime, FObjectPropertyBaseBinding> SoftObjectProperty{GIds.Properties.SoftObjectProperty};

	// Verse properties; FReferenceProperty (in Solaris) and FVerseDynamicProperty (in CoreUObject) add no serialized members to FProperty
	TScopedStructBinding<FVerseStringProperty, FDefaultRuntime, FVerseStringPropertyBinding> VerseStringProperty{GIds.Properties.VerseStringProperty};
	TScopedStructBinding<FVerseFunctionProperty, FDefaultRuntime, FVerseFunctionPropertyBinding> VerseFunctionProperty{GIds.Properties.VerseFunctionProperty};
	TScopedStructBinding<FVerseDynamicProperty, FDefaultRuntime, FPropertyBinding> VerseDynamicProperty{GIds.Properties.VerseDynamicProperty};
	TScopedStructBinding<FVerseClassProperty, FDefaultRuntime, FVerseClassPropertyBinding> VerseClassProperty{GIds.Properties.VerseClassProperty};
	TScopedStructBinding<FProperty, FDefaultRuntime, FPropertyBinding> ReferenceProperty{GIds.Properties.ReferenceProperty};
};

static TUniquePtr<FNessBindingScope> BindingScopePtr = nullptr;
static TUniquePtr<DbgVis::FIdScope> DebugIdScopePtr = nullptr;
static FDelegateHandle GPostGarbageCollectHandle;

void DispatchDefaultBinds()
{
	if (BindingScopePtr)
	{
		BindingScopePtr->DispatchDefaultBinds();
	}
}

void SchemaBindPendingDataDefinedTypes()
{
	if (BindingScopePtr)
	{
		BindingScopePtr->SchemaBindPendingDataDefinedTypes();
	}
}

bool HasPendingDataDefinedTypes()
{
	return BindingScopePtr && BindingScopePtr->HasPendingDataDefinedTypes();
}

void QueueDefaultBinds(TConstArrayView<FIndexedStruct> Bound)
{
	if (BindingScopePtr)
	{
		for (FIndexedStruct Struct : Bound)
		{
			BindingScopePtr->QueueDefaultBind(Struct);
		}
	}
}

bool HasPendingDefaultBinds()
{
	return BindingScopePtr && BindingScopePtr->HasPendingDefaultBinds();
}

void NotifyTypeRegistered(const UField* Field)
{
	if (BindingScopePtr)
	{
		BindingScopePtr->OnTypeRegistered(Field);
	}
}

void NotifyTypeUnregistered(const UField* Field)
{
	if (BindingScopePtr)
	{
		BindingScopePtr->OnTypeUnregistered(Field);
	}
}

void BindUObjectModuleOnceImpl()
{
	NESS_ASSERT_WRITING();
	UE_CALL_ONCE([]()
	{
		check(IsInGameThread() && !IsAsyncLoadingMultithreaded());
		BindingScopePtr = MakeUnique<FNessBindingScope>();
		BindingScopePtr->BindCompiledIn();
	});
}

void BindUObjectModuleOnce()
{
	// Might be better to pre-condition this function on Ness being enabled
	if (IsNessCommandlineEnabled())
	{
		BindUObjectModuleOnceImpl();
	}
}

static FDelegateHandle GBindUObjectHandle;
static void BindUObject(FName Name, ECompiledInUObjectsRegisteredStatus Status)
{
	if (Status == ECompiledInUObjectsRegisteredStatus::PreCDO)
	{
		{
			NESS_WRITE_LOCK(PreCDO);
			BindUObjectModuleOnceImpl();
		}
		FCoreUObjectDelegates::CompiledInUObjectsRegisteredDelegate.Remove(GBindUObjectHandle);
		GBindUObjectHandle.Reset();
	}
}

static void StartupUObject()
{
	const EHookMode HookMode = GetStartupHookMode();
	if (HookMode == EHookMode::None)
	{
		UE_LOGFMT(LogNessUObject, Log, "Ness is disabled.");
		return;
	}

	UE_LOGFMT(LogNessUObject, Display, "Ness is enabled with automatic binding registration on module loads.");

#if NESS_THREAD_CHECKS
	ThreadCheck::Arm(true);
#endif

	PatchUeLoadSaveSettings();
	GBindUObjectHandle = FCoreUObjectDelegates::CompiledInUObjectsRegisteredDelegate.AddStatic(BindUObject);
	GPostGarbageCollectHandle = FCoreUObjectDelegates::GetPostGarbageCollect().AddStatic(&DrainBindings);

	{
		NESS_WRITE_LOCK(StartupUObject);
		DebugIdScopePtr = MakeUnique<DbgVis::FIdScope>(GIds.Indexer, "SensName");
		InitBatchedProperties();
	}

#if UE_WITH_NESS
	SetEngineHooks(HookMode);
#endif
}

void ShutdownUObject()
{
#if UE_WITH_NESS
	SetEngineHooks(EHookMode::None);
#endif

	FCoreUObjectDelegates::GetPostGarbageCollect().Remove(GPostGarbageCollectHandle);
	GPostGarbageCollectHandle.Reset();

	{
		NESS_WRITE_LOCK(ShutdownUObject);
		BindingScopePtr.Reset();
		DebugIdScopePtr.Reset();
	}

#if NESS_THREAD_CHECKS
	ThreadCheck::Arm(false);
#endif
}

} // namespace Ness::UE

class FNessUObjectModule final : public IModuleInterface
{
	virtual void StartupModule() override { Ness::UE::StartupUObject(); }
	virtual void ShutdownModule() override { Ness::UE::ShutdownUObject(); }
};
IMPLEMENT_MODULE(FNessUObjectModule, NessUObject);
