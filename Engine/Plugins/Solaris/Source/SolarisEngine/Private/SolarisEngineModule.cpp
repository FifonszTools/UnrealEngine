// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SolarisGameFeatureObserver.h"

#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/Engine.h"
#include "Engine/LatentActionManager.h"
#include "Engine/World.h"
#include "GameFeaturesSubsystem.h"
#include "GameFramework/Actor.h"
#include "ISolarisModule.h"
#include "IVerseNativeModule.h"
#include "Misc/CoreDelegates.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Net/NetPushModelHelpers.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "IBPVerseEngineHooks.h"
#include "ISolarisEngineHooks.h"
#include "VerseActorContentScopes.h"

#if WITH_EDITOR
#include "Engine/Blueprint.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(SolarisGameFeatureObserver)

void USolarisGameFeatureObserver::OnGameFeaturePreMounting(const FString& PluginName, const FGameFeaturePluginIdentifier& PluginIdentifier, FGameFeaturePreMountingContext& Context)
{
	ISolarisModule::Get().NotifyGameFeaturePluginPreMounting(PluginName);
}

void USolarisGameFeatureObserver::OnGameFeaturePostMounting(const FString& PluginName, const FGameFeaturePluginIdentifier& PluginIdentifier, FGameFeaturePostMountingContext& Context)
{
	ISolarisModule::Get().NotifyGameFeaturePluginPostMounting(PluginName);
}

void USolarisGameFeatureObserver::OnGameFeatureRegistering(const UGameFeatureData* GameFeatureData, const FString& PluginName, const FString& PluginURL)
{
	ISolarisModule::Get().NotifyGameFeaturePluginRegistering(PluginName);
}

void USolarisGameFeatureObserver::OnGameFeatureUnregistering(const UGameFeatureData* GameFeatureData, const FString& PluginName, const FString& PluginURL)
{
	ISolarisModule::Get().NotifyGameFeaturePluginUnregistering(PluginName);
}

void USolarisVniGameFeatureObserver::OnGameFeaturePreMounting(const FString& PluginName, const FGameFeaturePluginIdentifier& PluginIdentifier, FGameFeaturePreMountingContext& Context)
{
	IVerseNativeModule::Get().DeferVniPackageBuilds(FName(*PluginName));
}

void USolarisVniGameFeatureObserver::OnGameFeatureRegistering(const UGameFeatureData* GameFeatureData, const FString& PluginName, const FString& PluginURL)
{
	IVerseNativeModule::Get().ReleaseVniPackageBuilds(FName(*PluginName));
}

namespace Verse
{
namespace
{
	class FEngineHooks final : public BPVerseInterop::IBPVerseEngineHooks, public ISolarisEngineHooks
	{
	public:
		void Startup()
		{
			ActorContentScopes::Startup();

			TickStartHandle = FWorldDelegates::OnWorldTickStart.AddLambda([this](UWorld* World, ELevelTick, float)
			{
				TickingWorld = World;
			});
			TickEndHandle = FWorldDelegates::OnWorldTickEnd.AddLambda([this](UWorld*, ELevelTick, float)
			{
				TickingWorld = nullptr;
			});
			CleanupHandle = FWorldDelegates::OnWorldCleanup.AddLambda([this](UWorld* World, bool, bool)
			{
				if (TickingWorld == World)
				{
					TickingWorld = nullptr;
				}
			});
		}

		void Shutdown()
		{
			FWorldDelegates::OnWorldTickStart.Remove(TickStartHandle);
			FWorldDelegates::OnWorldTickEnd.Remove(TickEndHandle);
			FWorldDelegates::OnWorldCleanup.Remove(CleanupHandle);
			TickingWorld = nullptr;

			ActorContentScopes::Shutdown();
		}

		virtual UScriptStruct* GetLatentActionInfoStruct() const override
		{
			return FLatentActionInfo::StaticStruct();
		}

		virtual void WriteLatentActionInfo(void* Destination, int32 Linkage, int32 UUID, const TCHAR* ExecutionFunction, UObject* CallbackTarget) const override
		{
			*static_cast<FLatentActionInfo*>(Destination) = FLatentActionInfo(Linkage, UUID, ExecutionFunction, CallbackTarget);
		}

		virtual UObject* GetWorldFromContextObject(const UObject* WorldContextObject) const override
		{
			return GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull) : nullptr;
		}

		virtual int32 GetNumLatentActionsForObject(UObject* World, UObject* Object) const override
		{
			return CastChecked<UWorld>(World)->GetLatentActionManager().GetNumActionsForObject(Object);
		}

		virtual void RemoveLatentActionsForObject(UObject* World, UObject* Object) const override
		{
			CastChecked<UWorld>(World)->GetLatentActionManager().RemoveActionsForObject(Object);
		}

		virtual void PopulateReplicatedPropertyPlan(const UClass& Owner, const FProperty& Property, UFunction*& OutFlushNetDormancy, UFunction*& OutMarkPropertyDirty, UFunction*& OutRepNotify) const override
		{
			if (Owner.IsChildOf<AActor>())
			{
				OutFlushNetDormancy = AActor::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(AActor, FlushNetDormancy));
			}
			OutMarkPropertyDirty = UNetPushModelHelpers::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UNetPushModelHelpers, MarkPropertyDirty));
			if (Owner.GetClass()->IsChildOf(UBlueprintGeneratedClass::StaticClass()) && Property.GetRepNotifyFunc() != NAME_None)
			{
				UFunction* Candidate = Owner.FindFunctionByName(Property.GetRepNotifyFunc());
				OutRepNotify = Candidate && Candidate->NumParms == 0 ? Candidate : nullptr;
			}
		}

		virtual UObject* ResolveScopeOwner(UObject* Object) override
		{
			return ActorContentScopes::ResolveScopeOwner(Object);
		}

		virtual const TSharedRef<verse::FContentScope>* FindScopeForObject(UObject* Object) override
		{
			return ActorContentScopes::FindScopeForObject(Object);
		}

		virtual const TSharedRef<verse::FContentScope>* FindWorldScope(UWorld* World) override
		{
			return ActorContentScopes::FindWorldScope(World);
		}

		virtual UWorld* GetFallbackWorld() const override
		{
			// Outside a tick the global world still names the right one: play-in-editor switches it before BeginPlay.
			return TickingWorld ? TickingWorld : GWorld.GetReference();
		}

		virtual void GetPluginsToCook(TSet<FString>& OutPlugins) const override
		{
			UGameFeaturesSubsystem::GetPluginsToCook(OutPlugins);
		}

#if WITH_EDITOR
		virtual int32 GetBlueprintStatus(const UClass& Class) const override
		{
			const UBlueprint* Blueprint = Cast<UBlueprint>(Class.ClassGeneratedBy);
			return Blueprint ? static_cast<int32>(Blueprint->Status) : -1;
		}
#endif

	private:
		UWorld* TickingWorld = nullptr;
		FDelegateHandle TickStartHandle;
		FDelegateHandle TickEndHandle;
		FDelegateHandle CleanupHandle;
	};
}
}

class FSolarisEngineModule final : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		EngineHooks.Startup();
		Verse::BPVerseInterop::IBPVerseEngineHooks::Register(EngineHooks);
		Verse::ISolarisEngineHooks::Register(EngineHooks);

		UGameFeaturesSubsystem::OnGameFeaturePolicyPreInit.AddRaw(this, &FSolarisEngineModule::OnGameFeaturePolicyPreInit);
		FCoreDelegates::GetOnPostEngineInit().AddRaw(this, &FSolarisEngineModule::OnPostEngineInit);
		FCoreDelegates::OnEnginePreExit.AddRaw(this, &FSolarisEngineModule::OnEnginePreExit);
	}

	virtual void ShutdownModule() override
	{
		UGameFeaturesSubsystem::OnGameFeaturePolicyPreInit.RemoveAll(this);
		FCoreDelegates::GetOnPostEngineInit().RemoveAll(this);
		FCoreDelegates::OnEnginePreExit.RemoveAll(this);

		// Terminating the scopes frees tasks, which may still remove their latent actions through the hooks.
		EngineHooks.Shutdown();
		Verse::ISolarisEngineHooks::Unregister(EngineHooks);
		Verse::BPVerseInterop::IBPVerseEngineHooks::Unregister(EngineHooks);
	}

private:
	void OnGameFeaturePolicyPreInit()
	{
		VniObserver = TStrongObjectPtr<USolarisVniGameFeatureObserver>(NewObject<USolarisVniGameFeatureObserver>());
		UGameFeaturesSubsystem::Get().AddObserver(VniObserver.Get(), UGameFeaturesSubsystem::EObserverPluginStateUpdateMode::CurrentAndFuture);
	}

	void OnEnginePreExit()
	{
		if (VniObserver.IsValid())
		{
			UGameFeaturesSubsystem::Get().RemoveObserver(VniObserver.Get());
		}
		VniObserver.Reset();
	}

	void OnPostEngineInit()
	{
		checkf(!Observer, TEXT("Trying to initialize Game Feature Plugin Observer multiple times."));
		Observer = NewObject<USolarisGameFeatureObserver>();
		Observer->AddToRoot();
		UGameFeaturesSubsystem::Get().AddObserver(Observer, UGameFeaturesSubsystem::EObserverPluginStateUpdateMode::CurrentAndFuture);
	}

	Verse::FEngineHooks EngineHooks;
	TStrongObjectPtr<USolarisVniGameFeatureObserver> VniObserver;
	USolarisGameFeatureObserver* Observer = nullptr;
};

IMPLEMENT_MODULE(FSolarisEngineModule, SolarisEngine)
