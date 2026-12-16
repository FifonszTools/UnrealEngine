// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CQTest.h"
#include "DetailWidgetRow.h"
#include "IDetailChildrenBuilder.h"
#include "IDetailTreeNode.h"
#include "IPropertyRowGenerator.h"
#include "IPropertyTypeCustomization.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "Sound/SoundWave.h"
#include "SoundContainerEditorHooks.h"
#include "SoundContainerEditSource.h"
#include "StandardActions/SubsonicAction_GeneratorSource.h"
#include "SubsonicSoundContainer.h"
#include "UObject/Package.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"


namespace UE::Subsonic::Editor::Test
{
	namespace SoundContainerRulesTestPrivate
	{
		// Play Sound's type is private to SubsonicEngine; tests reach it by name.
		const UScriptStruct* FindPlaySoundStruct()
		{
			return FindObject<UScriptStruct>(nullptr, TEXT("/Script/SubsonicEngine.SubsonicEventAction_ActiveSoundPlay"));
		}

		// Lays a UStruct out as its name and a row per member, as a panel with no customization of it does, so the container
		// inside it gets a row of its own. If CapturedHandle is set, then the row keeps its handle there and builds no rows of
		// its own, as a test needs none of the container's widgets.
		class FPlainLayout final : public IPropertyTypeCustomization
		{
		public:
			explicit FPlainLayout(const TSharedPtr<TSharedPtr<IPropertyHandle>>& InCapturedHandle = nullptr)
				: CapturedHandle(InCapturedHandle)
			{
			}

			virtual void CustomizeHeader(TSharedRef<IPropertyHandle> PropertyHandle, FDetailWidgetRow& HeaderRow, IPropertyTypeCustomizationUtils& Utils) override
			{
				if (CapturedHandle.IsValid())
				{
					*CapturedHandle = PropertyHandle;
				}
				HeaderRow.NameContent()
				[
					PropertyHandle->CreatePropertyNameWidget()
				];
			}

			virtual void CustomizeChildren(TSharedRef<IPropertyHandle> PropertyHandle, IDetailChildrenBuilder& ChildBuilder, IPropertyTypeCustomizationUtils& Utils) override
			{
				if (CapturedHandle.IsValid())
				{
					return;
				}

				uint32 NumChildren = 0;
				PropertyHandle->GetNumChildren(NumChildren);
				for (uint32 ChildIndex = 0; ChildIndex < NumChildren; ++ChildIndex)
				{
					if (const TSharedPtr<IPropertyHandle> ChildHandle = PropertyHandle->GetChildHandle(ChildIndex))
					{
						ChildBuilder.AddProperty(ChildHandle.ToSharedRef());
					}
				}
			}

		private:
			TSharedPtr<TSharedPtr<IPropertyHandle>> CapturedHandle;
		};

		// The rules a details panel's edit source finds for the container a new action of ActionStruct holds, shown as the
		// panel shows the action, with the action's context laid out plainly. Null when the panel shows no container.
		const FSoundContainerRules* FindShownRules(const UScriptStruct& ActionStruct)
		{
			const TSharedRef<FStructOnScope> Scope = MakeShared<FStructOnScope>(&ActionStruct);
			const TSharedRef<IPropertyRowGenerator> Generator = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor").CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
			const TSharedRef<TSharedPtr<IPropertyHandle>> SoundsHandle = MakeShared<TSharedPtr<IPropertyHandle>>();
			for (const FName ContextName : { FGeneratorSourcePlayContext::StaticStruct()->GetFName(), FName("ActiveSoundPlayContext") })
			{
				Generator->RegisterInstancedCustomPropertyTypeLayout(ContextName, FOnGetPropertyTypeCustomizationInstance::CreateLambda([]()
				{
					return MakeShared<FPlainLayout>();
				}));
			}
			Generator->RegisterInstancedCustomPropertyTypeLayout(FSoundContainer::StaticStruct()->GetFName(), FOnGetPropertyTypeCustomizationInstance::CreateLambda([SoundsHandle]()
			{
				return MakeShared<FPlainLayout>(SoundsHandle.ToSharedPtr());
			}));
			Generator->SetStructure(Scope);

			// The rows lay themselves out as they are generated, which a walk of the tree does.
			TArray<TSharedRef<IDetailTreeNode>> Nodes = Generator->GetRootTreeNodes();
			while (!Nodes.IsEmpty() && !SoundsHandle->IsValid())
			{
				const TSharedRef<IDetailTreeNode> Node = Nodes.Pop();
				Node->CreatePropertyHandle();
				TArray<TSharedRef<IDetailTreeNode>> Children;
				Node->GetChildren(Children, true /* bInIgnoreVisibility */);
				Nodes.Append(Children);
			}

			if (!SoundsHandle->IsValid())
			{
				return nullptr;
			}
			return &UE::SoundContainer::Editor::FPropertySoundContainerSource(SoundsHandle->ToSharedRef()).GetRules();
		}
	} // namespace SoundContainerRulesTestPrivate

	TEST_CLASS_WITH_FLAGS(SoundContainerRulesTest, "Audio.Subsonic.Editor",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
	{
		TEST_METHOD(TheSoundContainerEditorsDefaultRulesArePlaySourcesRules)
		{
			const FSoundContainerRules& Defaults = UE::SoundContainer::Editor::GetDefaultRules();
			const FSoundContainerRules& PlaySource = FGeneratorSourcePlayContext::GetSoundRules();
			ASSERT_THAT(IsTrue(Defaults.ContainerDataType == PlaySource.ContainerDataType));
			ASSERT_THAT(IsTrue(Defaults.EntryDataType == PlaySource.EntryDataType));
			ASSERT_THAT(AreEqual(PlaySource.bAppliesWindowEnd, Defaults.bAppliesWindowEnd));
			ASSERT_THAT(AreEqual(PlaySource.bAppliesFadeOut, Defaults.bAppliesFadeOut));
			ASSERT_THAT(AreEqual(PlaySource.bAppliesRelease, Defaults.bAppliesRelease));
		}

		TEST_METHOD(AContainerInsideAnActionPlaysUnderItsActionsRules)
		{
			using namespace SoundContainerRulesTestPrivate;

			// The editor module registers each consumer's rules for its action type and container path.
			const FSoundContainerConsumer& PlaySourceConsumer = FSubsonicEventAction_GeneratorSourcePlay::GetSoundContainerConsumer();
			ASSERT_THAT(IsTrue(&UE::SoundContainer::Editor::FindRules(*FSubsonicEventAction_GeneratorSourcePlay::StaticStruct(), PlaySourceConsumer.ContainerPath) == PlaySourceConsumer.Rules));

			const UScriptStruct* PlaySoundStruct = FindPlaySoundStruct();
			ASSERT_THAT(IsNotNull(PlaySoundStruct));
			CA_ASSUME(PlaySoundStruct);
			const FSoundContainerConsumer* PlaySoundConsumer = SoundContainer::FindConsumer(*PlaySoundStruct);
			ASSERT_THAT(IsTrue(PlaySoundConsumer && PlaySoundConsumer->Rules));
			CA_ASSUME(PlaySoundConsumer && PlaySoundConsumer->Rules);
			ASSERT_THAT(IsTrue(&UE::SoundContainer::Editor::FindRules(*PlaySoundStruct, PlaySoundConsumer->ContainerPath) == PlaySoundConsumer->Rules));

			// A details panel showing the action edits its container under those rules: Play Sound's, which leave out the release,
			// rather than the default ones.
			const FSoundContainerRules* ShownPlaySoundRules = FindShownRules(*PlaySoundStruct);
			ASSERT_THAT(IsTrue(ShownPlaySoundRules == PlaySoundConsumer->Rules));
			CA_ASSUME(ShownPlaySoundRules);
			ASSERT_THAT(IsFalse(ShownPlaySoundRules->bAppliesRelease));
			ASSERT_THAT(IsTrue(FindShownRules(*FSubsonicEventAction_GeneratorSourcePlay::StaticStruct()) == PlaySourceConsumer.Rules));
		}
	};
} // namespace UE::Subsonic::Editor::Test
