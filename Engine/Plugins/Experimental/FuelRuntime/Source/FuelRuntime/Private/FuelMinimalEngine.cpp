// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "FuelMinimalEngine.h"

#include "ClassUseModules.h"
#include "CoreGlobals.h"
#include "Editor.h"
#include "Editor/EditorProviderRegistration.h"
#include "Elements/Framework/EngineElements.h"
#include "Engine/AssetManager.h"
#include "Engine/EngineBaseTypes.h"
#include "Engine/World.h"
#include "GameFramework/WorldSettings.h"
#include "HAL/PlatformTime.h"
#include "LevelInstance/LevelInstanceSubsystem.h"
#include "Misc/CoreDelegates.h"
#include "Misc/PackageName.h"
#include "Modules/ModuleManager.h"
#include "EditorSubsystem.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "PhysicsPublic.h"
#include "Subsystems/EngineSubsystem.h"
#include "Subsystems/SubsystemCollection.h"
#include "Templates/UnrealTemplate.h"
#include "Fuel.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "Virtualization/VirtualizationSystem.h"

extern ENGINE_API void InitializeRenderingCVarsCaching();

UFuelMinimalEngine::UFuelMinimalEngine(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
	, PlayWorlds(*this)
{
	// UWorld::InitializeNewWorld spawns the world settings actor through this member without
	// null-checking it or GEngine, and then checks the result, so it is the one class reference
	// that has to be resolved before any world exists. UEngine::InitializeObjectReferences is
	// what normally fills it in, from config. The rest of the class references it would resolve
	// are either null-checked at their use sites or belong to systems this host never starts,
	// so they are left unset rather than loaded.
	WorldSettingsClass = AWorldSettings::StaticClass();
}

void UFuelMinimalEngine::Init(IEngineLoop* InEngineLoop)
{
	EngineLoop = InEngineLoop;

	// UEditorEngine::Init registers these first thing. Engine-module code reaches the editor through
	// them, and some of it dereferences them unchecked - ULevelInstanceSubsystem's edit path, for one.
	// Registering only stores pointers to stateless forwarders, so boots that never edit a level pay
	// nothing for it. What the forwarders reach is created on first use, such as the selection sets, or
	// null-checked where only UEditorEngine::Init/InitEditor would create it, such as the transaction
	// buffer and the timer manager.
	UE::Editor::RegisterEditorProviders();

	// UEngine::Init registers these before FURL::StaticInit
	RegisterEngineElements();

	FURL::StaticInit();

	// FEngineLoop::PreInit fills the scalability CVar cache, and this boot skips it. Saving a loaded level
	// registers its components (ULevel::PreSaveFromRoot), and primitive registration reads the cache through
	// GetCachedScalabilityCVars(), which asserts bInitialized. UEngine::PreExit unregisters the sink.
	InitializeRenderingCVarsCaching();

	// Rooting precedes the subsystem collection because UEngine::AddReferencedObjects is the
	// only thing that keeps the collection - and every world context registered later - alive.
	// WorldList is a TIndirectArray, so the reflection system does not trace it.
	AddToRoot();

	// Membership limits itself: FSubsystemModuleWatcher skips subsystems whose owning module was
	// never started, which in a curated module set excludes most of them. Anything created here
	// runs before config and object references are resolved, exactly as it would under
	// UEngine::Init, so a subsystem reading those in Initialize is broken there too.
	EngineSubsystemCollection.Initialize(this);

	// The editor collection, without the rest of InitializeObjectReferences - its other work is
	// UEngine's special-material and asset-manager pass, which this host replaces with a mock.
	EditorSubsystemCollection.Initialize(this);

	// The editor world context, mirroring the GIsEditor branch of UEngine::Init. The editor scripting
	// path depends on it existing rather than on anything in it: UUnrealEditorSubsystem::GetEditorWorld
	// resolves GEditor->GetEditorWorldContext(false).World(), which check(false)s when no
	// EWorldType::Editor context is registered at all, and the placement path reads GWorld directly.
	// Skip InitWorld: initializing here brings up the world subsystems, and under GIsEditor
	// ULevelInstanceSubsystem loads LevelInstanceEditor, which pulls LevelEditor and MainFrame into a
	// process with no Slate, during engine init. The consumers this exists for need the context and a
	// level, not an initialized world - and SpawnActor is already proven against uninitialized ones.
	FWorldContext& EditorContext = CreateNewWorldContext(EWorldType::Editor);
	EditorContext.SetCurrentWorld(UWorld::CreateWorld(EWorldType::Editor, /*bInformEngineOfWorld*/ true,
		NAME_None, /*InWorldPackage*/ nullptr, /*bAddToRoot*/ true, SP_NumPlatforms,
		/*InIVS*/ nullptr, /*bInSkipInitWorld*/ true));
	GWorld = EditorContext.World();

	// A level instance asked to load waits in ULevelInstanceSubsystem's queue for UWorld::Tick, which
	// UEditorEngine::Tick runs on the editor world every frame. Nothing ticks a world here, so the load
	// would never happen. The daemon and MCP loops pump the core ticker; -interactive blocks on input and
	// does not, so loads requested there still wait. Until a level is loaded the editor world is
	// uninitialized, so a boot that never loads one pays a world-context lookup per pump and nothing more.
	LevelInstanceTickHandle = FTSTicker::GetCoreTicker().AddTicker(TEXT("FuelMinimalEngine.LevelInstances"), 0.0f,
		[WeakThis = TWeakObjectPtr<UFuelMinimalEngine>(this)](float)
		{
			if (UFuelMinimalEngine* This = WeakThis.Get())
			{
				This->TickEditorWorldLevelInstances();
			}
			return true;
		});

	PreSaveHandle = FCoreUObjectDelegates::OnObjectPreSave.AddUObject(this, &UFuelMinimalEngine::SetupPreSaveFunctionality);

	// UEngine::InitializeObjectReferences loads the default physical material at boot. Here GetDefaultPhysMaterial loads
	// it on the first game thread call instead, but physics state creation also reads it on parallel game thread work,
	// where it can't be loaded, so it is loaded when the first physics scene is created, which precedes every body in it.
	// A reader elsewhere off the game thread that gets there first gets the getter's ensure and no material.
	if (!SetMockDefaultPhysMaterialIfMissing())
	{
		DefaultPhysMaterialPhysSceneInitHandle = FPhysicsDelegates::OnPhysSceneInit.AddWeakLambda(this, [this](FPhysScene*)
			{
				PreloadDefaultPhysMaterial();
			});
	}

	bIsInitialized = true;

	// FEngineLoop::Init sets this once the engine has started, and editor code gates real work on it:
	// UEditorEngine::Cleanse, which runs the collection a map load depends on, does nothing without it.
	// The host clears it again at shutdown.
	GIsRunning = true;
}

// Systems a normal editor sets up at boot and that saving needs, set up here on the first save that needs each.
// OnObjectPreSave rather than UPackage::PreSavePackageWithContextEvent: only UEditorEngine::SavePackage
// broadcasts the latter, and saves here don't all go through it. PreSave runs before any of the package is serialized.
void UFuelMinimalEngine::SetupPreSaveFunctionality(UObject* InObject, FObjectPreSaveContext InSaveContext)
{
	// FEngineLoop initializes virtualization at boot; here it waits for its first consumer. A payload pull creates it
	// through IVirtualizationSystem::Get, from any thread. Saving only asks it which payloads to filter if it already
	// exists (FEditorBulkData::SerializeToPackageTrailer), so a save would otherwise skip the project's filters.
	if (!bVirtualizationSetUpForSave)
	{
		bVirtualizationSetUpForSave = true;

		// Forced, as IVirtualizationSystem::Get does: a lazy-init setting would otherwise leave this save without filters.
		// Initialize checks again under its own lock, so a payload pull initializing it at the same time is fine.
		UE::Virtualization::Initialize(UE::Virtualization::EInitializationFlags::ForceInitialize);
	}

	// Saving level content or an actor Blueprint reads the world partition class descriptor registry (UWorld,
	// external actor and actor Blueprint GetAssetRegistryTags build actor descriptors - for a Blueprint, from its
	// actor CDO - which assert IsInitialized()). WorldPartitionEditor owns it: its StartupModule initializes it
	// unconditionally and its ShutdownModule tears it down after the exit purge. So this host loads that module rather
	// than initializing the registry itself - loading a partitioned map loads the module anyway, and a registry
	// already initialized here would trip its Initialize. Loading it costs ~190ms (mostly RegisterClasses), so it
	// waits for the first world or actor save, CDOs included.
	if (!bWorldPartitionEditorSetUpForSave && (InObject->IsA<UWorld>() || InObject->IsA<AActor>()))
	{
		bWorldPartitionEditorSetUpForSave = true;
		FModuleManager::LoadModuleChecked<IModuleInterface>(TEXT("WorldPartitionEditor"));
	}

	if (bVirtualizationSetUpForSave && bWorldPartitionEditorSetUpForSave)
	{
		FCoreUObjectDelegates::OnObjectPreSave.Remove(PreSaveHandle);
		PreSaveHandle.Reset();
	}
}

void UFuelMinimalEngine::PreloadDefaultPhysMaterial()
{
	// A physics scene built off the game thread can't load it, and loading is fatal while a package saves; the getter's
	// ensure reports a reader that gets there first
	if (!IsInGameThread() || UE::IsSavingPackage())
	{
		return;
	}

	const double StartSeconds = FPlatformTime::Seconds();
	const UPhysicalMaterial* DefaultPhysicalMaterial = GetDefaultPhysMaterial();
	if (!DefaultPhysicalMaterial)
	{
		return;
	}
	UE_LOGF(LogFuel, Log, "Default physical material %ls ready in %.2fms", *GetPathNameSafe(DefaultPhysicalMaterial), (FPlatformTime::Seconds() - StartSeconds) * 1000.0);
	RemoveDefaultPhysMaterialTrigger();
}

// A host with no engine content, such as an exported one outside a workspace, can't load the default. The getter would
// log an error and fall back to a transient material; this sets one up front instead, as the mock render material is.
bool UFuelMinimalEngine::SetMockDefaultPhysMaterialIfMissing()
{
	const double StartSeconds = FPlatformTime::Seconds();
	if (FPackageName::DoesPackageExist(DefaultPhysMaterialName.GetLongPackageName()))
	{
		return false;
	}

	UPhysicalMaterial* MockDefaultPhysMaterial = NewObject<UPhysicalMaterial>(GetTransientPackage(), FName("MockDefaultPhysMaterial"), RF_Transient);
	SetDefaultPhysMaterial(MockDefaultPhysMaterial);
	UE_LOGF(LogFuel, Display, "Default physical material %ls is not available; using %ls, which has the physical material defaults (%.2fms)",
		*DefaultPhysMaterialName.ToString(), *MockDefaultPhysMaterial->GetPathName(), (FPlatformTime::Seconds() - StartSeconds) * 1000.0);
	return true;
}

void UFuelMinimalEngine::RemoveDefaultPhysMaterialTrigger()
{
	FPhysicsDelegates::OnPhysSceneInit.Remove(DefaultPhysMaterialPhysSceneInitHandle);
	DefaultPhysMaterialPhysSceneInitHandle.Reset();
}

void UFuelMinimalEngine::TickEditorWorldLevelInstances()
{
	// The editor context's world rather than GWorld, as in PreExit: loading a map replaces the context's
	// world, and that is the one the level-instance tools place into. An uninitialized world has no
	// subsystems to look up.
	check(IsInGameThread());
	UWorld* ContextWorld = GetEditorWorldContext().World();
	if (!ContextWorld || !ContextWorld->IsInitialized())
	{
		return;
	}

	if (ULevelInstanceSubsystem* LevelInstanceSubsystem = ContextWorld->GetSubsystem<ULevelInstanceSubsystem>())
	{
		LevelInstanceSubsystem->Tick();
	}
}

void UFuelMinimalEngine::InitializeObjectReferencesForRendering()
{
	// The project's asset manager usually lives in a game module this host does not load, and a missing class is
	// fatal there. A plain one stands in, without the initial loading: the project's primary asset types name classes
	// from those same game modules. A native class exists only if its module is loaded, but a Blueprint one can be loaded.
	if (!AssetManager)
	{
		const bool bIsNativeClass = FPackageName::IsScriptPackage(AssetManagerClassName.GetLongPackageName());
		const UClass* AssetManagerClass = bIsNativeClass ? AssetManagerClassName.ResolveClass() : AssetManagerClassName.TryLoadClass<UAssetManager>();
		if (!AssetManagerClass)
		{
			UE_LOGF(LogFuel, Display, "Asset manager class %ls is not available; using UAssetManager", *AssetManagerClassName.ToString());
			AssetManager = NewObject<UAssetManager>(this);
		}
	}

	// UEditorEngine's override would initialize the editor subsystem collection a second time; Init already has.
	UEngine::InitializeObjectReferences();

	// That loads the default physical material along with the rest unless it can't load here (a bring-up mid-save); the
	// trigger stays bound until the material is loaded
	PreloadDefaultPhysMaterial();
}

void UFuelMinimalEngine::InitializeObjectReferencesWithoutAssetManager()
{
	check(!AssetManager);
	// UEngine::InitializeObjectReferences spawns no asset manager when no class is configured. A stand-in will not do,
	// even for the length of the call: loading the references starts game modules, and game code that finds an asset
	// manager expects the project's class.
	TGuardValue<FSoftClassPath> NoAssetManagerClass(AssetManagerClassName, FSoftClassPath());
	UEngine::InitializeObjectReferences();
}

void UFuelMinimalEngine::PreExit()
{
	// FEngineLoop::Exit flushes before GEngine->PreExit: PreExit shuts systems down, and in-flight loading afterwards
	// crashes. The host flushes again later for the rest of shutdown.
	FlushAsyncLoading();

	// FEngineLoop::Exit broadcasts this immediately before GEngine->PreExit whenever GIsEditor, which this host sets, and
	// editor-side listeners have teardown to run before the editor subsystems go away.
	if (GIsEditor)
	{
		FEditorDelegates::OnEditorPreExit.Broadcast();
	}

	// Collections report themselves initialized until their Deinitialize finishes, and teardown code may still look
	// subsystems up; nothing should be created on demand from here on.
	bSubsystemsShuttingDown = true;

	FTSTicker::GetCoreTicker().RemoveTicker(LevelInstanceTickHandle);
	LevelInstanceTickHandle.Reset();

	FCoreUObjectDelegates::OnObjectPreSave.Remove(PreSaveHandle);
	PreSaveHandle.Reset();

	RemoveDefaultPhysMaterialTrigger();

	// First, exactly as UEngine::PreExit opens: anything registered for engine teardown has to run
	// before the subsystem collections go away.
	FCoreDelegates::OnEnginePreExit.Broadcast();

	// Tear down any Fuel play worlds that were not explicitly destroyed before cleaning the editor world.
	PlayWorlds.Shutdown();

	// Clean the editor world before the exit purge frees it - the same thing UEditorEngine::PreExit
	// does here. Located by context type rather than through GWorld, because a consumer may have
	// pointed GWorld at a map it loaded, and cleaning that one would leave ours untouched.
	//
	// Deliberately does NOT destroy the context or clear GWorld. The stock engine leaves both standing
	// through module shutdown - FEngineLoop::Exit never nulls GEngine or GEditor either - and modules
	// unloading after this still test GEditor and reach for the editor world context, so removing it
	// while the globals still advertise an editor is worse than leaving it to the purge.
	for (const FWorldContext& Context : GetWorldContexts())
	{
		if (Context.WorldType == EWorldType::Editor)
		{
			if (UWorld* EditorWorldToClean = Context.World())
			{
				EditorWorldToClean->ClearWorldComponents();
				// Init builds it with bInSkipInitWorld and nothing here initializes it; CleanupWorld
				// warns when called on a world that never had InitWorld.
				if (EditorWorldToClean->IsInitialized())
				{
					EditorWorldToClean->CleanupWorld();
				}
			}
			break;
		}
	}

	// Both collections, mirroring what UEditorEngine::PreExit and UEngine::PreExit each tear down.
	// Neither Super runs here, so skipping either leaves it registered in the subsystem module's
	// global list after this engine is gone.
	EditorSubsystemCollection.Deinitialize();
	EngineSubsystemCollection.Deinitialize();

	// Last, after every listener and subsystem above that may still reach the providers. UEditorEngine::PreExit
	// unregisters them earlier, before Super::PreExit broadcasts OnEnginePreExit.
	UE::Editor::UnregisterEditorProviders();
}

void UFuelMinimalEngine::Tick(const FEngineTickContext& TickContext)
{
}

void UFuelMinimalEngine::DestroyWorldContextByHandle(const FName ContextHandle)
{
	// Deliberately does not broadcast WorldContextDestroyedEvent: it is a UEngine-private DECLARE_EVENT,
	// and this helper only removes a partially-initialized context that never received a UWorld (matching
	// UEditorEngine::EndPlayMap's direct WorldList.RemoveAt).
	for (int32 Index = 0; Index < WorldList.Num(); ++Index)
	{
		if (WorldList[Index].ContextHandle == ContextHandle)
		{
			WorldList[Index].SetCurrentWorld(nullptr);
			WorldList.RemoveAt(Index);
			break;
		}
	}
}

UEngineSubsystem* UFuelMinimalEngine::HandleMissingEngineSubsystem(UClass* SubsystemClass) const
{
	return CreateSubsystemOnDemand(SubsystemClass, EngineSubsystemCollection);
}

UEditorSubsystem* UFuelMinimalEngine::HandleMissingEditorSubsystem(UClass* SubsystemClass) const
{
	return CreateSubsystemOnDemand(SubsystemClass, EditorSubsystemCollection);
}

template <typename TBaseSubsystem>
TBaseSubsystem* UFuelMinimalEngine::CreateSubsystemOnDemand(UClass* SubsystemClass, const FObjectSubsystemCollection<TBaseSubsystem>& Collection) const
{
	// Lookups come from any thread, from inside ForEachSubsystem, and from other subsystems' Initialize while the
	// collection is populating. Creation touches the global collection list (game thread only) and adds to the subsystem
	// map ForEachSubsystem walks. During population the lookup has already tripped GetSubsystemInternal's re-entrancy
	// ensure, and creating from inside another subsystem's Initialize is untested ground. Refuse at those points and let
	// a later lookup from a safe point create it. Checked first, before anything else is read.
	if (!IsInGameThread() || bSubsystemsShuttingDown || !Collection.IsInitialized() || Collection.IsIteratingSubsystems() || Collection.IsPopulating())
	{
		return nullptr;
	}

	// Activation asks ShouldCreateSubsystem before the collection counts as populating, and that may look the class up
	// again; activating it again from there would recurse. Other classes, and other collections, are fine.
	if (ClassesBeingCreatedOnDemand.Contains(SubsystemClass))
	{
		return nullptr;
	}

	// Collections never instantiate abstract or non-authoritative classes
	if (!SubsystemClass || SubsystemClass->HasAnyClassFlags(CLASS_Abstract) || SubsystemClass->GetAuthoritativeClass() != SubsystemClass)
	{
		return nullptr;
	}

	// A class that doesn't opt in may need its module's startup, so start that module: the collections then create the
	// subsystem, as they do for every module that starts
	if (!SubsystemClass->GetDefaultObject<USubsystem>()->SupportsCreationOnDemand())
	{
		if (!UE::Fuel::ClassUseModules::StartModuleForClass(SubsystemClass, TEXT("subsystem")))
		{
			return nullptr;
		}
		ClassesBeingCreatedOnDemand.Push(SubsystemClass);
		TBaseSubsystem* Subsystem = Collection.template GetSubsystem<TBaseSubsystem>(SubsystemClass);
		ClassesBeingCreatedOnDemand.Pop();
		return Subsystem;
	}

	// ActivateExternalSubsystem adds to every collection of the class's base type; the engine's own collection is the
	// only one of each type in this host, so the checks above cover everything it changes. A class whose
	// ShouldCreateSubsystem declines is asked again on its next lookup.
	// Once the post-init broadcast has started, an OnPostEngineInit binding the subsystem's Initialize adds would run only
	// after the caller has used the subsystem, if at all, so run it now. Bindings already waiting aren't this creation's to run.
	FSimpleMulticastDelegate BoundBefore;
	if (bPostEngineInitBroadcastStarted)
	{
		BoundBefore = MoveTemp(FCoreDelegates::GetOnPostEngineInit());
	}
	ClassesBeingCreatedOnDemand.Push(SubsystemClass);
	FSubsystemCollectionBase::ActivateExternalSubsystem(SubsystemClass);
	ClassesBeingCreatedOnDemand.Pop();
	if (bPostEngineInitBroadcastStarted)
	{
		// Including what those bindings bind, as the broadcast would, and bounded the same way
		constexpr int32 MaxRounds = 64;
		int32 Round = 0;
		FSimpleMulticastDelegate BoundByCreation = MoveTemp(FCoreDelegates::GetOnPostEngineInit());
		for (; BoundByCreation.IsBound(); BoundByCreation = MoveTemp(FCoreDelegates::GetOnPostEngineInit()))
		{
			if (!ensureMsgf(Round++ < MaxRounds, TEXT("OnPostEngineInit bindings made by %s's creation kept binding more; leaving the rest for the next broadcast"), *SubsystemClass->GetName()))
			{
				break;
			}
			BoundByCreation.Broadcast();
		}
		FCoreDelegates::GetOnPostEngineInit() = MoveTemp(BoundBefore);
		// Past the bound, what is still pending runs with the bindings that were waiting, rather than not at all
		if (BoundByCreation.IsBound())
		{
			FCoreDelegates::GetOnPostEngineInit().AddLambda([Pending = MakeShared<FSimpleMulticastDelegate>(MoveTemp(BoundByCreation))]()
			{
				Pending->Broadcast();
			});
		}
	}
	TBaseSubsystem* Subsystem = Collection.template GetSubsystem<TBaseSubsystem>(SubsystemClass);
	if (Subsystem)
	{
		UE_LOGF(LogFuel, Display, "Created subsystem %ls on first request (its owning module was not started)", *SubsystemClass->GetName());
	}
	return Subsystem;
}
