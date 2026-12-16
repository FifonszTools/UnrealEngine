// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EdGraphUtilities.h"
#include "K2Node_ExecuteSubsonicEvent.h"
#include "K2Node_ExecuteSubsonicEventCustomization.h"
#include "K2Node_SetSubsonicExecutorParameters.h"
#include "K2Node_SetSubsonicExecutorParametersCustomization.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "SoundContainerEditorHooks.h"
#include "StandardActions/SubsonicAction_ControlBusMix.h"
#include "StandardActions/SubsonicAction_GeneratorSource.h"
#include "SubsonicActionEventViewCustomization.h"
#include "StructUtils/InstancedStruct.h"
#include "SubsonicAudioHandleCustomization.h"
#include "SubsonicBindingUtils.h"
#include "SubsonicControlBusMixActionEventViewCustomization.h"
#include "SubsonicDataStoreHandle.h"
#include "SubsonicEventCollection.h"
#include "SubsonicEventCollectionViews.h"
#include "SubsonicGeneratorSourceContextCustomization.h"
#include "SubsonicGeneratorSourceParameterStore.h"
#include "SubsonicGeneratorSourceParameterStoreCustomization.h"
#include "SubsonicGraphPanelPinFactory.h"
#include "SubsonicModifierActionCustomization.h"
#include "SubsonicParameterStore.h"
#include "SubsonicParameterStoreCustomization.h"
#include "SubsonicPlayActionEventViewCustomization.h"
#include "SubsonicSlateStyle.h"
#include "SubsonicSoundContainer.h"
#include "SubsonicSoundContainerPreview.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"


#define LOCTEXT_NAMESPACE "SubsonicEditor"

namespace UE::Subsonic::Editor
{
	namespace SubsonicEditorModulePrivate
	{
		// Play Sound's context, whose type is private to SubsonicEngine.
		const FName ActiveSoundPlayContextName = "ActiveSoundPlayContext";

		const UScriptStruct* FindActiveSoundPlayStruct()
		{
			return FindObject<UScriptStruct>(nullptr, TEXT("/Script/SubsonicEngine.SubsonicEventAction_ActiveSoundPlay"));
		}
	} // namespace SubsonicEditorModulePrivate

	class FModule : public IModuleInterface
	{
		struct ICollectionViewEntryBase { virtual ~ICollectionViewEntryBase() = default; };
		using FViewEntryPtr = TUniquePtr<ICollectionViewEntryBase>;

		template <typename TViewClass, typename TCustomizationClass>
		class FCollectionViewEntry : public ICollectionViewEntryBase
		{
			FName ClassName;

			FCollectionViewEntry(FPropertyEditorModule& PropertyModule)
			{
				UClass* ViewClass = TViewClass::StaticClass();
				check(ViewClass);
				ClassName = ViewClass->GetFName();
				PropertyModule.RegisterCustomClassLayout(
					ClassName,
					FOnGetDetailCustomizationInstance::CreateLambda([]() { return MakeShared<TCustomizationClass>(); }));
			}

		public:
			~FCollectionViewEntry()
			{
				if (FPropertyEditorModule* PropertyModule = FModuleManager::GetModulePtr<FPropertyEditorModule>("PropertyEditor"))
				{
					PropertyModule->UnregisterCustomClassLayout(ClassName);
				}
			}

			static FViewEntryPtr Register(FPropertyEditorModule& PropertyModule)
			{
				return FViewEntryPtr(new FCollectionViewEntry<TViewClass, TCustomizationClass>(PropertyModule));
			}
		};

		TArray<FViewEntryPtr> CollectionViewEntries;

	public:
		virtual void StartupModule() override
		{
			FPropertyEditorModule& PropertyModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");

			// Register Custom Collection Class Views
			CollectionViewEntries.Add(FCollectionViewEntry<USubsonicEventTreeDetailsView, FEventTreeSelectionDetailCustomization>::Register(PropertyModule));
			CollectionViewEntries.Add(FCollectionViewEntry<USubsonicCollectionVariablesView, FCollectionVariablesDetailCustomization>::Register(PropertyModule));
			CollectionViewEntries.Add(FCollectionViewEntry<USubsonicAudioObjectDetailsView, FAudioObjectDetailCustomization>::Register(PropertyModule));

			// Register Property Type Customizations
			PropertyModule.RegisterCustomPropertyTypeLayout(
				FSubsonicParameterStore::StaticStruct()->GetFName(),
				FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FSubsonicParameterStoreCustomization::MakeInstance));

			PropertyModule.RegisterCustomPropertyTypeLayout(
				FGeneratorSourceContext::StaticStruct()->GetFName(),
				FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FGeneratorSourceContextCustomization::MakeInstance));

			PropertyModule.RegisterCustomPropertyTypeLayout(
				FGeneratorSourcePlayContext::StaticStruct()->GetFName(),
				FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FGeneratorSourceContextCustomization::MakeInstance));
			PropertyModule.RegisterCustomPropertyTypeLayout(
				SubsonicEditorModulePrivate::ActiveSoundPlayContextName,
				FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FGeneratorSourceContextCustomization::MakeInstance));

			PropertyModule.RegisterCustomPropertyTypeLayout(
				FGeneratorSourceParameterStore::StaticStruct()->GetFName(),
				FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FSubsonicGeneratorSourceParameterStoreCustomization::MakeInstance));


			RegisterModifierActionCustomizations(PropertyModule);
			RegisterAudioHandleCustomizations(PropertyModule);

			PropertyModule.RegisterCustomClassLayout(
				UK2Node_ExecuteSubsonicEvent::StaticClass()->GetFName(),
				FOnGetDetailCustomizationInstance::CreateStatic(&FK2Node_ExecuteSubsonicEventCustomization::MakeInstance));

			PropertyModule.RegisterCustomClassLayout(
				UK2Node_SetSubsonicExecutorParameters::StaticClass()->GetFName(),
				FOnGetDetailCustomizationInstance::CreateStatic(&FK2Node_SetSubsonicExecutorParametersCustomization::MakeInstance));

			// Register the pin factory that swaps in the Event-name dropdown
			// for UK2Node_ExecuteSubsonicEvent's Event pin when the bound
			// Collection is resolved.
			PinFactory = MakeShared<FSubsonicGraphPanelPinFactory>();
			FEdGraphUtilities::RegisterVisualPinFactory(PinFactory);

			StyleSet = MakeShared<FSlateStyle>();

			// The sound container editors play a lane's wave through the subsystem's preview, and read the rules of the
			// containers the actions hold from their consumers.
			SoundContainerPreview = MakeShared<FSubsystemSoundContainerPreview>();
			UE::SoundContainer::Editor::RegisterPreview(SoundContainerPreview.ToSharedRef());
			RegisterSoundContainerRules();

			FSubsonicActionEventViewRegistry::Get().Register(
				*FSubsonicEventAction_GeneratorSourcePlay::StaticStruct(),
				FOnMakeActionEventViewCustomization::CreateStatic(&FPlayActionEventViewCustomization::MakeInstance));

			// Play Sound plays from a sound container too, and its card is Play Source's. Its type is private to
			// SubsonicEngine, so it is found by name.
			if (const UScriptStruct* ActiveSoundPlay = SubsonicEditorModulePrivate::FindActiveSoundPlayStruct(); ensure(ActiveSoundPlay))
			{
				FSubsonicActionEventViewRegistry::Get().Register(*ActiveSoundPlay, FOnMakeActionEventViewCustomization::CreateStatic(&FPlayActionEventViewCustomization::MakeInstance));
			}
			FSubsonicActionEventViewRegistry::Get().Register(
				*FSubsonicEventAction_ControlBusMixActivate::StaticStruct(),
				FOnMakeActionEventViewCustomization::CreateStatic(&FControlBusMixActionEventViewCustomization::MakeActivateInstance));
			FSubsonicActionEventViewRegistry::Get().Register(
				*FSubsonicEventAction_ControlBusMixDeactivate::StaticStruct(),
				FOnMakeActionEventViewCustomization::CreateStatic(&FControlBusMixActionEventViewCustomization::MakeDeactivateInstance));
		}

		virtual void ShutdownModule() override
		{
			if (FModuleManager::Get().IsModuleLoaded("PropertyEditor") && UObjectInitialized() && !IsEngineExitRequested())
			{
				FPropertyEditorModule& PropertyModule = FModuleManager::GetModuleChecked<FPropertyEditorModule>("PropertyEditor");
				PropertyModule.UnregisterCustomPropertyTypeLayout(
					FSubsonicParameterStore::StaticStruct()->GetFName());
				PropertyModule.UnregisterCustomPropertyTypeLayout(
					FGeneratorSourceContext::StaticStruct()->GetFName());
				PropertyModule.UnregisterCustomPropertyTypeLayout(
					FGeneratorSourcePlayContext::StaticStruct()->GetFName());
				PropertyModule.UnregisterCustomPropertyTypeLayout(
					SubsonicEditorModulePrivate::ActiveSoundPlayContextName);
				PropertyModule.UnregisterCustomPropertyTypeLayout(
					FGeneratorSourceParameterStore::StaticStruct()->GetFName());
				for (const FName& ModifierActionType : ModifierActionCustomizationTypes)
				{
					PropertyModule.UnregisterCustomPropertyTypeLayout(ModifierActionType);
				}
				ModifierActionCustomizationTypes.Reset();
				for (const FName& HandleType : AudioHandleCustomizationTypes)
				{
					PropertyModule.UnregisterCustomPropertyTypeLayout(HandleType);
				}
				AudioHandleCustomizationTypes.Reset();
				PropertyModule.UnregisterCustomClassLayout(
					UK2Node_ExecuteSubsonicEvent::StaticClass()->GetFName());
				PropertyModule.UnregisterCustomClassLayout(
					UK2Node_SetSubsonicExecutorParameters::StaticClass()->GetFName());

				FSubsonicActionEventViewRegistry::Get().Unregister(*FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
				if (const UScriptStruct* ActiveSoundPlay = SubsonicEditorModulePrivate::FindActiveSoundPlayStruct())
				{
					FSubsonicActionEventViewRegistry::Get().Unregister(*ActiveSoundPlay);
				}
				FSubsonicActionEventViewRegistry::Get().Unregister(*FSubsonicEventAction_ControlBusMixActivate::StaticStruct());
				FSubsonicActionEventViewRegistry::Get().Unregister(*FSubsonicEventAction_ControlBusMixDeactivate::StaticStruct());
			}

			if (PinFactory.IsValid())
			{
				FEdGraphUtilities::UnregisterVisualPinFactory(PinFactory);
				PinFactory.Reset();
			}

			CollectionViewEntries.Reset();

			// Open details views drop the customizations this module made, now that none is registered, before its code unloads.
			FPropertyEditorModule* PropertyModule = FModuleManager::GetModulePtr<FPropertyEditorModule>("PropertyEditor");
			if (PropertyModule && UObjectInitialized() && !IsEngineExitRequested())
			{
				PropertyModule->NotifyCustomizationModuleChanged();
			}

			// If UObjects are shut down or the engine is exiting, then the registrations are left alone, since the action types
			// may be gone, and the registry goes away with the SoundContainerEditor module anyway.
			if (UObjectInitialized() && !IsEngineExitRequested())
			{
				for (const FSoundContainerRulesRegistration& Registration : SoundContainerRulesRegistrations)
				{
					const UStruct* HolderStruct = Registration.HolderStruct.Get();
					if (HolderStruct && Registration.Rules)
					{
						UE::SoundContainer::Editor::UnregisterRules(*HolderStruct, Registration.ContainerPath, *Registration.Rules);
					}
				}
			}
			SoundContainerRulesRegistrations.Reset();

			if (SoundContainerPreview.IsValid())
			{
				UE::SoundContainer::Editor::UnregisterPreview(SoundContainerPreview.ToSharedRef());
				SoundContainerPreview.Reset();
			}

			StyleSet.Reset();
		}

	private:
		void RegisterModifierActionCustomizations(FPropertyEditorModule& PropertyModule)
		{
			static const FName ShowOnlyInnerPropertiesName(TEXT("ShowOnlyInnerProperties"));

			const UScriptStruct* ActionBaseStruct = UE::Subsonic::Core::FSubsonicEventActionBase::StaticStruct();
			if (!ActionBaseStruct)
			{
				return;
			}

			for (TObjectIterator<UScriptStruct> StructIt; StructIt; ++StructIt)
			{
				UScriptStruct* CandidateStruct = *StructIt;
				if (CandidateStruct == ActionBaseStruct || !CandidateStruct->IsChildOf(ActionBaseStruct))
				{
					continue;
				}

				bool bWrapsModifier = false;
				for (TFieldIterator<FProperty> PropIt(CandidateStruct); PropIt; ++PropIt)
				{
					if (PropIt->IsA<FStructProperty>() && PropIt->HasMetaData(ShowOnlyInnerPropertiesName))
					{
						bWrapsModifier = true;
						break;
					}
				}

				if (bWrapsModifier)
				{
					const FName StructName = CandidateStruct->GetFName();
					PropertyModule.RegisterCustomPropertyTypeLayout(
						StructName,
						FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FSubsonicModifierActionCustomization::MakeInstance));
					ModifierActionCustomizationTypes.Add(StructName);
				}
			}
		}

		// A property customization matches its struct exactly, so each handle type gets its own registration. A handle type
		// declared by a module that loads after this one keeps the default row.
		void RegisterAudioHandleCustomizations(FPropertyEditorModule& PropertyModule)
		{
			for (TObjectIterator<UScriptStruct> StructIt; StructIt; ++StructIt)
			{
				if (Core::DataStoreNames::IsAudioHandleType(*StructIt))
				{
					const FName StructName = StructIt->GetFName();
					PropertyModule.RegisterCustomPropertyTypeLayout(
						StructName,
						FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FSubsonicAudioHandleCustomization::MakeInstance));
					AudioHandleCustomizationTypes.Add(StructName);
				}
			}
		}

		// Registers Rules with the sound container editors for the container at ContainerPath from HolderStruct, and keeps the
		// registration to undo at shutdown.
		void AddSoundContainerRules(const UStruct& HolderStruct, const FName ContainerPath, const FSoundContainerRules& Rules)
		{
			UE::SoundContainer::Editor::RegisterRules(HolderStruct, ContainerPath, Rules);
			SoundContainerRulesRegistrations.Add({ .HolderStruct = &HolderStruct, .ContainerPath = ContainerPath, .Rules = &Rules });
		}

		// Registers with the sound container editors the rules of the container each action type holds that registered a
		// consumer of its own (see SoundContainer::FindConsumer), so a container inside an action plays under its action's
		// rules there too. A type that derives from one inherits its registration.
		void RegisterSoundContainerRules()
		{
			const UScriptStruct* ActionBaseStruct = Core::FSubsonicEventActionBase::StaticStruct();
			for (TObjectIterator<UScriptStruct> StructIt; StructIt; ++StructIt)
			{
				const UScriptStruct* ActionStruct = *StructIt;
				if (ActionStruct == ActionBaseStruct || !ActionStruct->IsChildOf(ActionBaseStruct))
				{
					continue;
				}

				const FSoundContainerConsumer* Consumer = SoundContainer::FindConsumer(*ActionStruct);
				const UScriptStruct* SuperStruct = Cast<UScriptStruct>(ActionStruct->GetSuperStruct());
				const bool bIsOwnRegistration = Consumer && Consumer->Rules && (!SuperStruct || SoundContainer::FindConsumer(*SuperStruct) != Consumer);
				if (!bIsOwnRegistration)
				{
					continue;
				}

				AddSoundContainerRules(*ActionStruct, Consumer->ContainerPath, *Consumer->Rules);

				// The UStruct that declares the container registers too, under the container's name, since an Inspector asks
				// each UStruct around a container for the path from it, and an instanced struct between the container and the
				// action, as the action's kind is, ends that walk outward. The path resolves on a new action, which holds the
				// container kind.
				TInstancedStruct<Core::FSubsonicEventActionBase> NewAction;
				NewAction.InitializeAsScriptStruct(ActionStruct);
				const Core::BindingUtils::FResolvedActionProperty Resolved = Core::BindingUtils::ResolvePropertyByPath(NewAction.GetMemory(), ActionStruct, Consumer->ContainerPath);
				const UStruct* OwnerStruct = Resolved.Property ? Resolved.Property->GetOwnerStruct() : nullptr;
				if (OwnerStruct && !ActionStruct->IsChildOf(OwnerStruct))
				{
					AddSoundContainerRules(*OwnerStruct, Resolved.Property->GetFName(), *Consumer->Rules);
				}
			}
		}

		TArray<FName> ModifierActionCustomizationTypes;
		TArray<FName> AudioHandleCustomizationTypes;
		TSharedPtr<FSlateStyleSet> StyleSet;
		TSharedPtr<FSubsystemSoundContainerPreview> SoundContainerPreview;

		// A registration RegisterSoundContainerRules made: the action type or the UStruct that declares its container, the
		// path from it to the container, and its consumer's rules.
		struct FSoundContainerRulesRegistration
		{
			TWeakObjectPtr<const UStruct> HolderStruct;
			FName ContainerPath;
			const FSoundContainerRules* Rules = nullptr;
		};
		TArray<FSoundContainerRulesRegistration> SoundContainerRulesRegistrations;
		TSharedPtr<FGraphPanelPinFactory> PinFactory;
	};
} // namespace UE::Subsonic::Editor

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(UE::Subsonic::Editor::FModule, SubsonicEditor);
