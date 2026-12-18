// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IVerseNativeModule.h"
#include "Misc/PackageName.h"
#include "Templates/SharedPointer.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/PropertyOptional.h"
#include "UObject/Script.h"
#include "UObject/VerseClassProperty.h"
#include "Logging/LogMacros.h"
#include "Modules/ModuleManager.h"
#include "PropertyReference.h"
#include "VerseContentScope.h"
#include "VerseInteropLogCategory.h"
#include "VerseInteropUtils.h"
#include "VerseJson.h"
#include "VerseRuntimeTypeProperty.h"
#include "VersePredictsContext.h"
#include "VerseStm.h"
#include "VerseVM/VBPVMDynamicProperty.h"
#include "VerseVM/LegacyFunctionProperty.h"
#include "VerseVM/VVMExecutionContext.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMObjectPrinting.h"
#include "VerseVM/VVMVerseClass.h"

#if !WITH_VERSE_BPVM || defined(__INTELLISENSE__)
#include "Containers/StringConv.h"
#include "VerseVM/Inline/VVMClassInline.h"
#include "VerseVM/VVMGlobalProgram.h"
#include "VerseVM/VVMPackage.h"
#include "VerseVM/VVMTask.h"
#endif

DEFINE_LOG_CATEGORY(LogVerseInterop);

class IModuleInterface;
class FVerseNativeModule;
struct FVniPackageDesc;

struct FVniPackageBinding
{
	const FVniPackageDesc* PackageDesc = nullptr;
	IModuleInterface* LoadedModule = nullptr;
	bool bCompiled = false;
};

class FVerseNativeModule : public IVerseNativeModule
{
	friend IVerseNativeModule;

	inline static const FName NAME_VerseNative = FName("VerseNative");

	// Packages and types register during static initialization, which can occur before the module manager can be used.
	// Cache the module instance from Startup to Shutdown so we can check directly when it is too early.
	inline static FVerseNativeModule* Instance = nullptr;

	//~ Begin IModuleInterface interface
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;
	//~ End IModuleInterface interface

	//~ Begin IVerseNativeModule interface
	virtual TArray<const FVniPackageDesc*> GetAllVniPackages() const override;
	virtual const FVniPackageDesc* FindVniPackage(FName ModuleName) const override;
	virtual bool DoesPluginContainVniPackages(FName Name) const override;
	virtual void RegisterVniPackageJitDelegate(FVniPackageJitDelegate Delegate) override;
	virtual void UnregisterVniPackageJitDelegate() override;
	virtual void RegisterVniPackagePurgeDelegate(FVniPackagePurgeDelegate Delegate) override;
	virtual void UnregisterVniPackagePurgeDelegate() override;
	virtual void DeferVniPackageBuilds(FName MountPointName) override;
	virtual void ReleaseVniPackageBuilds(FName MountPointName) override;

#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM
	AUTORTFM_DISABLE virtual void AddExtraIntrinsics(const uLang::CSemanticProgram& Program, FExtraIntrinsicMap& OutBindings) const override;
#endif

#if WITH_VERSE_BPVM
	virtual bool TryBindVniType(const TSharedRef<ISolarisRuntime>& OwningRuntime, UField* Type) override;
#endif
#if !WITH_VERSE_BPVM || defined(__INTELLISENSE__)
	virtual bool TryBindVniType(Verse::VPackage& Package, UStruct* Type) override;
	virtual bool TryBindVniModule(Verse::VPackage& Package, const FTopLevelAssetPath& Path) override;
#endif
	//~End IVerseNativeModule interface

	TSharedPtr<FVniPackageBinding> FindPackageBinding(FName ModuleName);

	void RegisterPendingVniPackages();
	void UnregisterVniPackage(_Verse_Private___::FVniPackageAutoRegistrar*);
	void RegisterPendingVniTypes();
	void UnregisterVniType(_Verse_Private___::FVniTypeAutoRegistrar*);
	void OnCompiledInUObjectsRegistered(FName ModuleName, ECompiledInUObjectsRegisteredStatus Status);
	void OnModuleChanged(FName ModuleName, EModuleChangeReason ChangeReason);
	void BuildPendingPackages();

	// Catalog of all currently existing VNI packages, indexed by C++ module name
	TMap<FName, TSharedRef<FVniPackageBinding>> AllVniPackageBindings;

	// Names of plugins containing VNI packages.
	TSet<FName> AllVniPlugins;

	// Modules whose package builds are held back, by the mount point DeferVniPackageBuilds was called for
	TMap<FName, TArray<FName>> PendingGameFeaturePlugins;

	// Collection of all packages waiting to be built
	TArray<FName, TInlineAllocator<1>> PendingVniPackageBuilds;
	bool bUObjectsHaveBeenCreated = false;

	// Catalog of all currently existing VNI types, indexed by asset path
	TMap<FTopLevelAssetPath, _Verse_Private___::FVniTypeAutoRegistrar*> AllVniTypeBindings;

	// Delegate that can jit compile a Verse package when requested
	FVniPackageJitDelegate VniPackageJitDelegate;

	// Delegate that can forget a Verse package when requested
	FVniPackagePurgeDelegate VniPackagePurgeDelegate;

	/* Handler for blueprint VM exceptions */
	static void HandleBlueprintException(const UObject* Object, const struct FFrame& Frame, const FBlueprintExceptionInfo& ExceptionInfo);
	FDelegateHandle BlueprintExceptionDelegateHandle;

#if !WITH_VERSE_VM
	void OnUnwindRuntimeError();
	FDelegateHandle OnUnwindRuntimeErrorHandle;
#endif
};

void FVerseNativeModule::StartupModule()
{
	Instance = this;

	// Hack to add our Verse property types to FFieldClass::GetNameToFieldClassMap()
	FOptionalProperty::StaticClass();
	FReferenceProperty::StaticClass();
	FVerseStringProperty::StaticClass();
	FVerseClassProperty::StaticClass();
	FVerseFunctionProperty::StaticClass();
#if WITH_VERSE_BPVM
	FVerseDynamicProperty::StaticClass();
	FVerseRuntimeTypeProperty::StaticClass();
#endif

	FCoreUObjectDelegates::CompiledInUObjectsRegisteredDelegate.AddRaw(this, &FVerseNativeModule::OnCompiledInUObjectsRegistered);
	FModuleManager::Get().OnModulesChanged().AddRaw(this, &FVerseNativeModule::OnModuleChanged);

	// Bootstrap VerseNative by invoking the callbacks that weren't installed yet when we loaded.
	// This can recursively register dependency modules, which mutates AllVniPackageBindings.
	RegisterPendingVniPackages();
	RegisterPendingVniTypes();
	TArray<FName, TInlineAllocator<1>> EarlyVniModules;
	for (const TPair<FName, TSharedRef<FVniPackageBinding>>& Pair : AllVniPackageBindings)
	{
		if (FModuleManager::Get().IsModuleLoaded(Pair.Key))
		{
			EarlyVniModules.Add(Pair.Key);
		}
	}
	for (FName Module : EarlyVniModules)
	{
		OnCompiledInUObjectsRegistered(Module, ECompiledInUObjectsRegisteredStatus::Delayed);
		if (Module != NAME_VerseNative)
		{
			OnModuleChanged(Module, EModuleChangeReason::ModuleLoaded);
		}
	}

#if WITH_VERSE_BPVM
	BlueprintExceptionDelegateHandle = FBlueprintCoreDelegates::OnScriptException.AddStatic(FVerseNativeModule::HandleBlueprintException);
#endif

#if !WITH_VERSE_VM
	OnUnwindRuntimeErrorHandle = FVerseRuntimeErrorDelegates::OnUnwindRuntimeError.AddRaw(this, &FVerseNativeModule::OnUnwindRuntimeError);
#endif
}

void FVerseNativeModule::ShutdownModule()
{
#if !WITH_VERSE_VM
	FVerseRuntimeErrorDelegates::OnUnwindRuntimeError.Remove(OnUnwindRuntimeErrorHandle);
#endif

	VniPackageJitDelegate.Unbind();
	VniPackagePurgeDelegate.Unbind();

	FBlueprintCoreDelegates::OnScriptException.Remove(BlueprintExceptionDelegateHandle);

	FCoreUObjectDelegates::CompiledInUObjectsRegisteredDelegate.RemoveAll(this);
	FModuleManager::Get().OnModulesChanged().RemoveAll(this);

	Instance = nullptr;
}

TArray<const FVniPackageDesc*> FVerseNativeModule::GetAllVniPackages() const
{
	TArray<const FVniPackageDesc*> VniPackages;
	VniPackages.Reserve(AllVniPackageBindings.Num());
	for (const TTuple<FName, TSharedRef<FVniPackageBinding>>& VniPackage : AllVniPackageBindings)
	{
#if (WITH_ENGINE && !IS_PROGRAM) || WITH_PLUGIN_SUPPORT // Same switch as inside FPluginManager::ConfigureEnabledPlugins()
		if (VniPackage.Value->bCompiled)
#endif
		{
			VniPackages.Add(VniPackage.Value->PackageDesc);
		}
#if (WITH_ENGINE && !IS_PROGRAM) || WITH_PLUGIN_SUPPORT // Same switch as inside FPluginManager::ConfigureEnabledPlugins()
		else
		{
			const FVniPackageName& Name = VniPackage.Value->PackageDesc->Name;
			UE_LOGF(LogVerseInterop, Display, "GetAllVniPackages: Ignoring VNI package %ls/%ls since the containing plugin %ls is not mounted.", Name.MountPointName, Name.CppModuleName, Name.MountPointName);
		}
#endif
	}
	return VniPackages;
}

const FVniPackageDesc* FVerseNativeModule::FindVniPackage(FName ModuleName) const
{
	const TSharedRef<FVniPackageBinding>* Binding = AllVniPackageBindings.Find(ModuleName);
	return Binding ? (*Binding)->PackageDesc : nullptr;
}

bool FVerseNativeModule::DoesPluginContainVniPackages(FName Name) const
{
	return AllVniPlugins.Contains(Name);
}

void FVerseNativeModule::RegisterVniPackageJitDelegate(FVniPackageJitDelegate Delegate)
{
	ensureMsgf(!VniPackageJitDelegate.IsBound(), TEXT("VniPackageJitDelegate is intended to only ever being set once."));
	VniPackageJitDelegate = Delegate;
	if (bUObjectsHaveBeenCreated)
	{
		BuildPendingPackages();
	}
}

void FVerseNativeModule::UnregisterVniPackageJitDelegate()
{
	VniPackageJitDelegate.Unbind();
}

void FVerseNativeModule::RegisterVniPackagePurgeDelegate(FVniPackagePurgeDelegate Delegate)
{
	ensureMsgf(!VniPackagePurgeDelegate.IsBound(), TEXT("VniPackagePurgeDelegate is intended to only ever being set once."));
	VniPackagePurgeDelegate = Delegate;
}

void FVerseNativeModule::UnregisterVniPackagePurgeDelegate()
{
	VniPackagePurgeDelegate.Unbind();
}

TSharedPtr<FVniPackageBinding> FVerseNativeModule::FindPackageBinding(FName ModuleName)
{
	TSharedRef<FVniPackageBinding>* BindingRef = AllVniPackageBindings.Find(ModuleName);
	return BindingRef != nullptr ? *BindingRef : TSharedPtr<FVniPackageBinding>();
}

#include "VerseVM/VVMVerseStruct.h"

namespace
{
void SetNativeTypeDesc(UField* Type, const FVniTypeDesc& TypeDesc)
{
	if (UVerseClass* VerseClass = Cast<UVerseClass>(Type))
	{
		VerseClass->SetNativeTypeDesc(&TypeDesc);
	}
	else if (UVerseStruct* VerseStruct = Cast<UVerseStruct>(Type))
	{
		VerseStruct->SetNativeTypeDesc(&TypeDesc);
	}
	else if (UVerseEnum* VerseEnum = Cast<UVerseEnum>(Type))
	{
		VerseEnum->SetNativeTypeDesc(&TypeDesc);
	}
	else
	{
		check(!"Unexpected type");
	}
}
}

#if WITH_VERSE_BPVM
// Called at build time and at load time for modules, classes, structs, and enums.
bool FVerseNativeModule::TryBindVniType(const TSharedRef<ISolarisRuntime>& OwningRuntime, UField* Type)
{
	if (_Verse_Private___::FVniTypeAutoRegistrar* const* Binding = AllVniTypeBindings.Find(FTopLevelAssetPath(Type)))
	{
		const FVniTypeDesc& TypeDesc = (*Binding)->Registration->TypeDesc;
		SetNativeTypeDesc(Type, TypeDesc);
		return (*Binding)->BindingFunc(Type, OwningRuntime);
	}
	// else, the native module containing the binding hasn't been loaded 
	// (which will perform the binding post module-load -- see RegisterNativeBinding),
	// or there is no native binding for this class (@TODO: figure out how 
	// to discern between then two, and error on the latter)
	return false;
}
#endif
#if !WITH_VERSE_BPVM || defined(__INTELLISENSE__)
// Called at build time and load time for classes and structs.
bool FVerseNativeModule::TryBindVniType(Verse::VPackage& Package, UStruct* Type)
{
	if (_Verse_Private___::FVniTypeAutoRegistrar* const* Binding = AllVniTypeBindings.Find(FTopLevelAssetPath(Type)))
	{
		const FVniTypeDesc& TypeDesc = (*Binding)->Registration->TypeDesc;
		SetNativeTypeDesc(Type, TypeDesc);
		auto VerseModulePath = StringCast<UTF8CHAR>(TypeDesc.VerseModulePath);
		auto VerseScopeName = StringCast<UTF8CHAR>(TypeDesc.VerseScopeName);

		TUtf8StringBuilder<32> VerseScopePath = WriteToUtf8String<32>(VerseModulePath, "/", VerseScopeName);
		return (*Binding)->BindingFunc(&Package, VerseScopePath, Type);
	}
	return false;
}

// Called at build time (via FVerseVmAssembler) for modules.
// TODO: Call at load time when we start using VerseVM cooked framework packages.
bool FVerseNativeModule::TryBindVniModule(Verse::VPackage& Package, const FTopLevelAssetPath& Path)
{
	if (_Verse_Private___::FVniTypeAutoRegistrar* const* Binding = AllVniTypeBindings.Find(Path))
	{
		const FVniTypeDesc& TypeDesc = (*Binding)->Registration->TypeDesc;
		auto VerseModulePath = StringCast<UTF8CHAR>(TypeDesc.VerseModulePath);

		// Modules have an empty scope name.
		if (ensure(FStringView(TypeDesc.VerseScopeName).IsEmpty()))
		{
			return (*Binding)->BindingFunc(&Package, VerseModulePath, nullptr);
		}
	}
	return false;
}
#endif

// Sequence of events when loading a module that contains a VNI package:
// - Static initializers register the VNI package and its types.
//   This runs at startup in monolithic builds, or during LoadLibrary in modular builds.
// - OnCompiledInUObjectsRegistered recursively loads dependency modules,
//   then compiles or loads the UClass package, which binds the registered types.
// - StartupModule runs, and may expect the UClasses to be available.
// - OnModulesChanged performs delayed linking, if necessary.
//
// The UClass package may be delayed in several situations:
// - During engine startup, before UObject registration is enabled
// - Before VerseNative and Solaris/SolarisLoadCompiler have loaded
// - If the module belongs to a GameFeaturePlugin that has not yet been registered

namespace
{
	// TODO: Move individual type registrars into their package? Or just wait for UHT?
	_Verse_Private___::FVniPackageAutoRegistrar* GPendingVniPackageRegistrations = nullptr;
	_Verse_Private___::FVniTypeAutoRegistrar* GPendingVniTypeRegistrations = nullptr;
#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM
	_Verse_Private___::FExtraIntrinsicAutoRegistrar* GExtraIntrinsicRegistrations = nullptr;
#endif

	template <typename RegistrarType>
	void Insert(RegistrarType*& Registrations, RegistrarType* Desc)
	{
		Desc->Next = Registrations;
		if (Desc->Next)
		{
			Desc->Next->Prev = Desc;
		}
		Registrations = Desc;
	}

	template <typename RegistrarType>
	void Remove(RegistrarType*& Registrations, RegistrarType* Desc)
	{
		if (Registrations == Desc)
		{
			Registrations = Desc->Next;
		}
		if (Desc->Prev)
		{
			Desc->Prev->Next = Desc->Next;
		}
		if (Desc->Next)
		{
			Desc->Next->Prev = Desc->Prev;
		}
		Desc->Prev = nullptr;
		Desc->Next = nullptr;
	}
}

#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM
void IVerseNativeModule::RegisterExtraIntrinsics(_Verse_Private___::FExtraIntrinsicAutoRegistrar* Registrar)
{
	Insert(GExtraIntrinsicRegistrations, Registrar);
}

void IVerseNativeModule::UnregisterExtraIntrinsics(_Verse_Private___::FExtraIntrinsicAutoRegistrar* Registrar)
{
	Remove(GExtraIntrinsicRegistrations, Registrar);
}

void FVerseNativeModule::AddExtraIntrinsics(const uLang::CSemanticProgram& Program, FExtraIntrinsicMap& OutBindings) const
{
	for (const _Verse_Private___::FExtraIntrinsicAutoRegistrar* Registrar = GExtraIntrinsicRegistrations; Registrar; Registrar = Registrar->Next)
	{
		Registrar->Bind(Program, OutBindings);
	}
}
#endif

IVerseNativeModule* IVerseNativeModule::GetPtr()
{
	return FModuleManager::GetModulePtr<IVerseNativeModule>(NAME_VerseNative);
}

IVerseNativeModule& IVerseNativeModule::Get()
{
	return FModuleManager::LoadModuleChecked<IVerseNativeModule>(NAME_VerseNative);
}

void IVerseNativeModule::RegisterVniPackage(_Verse_Private___::FVniPackageAutoRegistrar* Registrar)
{
	Insert(GPendingVniPackageRegistrations, Registrar);
	if (FVerseNativeModule* NativeModule = FVerseNativeModule::Instance)
	{
		NativeModule->RegisterPendingVniPackages();
	}
}

void IVerseNativeModule::UnregisterVniPackage(_Verse_Private___::FVniPackageAutoRegistrar* Registrar)
{
	Remove(GPendingVniPackageRegistrations, Registrar);
	if (FVerseNativeModule* NativeModule = FVerseNativeModule::Instance)
	{
		NativeModule->UnregisterVniPackage(Registrar);
	}
}

void IVerseNativeModule::RegisterVniType(_Verse_Private___::FVniTypeAutoRegistrar* Registrar)
{
	Insert(GPendingVniTypeRegistrations, Registrar);
	if (FVerseNativeModule* NativeModule = FVerseNativeModule::Instance)
	{
		NativeModule->RegisterPendingVniTypes();
	}
}

void IVerseNativeModule::UnregisterVniType(_Verse_Private___::FVniTypeAutoRegistrar* Registrar)
{
	Remove(GPendingVniTypeRegistrations, Registrar);
	if (FVerseNativeModule* NativeModule = FVerseNativeModule::Instance)
	{
		NativeModule->UnregisterVniType(Registrar);
	}
}

void FVerseNativeModule::RegisterPendingVniPackages()
{
	while (_Verse_Private___::FVniPackageAutoRegistrar* Registrar = GPendingVniPackageRegistrations)
	{
		const FVniPackageDesc* PackageDesc = Registrar->PackageDesc;
		FName CppModuleName(PackageDesc->Name.CppModuleName);

		// With both VNI and UHT creating this bind structure, we need to locate the existing entry
		// if is already exists
		TSharedRef<FVniPackageBinding>* Binding = AllVniPackageBindings.Find(CppModuleName);
		if (Binding == nullptr)
		{
			Binding = &AllVniPackageBindings.Emplace(CppModuleName, MakeShared<FVniPackageBinding>());
		}

		if ((*Binding)->PackageDesc != nullptr)
		{
			// Check for mismatches while we have to support VNI
			const FVniPackageDesc* ExistingDesc = (*Binding)->PackageDesc;
			check(TCString<TCHAR>::Strcmp(ExistingDesc->Name.CppModuleName, PackageDesc->Name.CppModuleName) == 0);
			check(TCString<TCHAR>::Strcmp(ExistingDesc->Name.MountPointName, PackageDesc->Name.MountPointName) == 0);
			check(TCString<TCHAR>::Strcmp(ExistingDesc->VersePath, PackageDesc->VersePath) == 0);
			check(ExistingDesc->VerseScope == PackageDesc->VerseScope);
			check(TCString<TCHAR>::Strcmp(ExistingDesc->VerseDirectoryPath, PackageDesc->VerseDirectoryPath) == 0);
			check(TCString<TCHAR>::Strcmp(ExistingDesc->PublicName, PackageDesc->PublicName) == 0);
			check(ExistingDesc->bEnableVNI == PackageDesc->bEnableVNI);
			check(ExistingDesc->NumDependencies == PackageDesc->NumDependencies);
			if (ExistingDesc->NumDependencies == PackageDesc->NumDependencies)
			{
				for (int32 Index = 0; Index < ExistingDesc->NumDependencies; ++Index)
				{
					check(TCString<TCHAR>::Strcmp(ExistingDesc->Dependencies[Index].CppModuleName, PackageDesc->Dependencies[Index].CppModuleName) == 0);
					check(TCString<TCHAR>::Strcmp(ExistingDesc->Dependencies[Index].MountPointName, PackageDesc->Dependencies[Index].MountPointName) == 0);
				}
			}
		}
		else
		{
			(*Binding)->PackageDesc = PackageDesc;
		}

		// Many VNI-only API plugins currently default their VerseScope to PublicUser.
		// For SolarisModule to know to include them in the framework build, note them here.
		// Note: This cannot be gated by Verse::CVarForceCompileFramework, as this runs before -dpcvars are set.
		// TODO: Fix those plugins, enforce their VerseScope is set correctly, and remove this.
		AllVniPlugins.Add(PackageDesc->Name.MountPointName);

		if (CppModuleName != NAME_VerseNative && FModuleManager::Get().IsModuleLoaded(CppModuleName))
		{
			UE_LOGF(LogVerseInterop, Warning, "VNI module `%ls` was loaded before `VerseNative` or `Solaris`. Its Verse API was unusable between these loads.", *CppModuleName.ToString());
		}

		Remove(GPendingVniPackageRegistrations, GPendingVniPackageRegistrations);
	}
}

void FVerseNativeModule::UnregisterVniPackage(_Verse_Private___::FVniPackageAutoRegistrar* Registrar)
{
	// Both package structures will be removed around the same time.  It doesn't matter if we try and remove twice
	AllVniPackageBindings.Remove(Registrar->PackageDesc->Name.CppModuleName);
}

void FVerseNativeModule::RegisterPendingVniTypes()
{
	while (_Verse_Private___::FVniTypeAutoRegistrar* Registrar = GPendingVniTypeRegistrations)
	{
		const FVniTypeDesc& TypeDesc = Registrar->Registration->TypeDesc;
		_Verse_Private___::FVniTypeAutoRegistrar*& NewRegistrar = AllVniTypeBindings.Emplace(FTopLevelAssetPath(FName(TypeDesc.UEPackageName), FName(TypeDesc.UEName)));
		NewRegistrar = Registrar;

		Remove(GPendingVniTypeRegistrations, GPendingVniTypeRegistrations);
	}
}

void FVerseNativeModule::UnregisterVniType(_Verse_Private___::FVniTypeAutoRegistrar* Registrar)
{
	const FVniTypeDesc& TypeDesc = Registrar->Registration->TypeDesc;
	AllVniTypeBindings.Remove(FTopLevelAssetPath(FName(TypeDesc.UEPackageName), FName(TypeDesc.UEName)));
}

void FVerseNativeModule::DeferVniPackageBuilds(FName MountPointName)
{
	if (TArray<FName>* PendingBuilds = PendingGameFeaturePlugins.Find(MountPointName))
	{
		TStringBuilder<128> MessageBuilder;
		MessageBuilder.Appendf(TEXT("OnGameFeaturePreMounting: Game feature plugin %s was already in PendingGameFeaturePlugins with %i pending builds: "), *MountPointName.ToString(), PendingBuilds->Num());
		FStringView Separator = TEXT("");
		for (FName PendingBuild : *PendingBuilds)
		{
			MessageBuilder.Append(Separator);
			Separator = TEXT(", ");
			MessageBuilder.Append(*PendingBuild.ToString());
		}
		UE_LOGF(LogVerseInterop, Log, "%ls", *MessageBuilder);
	}
	else
	{
		UE_LOGF(LogVerseInterop, Verbose, "OnGameFeaturePreMounting: Adding game feature plugin %ls to PendingGameFeaturePlugins.", *MountPointName.ToString());
		PendingGameFeaturePlugins.Add(MountPointName);
	}
}

void FVerseNativeModule::ReleaseVniPackageBuilds(FName MountPointName)
{
	UE_LOGF(LogVerseInterop, Verbose, "OnGameFeatureRegistering: Flushing pending VNI builds for modules of game feature plugin %ls.", *MountPointName.ToString());
	TArray<FName> PendingBuilds;
	PendingGameFeaturePlugins.RemoveAndCopyValue(MountPointName, PendingBuilds);
	for (FName ModuleName : PendingBuilds)
	{
		OnCompiledInUObjectsRegistered(ModuleName, ECompiledInUObjectsRegisteredStatus::PostCDO);
	}
}

void FVerseNativeModule::OnCompiledInUObjectsRegistered(FName ModuleName, ECompiledInUObjectsRegisteredStatus Status)
{
	// Some modules load before objects can be registered. This is signaled with the Delayed status.
	// When delayed objects are eventually registered, this delegate is called again with NAME_None.
	if (Status == ECompiledInUObjectsRegisteredStatus::Delayed ||
		Status == ECompiledInUObjectsRegisteredStatus::PostCDO ||
		Status == ECompiledInUObjectsRegisteredStatus::SkippedCDO)
	{
		if (TSharedPtr<FVniPackageBinding> Binding = FindPackageBinding(ModuleName))
		{
			// TODO: We could enable this check in monolithic builds, but VerseTestScriptCmd et al don't mount plugins.
#if !IS_MONOLITHIC
			if (!FPackageName::MountPointExists(FString::Printf(TEXT("/%s/"), Binding->PackageDesc->Name.MountPointName)))
			{
				UE_LOGF(LogVerseInterop, Warning, "VNI module `%ls` was loaded but the associated mount point `%ls` cannot be found. Maybe a module was loaded that belongs to a disabled plugin.",
					Binding->PackageDesc->Name.CppModuleName, Binding->PackageDesc->Name.MountPointName);
			}
#endif

			if (TArray<FName> *PendingBuilds = PendingGameFeaturePlugins.Find(Binding->PackageDesc->Name.MountPointName))
			{
				// TODO: Is there any way to load GFP VNI packages in time for StartupModule?
				UE_LOGF(LogVerseInterop, Log, "VNI module `%ls` is part of a GameFeaturePlugin. Its Verse API will be unusable until it is registered.", *ModuleName.ToString());
				PendingBuilds->Add(ModuleName);
				return;
			}

			PendingVniPackageBuilds.Add(ModuleName);
		}
	}

	if (Status == ECompiledInUObjectsRegisteredStatus::PostCDO ||
		Status == ECompiledInUObjectsRegisteredStatus::SkippedCDO)
	{
		// Object registration may start happening before we are ready to load or build VNI packages.
		// In that case, we continue to delay package loads/builds until the VNI JIT delegate is set.
		bUObjectsHaveBeenCreated = true;
		if (VniPackageJitDelegate.IsBound())
		{
			BuildPendingPackages();
		}
	}
}

void FVerseNativeModule::OnModuleChanged(FName ModuleName, EModuleChangeReason ChangeReason)
{
	if (ChangeReason == EModuleChangeReason::ModuleLoaded)
	{
		if (TSharedPtr<FVniPackageBinding> Binding = FindPackageBinding(ModuleName))
		{
			Binding->LoadedModule = &FModuleManager::GetModuleChecked<IModuleInterface>(ModuleName);

			if (PendingGameFeaturePlugins.Contains(Binding->PackageDesc->Name.MountPointName))
			{
				return;
			}

			if (VniPackageJitDelegate.IsBound())
			{
				VniPackageJitDelegate.Execute({}, EVniJitTask::ReLink);
			}
		}
	}
	else if (ChangeReason == EModuleChangeReason::ModuleUnloaded)
	{
		if (TSharedPtr<FVniPackageBinding> Binding = FindPackageBinding(ModuleName))
		{
			Binding->LoadedModule = nullptr;

			Binding->bCompiled = false;
			VniPackagePurgeDelegate.ExecuteIfBound(Binding->PackageDesc);

			// Unbind any types in this package if they haven't already been removed.
			// Match the package by module name, not by descriptor pointer: when both VNI and UHT generate a descriptor for
			// a module, the binding keeps whichever registered first (see RegisterPendingVniPackages), while the type
			// descriptors point at VNI's, so a pointer compare finds nothing and leaves BoundType dangling.
			for (TPair<FTopLevelAssetPath, _Verse_Private___::FVniTypeAutoRegistrar*>& TypeBinding : AllVniTypeBindings)
			{
				const FVniTypeRegistration* Registration = TypeBinding.Value->Registration;
				const FVniPackageDesc* TypePackageDesc = Registration ? Registration->TypeDesc.VersePackageDesc : nullptr;
				if (TypePackageDesc != nullptr
					&& (TypePackageDesc == Binding->PackageDesc || ModuleName == FName(TypePackageDesc->Name.CppModuleName)))
				{
					TypeBinding.Value->Registration->Unbind();
				}
			}
		}
	}
}

void FVerseNativeModule::BuildPendingPackages()
{
	// Recursively load dependency modules. This can mutate PendingVniPackageBuilds.
	TArray<const FVniPackageDesc*, TInlineAllocator<1>> PackageDescs;
	PackageDescs.Reserve(PendingVniPackageBuilds.Num());
	for (FName ModuleName : PendingVniPackageBuilds)
	{
		// Packages may be unregistered before we get around to building them.
		if (TSharedPtr<FVniPackageBinding> Binding = FindPackageBinding(ModuleName))
		{
			PackageDescs.Add(Binding->PackageDesc);
			Binding->bCompiled = true;
		}
	}
	PendingVniPackageBuilds.Empty();
	for (const FVniPackageDesc* PackageDesc : PackageDescs)
	{
		TArrayView<const FVniPackageName> Dependencies = MakeArrayView(PackageDesc->Dependencies, PackageDesc->NumDependencies);
		for (const FVniPackageName& Dependency : Dependencies)
		{
			FName DependencyName(Dependency.CppModuleName);
			IModuleInterface* DependencyModule = FModuleManager::Get().LoadModule(DependencyName);
			if (DependencyModule && !AllVniPackageBindings.Contains(DependencyName))
			{
				UE_LOGF(LogVerseInterop, Warning, "VNI dependency module `%ls` was loaded but did not register a package description.", Dependency.CppModuleName);
			}
		}
	}

	if (!PackageDescs.IsEmpty())
	{
		VniPackageJitDelegate.Execute(PackageDescs, EVniJitTask::Build);
	}
}

#if WITH_VERSE_BPVM
namespace verse
{
void NoteClientPredictsRunawayAbort();
}

// Called when Verse-invoked C++ raises a Blueprint exception (via `ThrowScriptException`).
void FVerseNativeModule::HandleBlueprintException(const UObject* Object, const struct FFrame& Frame, const FBlueprintExceptionInfo& ExceptionInfo)
{
	const EBlueprintExceptionType::Type ExceptionType = ExceptionInfo.GetType();
	switch (ExceptionType)
	{
		// Convert these types of Blueprint exceptions to Verse runtime errors.
		case EBlueprintExceptionType::AccessViolation:
		case EBlueprintExceptionType::InfiniteLoop:
		case EBlueprintExceptionType::FatalError:
			break;

		// Outside of an AutoRTFM transaction, Verse runtime errors are themselves Blueprint exceptions of this type.
		case EBlueprintExceptionType::AbortExecution:
		case EBlueprintExceptionType::Breakpoint:
		case EBlueprintExceptionType::Tracepoint:
		case EBlueprintExceptionType::WireTracepoint:
		case EBlueprintExceptionType::NonFatalError:
		case EBlueprintExceptionType::UserRaisedError:
		default:
			return;
	}

	// Only convert Blueprint exceptions to runtime errors when they are caused directly by Verse.
	// Let exceptions caused by Blueprints stop when they reach C++.
	if (Frame.Node != nullptr && !Frame.Node->GetOwnerClass()->GetClass()->IsChildOf<UVerseClass>())
	{
		return;
	}

	if ((ExceptionType == EBlueprintExceptionType::AccessViolation || ExceptionType == EBlueprintExceptionType::InfiniteLoop)
		&& verse::GetTLSPredictsClientContextNodeID().IsClient())
	{
		if (ExceptionType == EBlueprintExceptionType::InfiniteLoop)
		{
			verse::NoteClientPredictsRunawayAbort();
		}
		const_cast<FFrame&>(Frame).bAbortingExecution = true;
		Verse::Stm::StmRollbackAll();
		return;
	}

	if (ExceptionType == EBlueprintExceptionType::InfiniteLoop)
	{
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(Verse::ERuntimeDiagnostic::ErrRuntime_InfiniteLoop, TEXT("%s"), *ExceptionInfo.GetDescription().ToString());
		return;
	}

	if (ExceptionType == EBlueprintExceptionType::FatalError)
	{
		// NOTE: (yiliang.siew) We expect this to be temporary since eventually all of this will be done using the new Verse VM.
		const TOptional<FString> Key = FTextInspector::GetKey(ExceptionInfo.GetDescription());
		if (Key.IsSet() && *Key == TEXT("AbortedByLanguage"))
		{
			RAISE_VERSE_RUNTIME_ERROR_FORMAT(Verse::ERuntimeDiagnostic::ErrRuntime_TransactionAbortedByLanguage, TEXT("%s"), *ExceptionInfo.GetDescription().ToString());
			return;
		}
	}
	// This should not occur, and if it does we should be careful about what we reveal (e.g., access violations)
	RAISE_VERSE_RUNTIME_ERROR_FORMAT(Verse::ERuntimeDiagnostic::ErrRuntime_Internal, TEXT("Internal error encountered: %s."), *ExceptionInfo.GetDescription().ToString());
}
#endif

#if !WITH_VERSE_VM
void FVerseNativeModule::OnUnwindRuntimeError()
{
	Verse::Stm::StmRollbackAll();
}
#endif

IMPLEMENT_MODULE(FVerseNativeModule, VerseNative);
