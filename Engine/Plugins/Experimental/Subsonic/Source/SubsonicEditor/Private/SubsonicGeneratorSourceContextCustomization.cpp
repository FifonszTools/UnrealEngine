// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubsonicGeneratorSourceContextCustomization.h"

#include "Algo/AnyOf.h"
#include "AssetRegistry/AssetData.h"
#include "AudioParameter.h"
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "IDetailChildrenBuilder.h"
#include "IDetailGroup.h"
#include "IDetailPropertyRow.h"
#include "InstancedStructDetails.h"
#include "IPropertyUtilities.h"
#include "Misc/Attribute.h"
#include "PropertyCustomizationHelpers.h"
#include "PropertyHandle.h"
#include "ScopedTransaction.h"
#include "SGeneratorSourceParameterMenu.h"
#include "SInstancedStructPicker.h"
#include "Sound/SoundWave.h"
#include "SSoundContainerWidgets.h"
#include "StandardActions/SubsonicAction_GeneratorSource.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/PropertyBag.h"
#include "SubsonicGeneratorSourceParameterStore.h"
#include "SubsonicEditorUserSettings.h"
#include "SubsonicPlayActionEventViewCustomization.h"
#include "SubsonicSoundContainer.h"
#include "SubsonicSourceParameterEdits.h"
#include "SubsonicSourceParameterRows.h"
#include "UObject/Class.h"
#include "UObject/Object.h"
#include "UObject/SoftObjectPath.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "GeneratorSourceContextCustomization"


namespace UE::Subsonic::Editor
{
	namespace GeneratorSourceContextCustomizationPrivate
	{
		// Metadata on the owning property naming the one Sound class (a path) the store applies to, for an owner
		// that plays any other Sound with parameters of its own. The store shows only while the Sound is of it.
		const FName SourceParametersSoundClassName = "SourceParametersSoundClass";

		// Whether Rules apply the entry value FieldName: the window's end, its fade out and the release only where the
		// action's rules say, as on the card.
		bool IsEntryFieldApplied(const FSoundContainerRules& Rules, const FName FieldName)
		{
			if (FieldName == GET_MEMBER_NAME_CHECKED(FSoundContainerEntryPlaybackData, StopTime))
			{
				return Rules.bAppliesWindowEnd;
			}

			if (FieldName == GET_MEMBER_NAME_CHECKED(FSoundContainerEntryPlaybackData, DecayTime))
			{
				return Rules.bAppliesFadeOut;
			}

			if (FieldName == GET_MEMBER_NAME_CHECKED(FSoundContainerEntryPlaybackData, ReleaseTime))
			{
				return Rules.bAppliesRelease;
			}

			return true;
		}

		// The members of the UStruct the instanced struct at InstancedHandle holds: those named by FieldNames, in that
		// order, or every one while FieldNames is empty. None while it holds nothing. Rebuilds the handle's children over
		// the UStruct it holds now, as the Inspector does for an action (see SubsonicEventCollectionViews.cpp).
		TArray<TSharedRef<IPropertyHandle>> GetInstancedStructFields(const TSharedRef<IPropertyHandle>& InstancedHandle, TConstArrayView<FName> FieldNames = {})
		{
			InstancedHandle->RemoveChildren();
			const TArray<TSharedPtr<IPropertyHandle>> Members = InstancedHandle->AddChildStructure(MakeShared<FInstancedStructProvider>(InstancedHandle));

			TArray<TSharedRef<IPropertyHandle>> Fields;
			if (FieldNames.IsEmpty())
			{
				for (const TSharedPtr<IPropertyHandle>& Member : Members)
				{
					// If a member is the inline toggle of another's edit condition, as a value's randomize flag is of its random
					// offset, then it has no row of its own, since the other's row draws it as a check box.
					const FProperty* MemberProperty = Member.IsValid() ? Member->GetProperty() : nullptr;
					if (MemberProperty && !MemberProperty->HasMetaData(TEXT("InlineEditConditionToggle")))
					{
						Fields.Add(Member.ToSharedRef());
					}
				}
				return Fields;
			}

			for (const FName FieldName : FieldNames)
			{
				for (const TSharedPtr<IPropertyHandle>& Member : Members)
				{
					if (Member.IsValid() && Member->GetProperty() && Member->GetProperty()->GetFName() == FieldName)
					{
						Fields.Add(Member.ToSharedRef());
						break;
					}
				}
			}
			return Fields;
		}
	} // namespace GeneratorSourceContextCustomizationPrivate

	TSharedRef<IPropertyTypeCustomization> FGeneratorSourceContextCustomization::MakeInstance()
	{
		return MakeShareable(new FGeneratorSourceContextCustomization());
	}

	bool FGeneratorSourceContextCustomization::IsPlayContext(const IPropertyHandle& PropertyHandle)
	{
		const FStructProperty* StructProperty = CastField<FStructProperty>(PropertyHandle.GetProperty());
		const UScriptStruct* ContextStruct = StructProperty ? StructProperty->Struct.Get() : nullptr;
		const FStructProperty* SoundKind = ContextStruct ? CastField<FStructProperty>(ContextStruct->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FGeneratorSourcePlayContext, Sound))) : nullptr;
		const FStructProperty* SourceParameters = ContextStruct ? CastField<FStructProperty>(ContextStruct->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FGeneratorSourcePlayContext, SourceParameters))) : nullptr;
		return SoundKind && SoundKind->Struct == FInstancedStruct::StaticStruct() && SourceParameters && SourceParameters->Struct == FGeneratorSourceParameterStore::StaticStruct();
	}

	void FGeneratorSourceContextCustomization::Initialize(TSharedRef<IPropertyHandle> PropertyHandle, TSharedPtr<IPropertyUtilities> PropertyUtilities, TSharedPtr<FAssetThumbnailPool> InThumbnailPool)
	{
		StructPropertyHandle = PropertyHandle;
		PropertyUtilitiesWeak = PropertyUtilities;
		ThumbnailPool = InThumbnailPool;

		// A play context of a Sound kind and a MetaSound store, as Play Source's and Play Sound's are, whose owning action's
		// rules (see SoundContainer::FindConsumer) conform its container; Play Source's where the action registered none.
		const FStructProperty* StructProperty = CastField<FStructProperty>(PropertyHandle->GetProperty());
		const UScriptStruct* ContextStruct = StructProperty ? StructProperty->Struct.Get() : nullptr;
		SoundKindProperty = ContextStruct ? CastField<FStructProperty>(ContextStruct->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FGeneratorSourcePlayContext, Sound))) : nullptr;
		SourceParametersProperty = ContextStruct ? CastField<FStructProperty>(ContextStruct->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FGeneratorSourcePlayContext, SourceParameters))) : nullptr;
		bIsPlayContext = SoundKindProperty && SoundKindProperty->Struct == FInstancedStruct::StaticStruct()
			&& SourceParametersProperty && SourceParametersProperty->Struct == FGeneratorSourceParameterStore::StaticStruct();
		const UScriptStruct* ActionStruct = StructProperty ? Cast<UScriptStruct>(StructProperty->GetOwnerStruct()) : nullptr;
		ActionStructName = ActionStruct ? ActionStruct->GetFName() : NAME_None;
		Consumer = ActionStruct ? SoundContainer::FindConsumer(*ActionStruct) : nullptr;
		SoundRules = Consumer && Consumer->Rules ? Consumer->Rules : &FGeneratorSourcePlayContext::GetSoundRules();

		const FSimpleDelegate OnSoundChangedDelegate = FSimpleDelegate::CreateSP(this, &FGeneratorSourceContextCustomization::OnSoundChanged);
		if (bIsPlayContext)
		{
			ContainerDataHandle.Reset();
			LoadBehaviorHandle.Reset();
			SoundHandle.Reset();
			SoundModeHandle.Reset();
			PlaybackModeHandle.Reset();
			MetaSoundHandle.Reset();

			// The members of the kind the selected contexts hold, which rebuild over a new kind (see OnSoundChanged). With
			// contexts of both kinds selected there are none, so the kind's picker alone shows.
			SoundKindHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FGeneratorSourcePlayContext, Sound));
			if (SoundKindHandle.IsValid())
			{
				SoundKindHandle->SetOnPropertyValueChanged(OnSoundChangedDelegate);
				for (const TSharedRef<IPropertyHandle>& Member : GeneratorSourceContextCustomizationPrivate::GetInstancedStructFields(SoundKindHandle.ToSharedRef()))
				{
					const FStructProperty* MemberStruct = CastField<FStructProperty>(Member->GetProperty());
					if (MemberStruct && MemberStruct->Struct == FSoundContainer::StaticStruct())
					{
						ContainerDataHandle = Member->GetChildHandle(GET_MEMBER_NAME_CHECKED(FSoundContainer, ContainerData));
						LoadBehaviorHandle = Member->GetChildHandle(GET_MEMBER_NAME_CHECKED(FSoundContainer, LoadBehavior));
						SoundHandle = Member->GetChildHandle(GET_MEMBER_NAME_CHECKED(FSoundContainer, SoundData));
						SoundModeHandle = Member->GetChildHandle(GET_MEMBER_NAME_CHECKED(FSoundContainer, Mode));
						PlaybackModeHandle = Member->GetChildHandle(GET_MEMBER_NAME_CHECKED(FSoundContainer, PlaybackMode));
					}
					else if (Member->GetProperty())
					{
						MetaSoundHandle = Member;
						MetaSoundHandle->SetOnPropertyValueChanged(OnSoundChangedDelegate);
					}
				}
			}
			SourceParametersHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FGeneratorSourcePlayContext, SourceParameters));

			// The entries' values are children of the array too, so only the array's own changes, a mode change and each
			// wave's (bound as its row is built) rebuild the rows.
			if (SoundHandle.IsValid())
			{
				SoundHandle->SetOnPropertyValueChanged(OnSoundChangedDelegate);
			}
			if (SoundModeHandle.IsValid())
			{
				SoundModeHandle->SetOnPropertyValueChanged(OnSoundChangedDelegate);
			}
		}
		else
		{
			SoundHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FGeneratorSourceContext, Sound));
			SourceParametersHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FGeneratorSourceContext, SourceParameters));
			if (SoundHandle.IsValid())
			{
				SoundHandle->SetOnPropertyValueChanged(OnSoundChangedDelegate);
				SoundHandle->SetOnChildPropertyValueChanged(OnSoundChangedDelegate);
			}
		}
	}

	template <typename BuilderType>
	void FGeneratorSourceContextCustomization::AddRows(BuilderType& Builder, const FSlateFontInfo& RegularFont)
	{
		using namespace SourceParameterRows;

		if (bIsPlayContext)
		{
			AddPlayContextRows(Builder, RegularFont);
		}
		else if (SoundHandle.IsValid())
		{
			// Sound picker: use the default property row for USoundWave asset selection.
			Builder.AddProperty(SoundHandle.ToSharedRef());
		}

		if (!SourceParametersHandle.IsValid() || !AreSourceParametersShown())
		{
			return;
		}

		// The bag details builder doubles as the "Set Parameter" collapsible header: its header row
		// hosts the combo button (grouped menu of candidate parameters not yet added; Default parameters
		// always shown, interface inputs only when the Sound exposes them) and its child rows are the
		// per-parameter rows below it.
		if (const TSharedPtr<IPropertyHandle> ParametersHandle = SourceParametersHandle->GetChildHandle(FGeneratorSourceParameterStore::GetParametersPropertyName()))
		{
			FRowCallbacks Callbacks;
			Callbacks.OnRemove = FOnRemoveSourceParameter::CreateSP(this, &FGeneratorSourceContextCustomization::OnRemoveParameter);
			Callbacks.IsResetVisible = FIsSourceParameterResetVisible::CreateSP(this, &FGeneratorSourceContextCustomization::IsResetToDefaultVisible);
			Callbacks.OnReset = FOnResetSourceParameter::CreateSP(this, &FGeneratorSourceContextCustomization::OnResetToDefault);

			FSourceParameterBagDetails::FConstructParams Params
			{
				.BagStructProperty = ParametersHandle,
				.SourceParametersHandle = SourceParametersHandle,
				.PropUtils = PropertyUtilitiesWeak.Pin(),
				.Callbacks = MoveTemp(Callbacks),
				.OnGetMenuContent = FOnGetContent::CreateSP(this, &FGeneratorSourceContextCustomization::BuildSetParameterMenu),
				.IsMenuEnabled = TAttribute<bool>::Create(TAttribute<bool>::FGetter::CreateSP(this, &FGeneratorSourceContextCustomization::CanSetParameter)),
				.HeaderFont = RegularFont,
			};
			Builder.AddCustomBuilder(MakeShared<FSourceParameterBagDetails>(MoveTemp(Params)));
		}
	}

	template <typename BuilderType>
	void FGeneratorSourceContextCustomization::AddPlayContextRows(BuilderType& Builder, const FSlateFontInfo& RegularFont)
	{
		using namespace GeneratorSourceContextCustomizationPrivate;

		// The kind, as the card's Source menu picks it: a MetaSound, or a sound container.
		const TAttribute<EVisibility> CardValuesVisibility = TAttribute<EVisibility>::CreateSP(this, &FGeneratorSourceContextCustomization::GetCardValuesVisibility);
		if (SoundKindHandle.IsValid())
		{
			Builder.AddCustomRow(SoundKindHandle->GetPropertyDisplayName())
				.Visibility(CardValuesVisibility)
				.NameContent()
				[
					SoundKindHandle->CreatePropertyNameWidget()
				]
				.ValueContent()
				.MinDesiredWidth(250.0f)
				[
					SNew(SInstancedStructPicker, SoundKindHandle, PropertyUtilitiesWeak.Pin())
				];
		}

		// The MetaSound kind's one row, its MetaSound, which keeps the binding extension that lets a parameter drive it. It
		// shows as Single mode's Sound row does (see GetSoundRowVisibility).
		if (MetaSoundHandle.IsValid())
		{
			FDetailWidgetRow& Row = Builder.AddProperty(MetaSoundHandle.ToSharedRef())
				.Visibility(TAttribute<EVisibility>::CreateSP(this, &FGeneratorSourceContextCustomization::GetSoundRowVisibility))
				.CustomWidget();
			Row.NameContent()
			[
				MetaSoundHandle->CreatePropertyNameWidget()
			]
			.ValueContent()
			.MinDesiredWidth(250.0f)
			[
				SNew(SObjectPropertyEntryBox)
				.PropertyHandle(MetaSoundHandle)
				.AllowClear(true)
				.DisplayThumbnail(false)
				.OnShouldFilterAsset(this, &FGeneratorSourceContextCustomization::ShouldFilterMetaSoundAsset)
				.ThumbnailPool(ThumbnailPool)
			];
			return;
		}

		const TAttribute<bool> ContainerRowsEnabled = TAttribute<bool>::CreateSP(this, &FGeneratorSourceContextCustomization::IsContainerUnbound);
		if (LoadBehaviorHandle.IsValid())
		{
			Builder.AddProperty(LoadBehaviorHandle.ToSharedRef()).IsEnabled(ContainerRowsEnabled);
		}

		// The mode, which is also the selector's rule, as the card's sound drop-down sets them.
		if (SoundModeHandle.IsValid())
		{
			Builder.AddProperty(SoundModeHandle.ToSharedRef()).Visibility(CardValuesVisibility).IsEnabled(ContainerRowsEnabled);
		}

		// The playback mode, as each lane's Loop toggle sets it.
		if (PlaybackModeHandle.IsValid())
		{
			Builder.AddProperty(PlaybackModeHandle.ToSharedRef()).Visibility(CardValuesVisibility).IsEnabled(ContainerRowsEnabled);
		}

		if (!SoundHandle.IsValid())
		{
			return;
		}

		// The rows follow the mode as it stood when they were built; OnSoundChanged rebuilds them.
		const TArray<FContextView> ContextViews = GetContextViews();
		const bool bIsSelector = !ContextViews.IsEmpty() && ContextViews[0].Sounds && ContextViews[0].Sounds->IsMode<FSoundContainerMode_Selector>();

		// The picker and the Waves array each fit one kind of mode, and either writes to every selected action, so with
		// Single mode and a selector both selected only the container's settings show.
		const bool bModesDiffer = Algo::AnyOf(ContextViews, [bIsSelector](const FContextView& View)
		{
			return !View.Sounds || View.Sounds->IsMode<FSoundContainerMode_Selector>() != bIsSelector;
		});
		if (bModesDiffer)
		{
			return;
		}

		if (bIsSelector)
		{
			// The values every wave plays with, then each wave with its own, which stack on them. A binding on the whole
			// container supplies them too.
			if (ContainerDataHandle.IsValid())
			{
				for (const TSharedRef<IPropertyHandle>& Field : GetInstancedStructFields(ContainerDataHandle.ToSharedRef()))
				{
					Builder.AddProperty(Field).Visibility(CardValuesVisibility).IsEnabled(ContainerRowsEnabled);
				}
			}

			const TSharedRef<FDetailArrayBuilder> WavesBuilder = MakeShared<FDetailArrayBuilder>(SoundHandle.ToSharedRef());
			WavesBuilder->SetDisplayName(LOCTEXT("WavesRowName", "Waves"));
			WavesBuilder->OnGenerateArrayElementWidget(FOnGenerateArrayElementWidget::CreateSP(this, &FGeneratorSourceContextCustomization::OnGenerateWaveEntry));
			Builder.AddCustomBuilder(WavesBuilder);
			return;
		}

		// One picker in place of the array, so Single mode never holds a second entry. While the first entry exists its
		// wave is the row's property, which keeps the binding extension that lets a parameter drive the Sound.
		const TSharedPtr<IPropertyHandleArray> SoundsArray = SoundHandle->AsArray();
		uint32 NumSounds = 0;
		const TSharedPtr<IPropertyHandle> FirstEntry = SoundsArray.IsValid() && SoundsArray->GetNumElements(NumSounds) == FPropertyAccess::Success && NumSounds > 0
			? SoundsArray->GetElement(0)
			: TSharedPtr<IPropertyHandle>();
		const TSharedPtr<IPropertyHandle> FirstWave = FirstEntry.IsValid() ? FirstEntry->GetChildHandle(GET_MEMBER_NAME_CHECKED(FSoundContainerEntry, SoundWave)) : nullptr;
		if (FirstWave.IsValid())
		{
			FirstWave->SetOnPropertyValueChanged(FSimpleDelegate::CreateSP(this, &FGeneratorSourceContextCustomization::OnSoundChanged));
		}

		const FText SoundRowName = LOCTEXT("SoundRowName", "Sound");
		TSharedRef<SWidget> Picker = SNew(SObjectPropertyEntryBox)
			.AllowedClass(USoundWave::StaticClass())
			.AllowClear(true)
			.DisplayThumbnail(false)
			.ObjectPath_Lambda([this]()
			{
				// The path rather than the loaded Sound, as this runs every frame.
				const TArray<FContextView> Views = GetContextViews(false /* bLoadSounds */);
				const FSoundContainer* Sounds = Views.IsEmpty() ? nullptr : Views[0].Sounds;
				return Sounds && !Sounds->SoundData.IsEmpty() ? Sounds->SoundData[0].SoundWave.ToSoftObjectPath().ToString() : FString();
			})
			.OnObjectChanged(this, &FGeneratorSourceContextCustomization::OnSoundPicked)
			.OnShouldFilterAsset_Static(&UE::SoundContainer::Editor::SoundContainerWidgets::ShouldFilterWaveAsset)
			.ThumbnailPool(ThumbnailPool);

		const TAttribute<EVisibility> SoundRowVisibility = TAttribute<EVisibility>::CreateSP(this, &FGeneratorSourceContextCustomization::GetSoundRowVisibility);
		FDetailWidgetRow& Row = FirstWave.IsValid()
			? Builder.AddProperty(FirstWave.ToSharedRef()).Visibility(SoundRowVisibility).CustomWidget()
			: Builder.AddCustomRow(SoundRowName).Visibility(SoundRowVisibility);
		Row.IsEnabled(ContainerRowsEnabled);
		Row.NameContent()
		[
			SNew(STextBlock)
			.Font(RegularFont)
			.Text(SoundRowName)
		]
		.ValueContent()
		.MinDesiredWidth(250.0f)
		[
			Picker
		];

		// Single mode plays the shared level, pitch and filters, and its one entry's window, fades and release. The entry's
		// own level, pitch and filters stack only in a selector, so they stay out.
		if (ContainerDataHandle.IsValid())
		{
			for (const TSharedRef<IPropertyHandle>& Field : GetInstancedStructFields(ContainerDataHandle.ToSharedRef()))
			{
				Builder.AddProperty(Field).Visibility(CardValuesVisibility).IsEnabled(ContainerRowsEnabled);
			}
		}

		const TSharedPtr<IPropertyHandle> FirstEntryData = FirstEntry.IsValid() ? FirstEntry->GetChildHandle(GET_MEMBER_NAME_CHECKED(FSoundContainerEntry, EntryData)) : nullptr;
		if (FirstEntryData.IsValid())
		{
			TArray<FName, TInlineAllocator<5>> EntryFieldNames =
			{
				GET_MEMBER_NAME_CHECKED(FSoundContainerEntryPlaybackData, StartTime),
				GET_MEMBER_NAME_CHECKED(FSoundContainerEntryPlaybackData, StopTime),
				GET_MEMBER_NAME_CHECKED(FSoundContainerEntryPlaybackData, AttackTime),
				GET_MEMBER_NAME_CHECKED(FSoundContainerEntryPlaybackData, DecayTime),
				GET_MEMBER_NAME_CHECKED(FSoundContainerEntryPlaybackData, ReleaseTime)
			};
			EntryFieldNames.RemoveAll([this](const FName FieldName)
			{
				return !IsEntryFieldApplied(*SoundRules, FieldName);
			});
			for (const TSharedRef<IPropertyHandle>& Field : GetInstancedStructFields(FirstEntryData.ToSharedRef(), EntryFieldNames))
			{
				Builder.AddProperty(Field).Visibility(CardValuesVisibility).IsEnabled(TAttribute<bool>::CreateSP(this, &FGeneratorSourceContextCustomization::IsEntryValueEditable, 0));
			}
		}
	}

	void FGeneratorSourceContextCustomization::CustomizeHeader(TSharedRef<IPropertyHandle> PropertyHandle, FDetailWidgetRow& HeaderRow, IPropertyTypeCustomizationUtils& Utils)
	{
		Initialize(PropertyHandle, Utils.GetPropertyUtilities(), Utils.GetThumbnailPool());
		HeaderRow.NameContent()
		[
			PropertyHandle->CreatePropertyNameWidget()
		];
	}

	void FGeneratorSourceContextCustomization::CustomizeChildren(TSharedRef<IPropertyHandle> PropertyHandle, IDetailChildrenBuilder& ChildBuilder, IPropertyTypeCustomizationUtils& Utils)
	{
		AddRows(ChildBuilder, Utils.GetRegularFont());
	}

	void FGeneratorSourceContextCustomization::AddInlineRows(TSharedRef<IPropertyHandle> PropertyHandle, IDetailLayoutBuilder& LayoutBuilder, IDetailCategoryBuilder& CategoryBuilder)
	{
		Initialize(PropertyHandle, LayoutBuilder.GetPropertyUtilities(), LayoutBuilder.GetThumbnailPool());
		AddRows(CategoryBuilder, IDetailLayoutBuilder::GetDetailFont());
	}

	TSharedRef<SWidget> FGeneratorSourceContextCustomization::BuildSetParameterMenu()
	{
		const TArray<FContextView> Views = GetContextViews();
		if (Views.IsEmpty())
		{
			return SNullWidget::NullWidget;
		}

		return SNew(SGeneratorSourceParameterMenu)
			.GroupedCandidates(SourceParameterEdits::GetCandidates(*Views[0].Store, { .bIsContextStore = true, .Sound = Views[0].Sound }, SourceParameterRows::GetHiddenParameterNames(StructPropertyHandle)))
			.OnParameterSelected(SGeneratorSourceParameterMenu::FOnParameterSelected::CreateSP(
				this, &FGeneratorSourceContextCustomization::OnSetParameter));
	}

	bool FGeneratorSourceContextCustomization::CanSetParameter()
	{
		// This runs every frame as the combo button's enabled attribute.
		const TArray<FContextView> Views = GetContextViews(false /* bLoadSounds */);
		return !Views.IsEmpty() && !SourceParameterRows::FilterHiddenParameters(StructPropertyHandle, Views[0].Store->GetAvailableParameters(Views[0].Sound)).IsEmpty();
	}

	bool FGeneratorSourceContextCustomization::AreSourceParametersShown() const
	{
		const FString& SoundClassPath = StructPropertyHandle->GetMetaData(GeneratorSourceContextCustomizationPrivate::SourceParametersSoundClassName);
		if (SoundClassPath.IsEmpty())
		{
			return true;
		}

		const UClass* SoundClass = UClass::TryFindTypeSlow<UClass>(SoundClassPath);
		const TArray<FContextView> Views = GetContextViews();
		return SoundClass && !Views.IsEmpty() && Views[0].Sound && Views[0].Sound->IsA(SoundClass);
	}

	TArray<FGeneratorSourceContextCustomization::FContextView> FGeneratorSourceContextCustomization::GetContextViews(bool bLoadSounds) const
	{
		TArray<FContextView> Views;
		if (!HasValidContextHandle())
		{
			return Views;
		}

		TArray<void*> RawData;
		StructPropertyHandle->AccessRawData(RawData);
		for (void* RawPtr : RawData)
		{
			if (!RawPtr)
			{
				continue;
			}

			if (bIsPlayContext)
			{
				// Single mode's wave, or the MetaSound kind's MetaSound Source. A MetaSound Patch plays nothing yet, so the store
				// resolves against no sound while it is set.
				FInstancedStruct* Kind = SoundKindProperty->ContainerPtrToValuePtr<FInstancedStruct>(RawPtr);
				bool bIsSoundSet = false;
				USoundWave* Sound = PlayActionCardModel::FindKindSound(*Kind, bLoadSounds, bIsSoundSet);
				Views.Add({ .Store = SourceParametersProperty->ContainerPtrToValuePtr<FGeneratorSourceParameterStore>(RawPtr), .Sound = Sound, .Sounds = PlayActionCardModel::FindKindSounds(*Kind), .bIsSoundSet = bIsSoundSet });
			}
			else
			{
				FGeneratorSourceContext* Context = static_cast<FGeneratorSourceContext*>(RawPtr);
				Views.Add({ .Store = &Context->SourceParameters, .Sound = Context->Sound });
			}
		}

		return Views;
	}

	EVisibility FGeneratorSourceContextCustomization::GetCardValuesVisibility() const
	{
		const bool bIsAdvanced = !ActionStructName.IsNone() && GetDefault<USubsonicEditorUserSettings>()->AdvancedActionEventViewStructs.Contains(ActionStructName);
		return bIsAdvanced || ActionStructName.IsNone() ? EVisibility::Visible : EVisibility::Collapsed;
	}

	EVisibility FGeneratorSourceContextCustomization::GetSoundRowVisibility() const
	{
		return GetCardValuesVisibility() == EVisibility::Visible || IsSoundBound() ? EVisibility::Visible : EVisibility::Collapsed;
	}

	namespace GeneratorSourceContextCustomizationPrivate
	{
		// Whether Predicate holds for any action that holds the context at ContextHandle, one for each action selected, as an
		// edit writes to every one.
		bool AnyOwningAction(const TSharedPtr<IPropertyHandle>& ContextHandle, TFunctionRef<bool(const Core::FSubsonicEventActionBase&, const UScriptStruct&)> Predicate)
		{
			// The context is a member of the action, held by the nearest instanced UStruct above it.
			TSharedPtr<IPropertyHandle> ActionHandle = ContextHandle.IsValid() && ContextHandle->IsValidHandle() ? ContextHandle->GetParentHandle() : nullptr;
			for (; ActionHandle.IsValid(); ActionHandle = ActionHandle->GetParentHandle())
			{
				const FStructProperty* ParentProperty = CastField<FStructProperty>(ActionHandle->GetProperty());
				if (ParentProperty && ParentProperty->Struct == FInstancedStruct::StaticStruct())
				{
					break;
				}
			}

			TArray<void*> ActionData;
			if (ActionHandle.IsValid())
			{
				ActionHandle->AccessRawData(ActionData);
			}

			return Algo::AnyOf(ActionData, [&Predicate](const void* Data)
			{
				const FInstancedStruct* ActionInstance = static_cast<const FInstancedStruct*>(Data);
				const Core::FSubsonicEventActionBase* Action = ActionInstance ? ActionInstance->GetPtr<Core::FSubsonicEventActionBase>() : nullptr;
				const UScriptStruct* ActionStruct = ActionInstance ? ActionInstance->GetScriptStruct() : nullptr;
				return Action && ActionStruct && Predicate(*Action, *ActionStruct);
			});
		}

		// Whether Predicate holds for the card action of any action that holds the context at ContextHandle (see
		// AnyOwningAction). The card actions read the actions' memory, so they last only while the call runs.
		bool AnyOwningCardAction(const TSharedPtr<IPropertyHandle>& ContextHandle, TFunctionRef<bool(const PlayActionCardModel::FCardAction&)> Predicate)
		{
			return AnyOwningAction(ContextHandle, [&Predicate](const Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct)
			{
				const TOptional<PlayActionCardModel::FCardAction> CardAction = PlayActionCardModel::FindCardAction(Action, ActionStruct);
				return CardAction && Predicate(*CardAction);
			});
		}
	} // namespace GeneratorSourceContextCustomizationPrivate

	bool FGeneratorSourceContextCustomization::IsContainerUnbound() const
	{
		return !GeneratorSourceContextCustomizationPrivate::AnyOwningCardAction(StructPropertyHandle, [](const PlayActionCardModel::FCardAction& CardAction)
		{
			return PlayActionCardModel::IsContainerBound(CardAction);
		});
	}

	bool FGeneratorSourceContextCustomization::IsEntryValueEditable(const int32 EntryIndex) const
	{
		return !GeneratorSourceContextCustomizationPrivate::AnyOwningCardAction(StructPropertyHandle, [EntryIndex](const PlayActionCardModel::FCardAction& CardAction)
		{
			return PlayActionCardModel::IsContainerBound(CardAction)
				|| CardModel::IsKnobHeldAtDefault(CardAction, CardModel::FKnobTarget{ .EntryIndex = EntryIndex });
		});
	}

	bool FGeneratorSourceContextCustomization::IsSoundBound() const
	{
		using namespace GeneratorSourceContextCustomizationPrivate;

		if (MetaSoundHandle.IsValid())
		{
			const FName MetaSoundPath = Consumer ? Consumer->MetaSoundPath : NAME_None;
			return !MetaSoundPath.IsNone() && AnyOwningAction(StructPropertyHandle, [MetaSoundPath](const Core::FSubsonicEventActionBase& Action, const UScriptStruct&)
			{
				return !Action.GetBoundParameterForProperty(MetaSoundPath).IsNone();
			});
		}

		return AnyOwningCardAction(StructPropertyHandle, [](const PlayActionCardModel::FCardAction& CardAction)
		{
			return PlayActionCardModel::IsSoundBound(CardAction);
		});
	}

	bool FGeneratorSourceContextCustomization::ShouldFilterMetaSoundAsset(const FAssetData& Asset) const
	{
		return Consumer && Consumer->IsMetaSoundAsset && !Consumer->IsMetaSoundAsset(Asset);
	}

	bool FGeneratorSourceContextCustomization::HasValidContextHandle() const
	{
		return StructPropertyHandle.IsValid() && StructPropertyHandle->IsValidHandle();
	}

	void FGeneratorSourceContextCustomization::OnGenerateWaveEntry(TSharedRef<IPropertyHandle> EntryHandle, int32 Index, IDetailChildrenBuilder& ChildBuilder)
	{
		using namespace GeneratorSourceContextCustomizationPrivate;

		const TSharedPtr<IPropertyHandle> WaveHandle = EntryHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FSoundContainerEntry, SoundWave));
		if (!WaveHandle.IsValid())
		{
			ChildBuilder.AddProperty(EntryHandle);
			return;
		}

		WaveHandle->SetOnPropertyValueChanged(FSimpleDelegate::CreateSP(this, &FGeneratorSourceContextCustomization::OnSoundChanged));

		// The group's header is the wave's row, which keeps the binding extension that lets a parameter drive the wave. It
		// carries no insert, delete or duplicate button: bindings name entries by index, and only the card's Remove Wave
		// moves the bindings of the entries after one it removes.
		IDetailGroup& Group = ChildBuilder.AddGroup(FName(*FString::Printf(TEXT("Wave%d"), Index)), FText::Format(LOCTEXT("WaveEntryName", "Wave {0}"), Index));
		const TAttribute<bool> EntryRowsEnabled = TAttribute<bool>::CreateSP(this, &FGeneratorSourceContextCustomization::IsContainerUnbound);
		Group.HeaderProperty(WaveHandle.ToSharedRef())
			.CustomWidget()
			.IsEnabled(EntryRowsEnabled)
			.NameContent()
			[
				EntryHandle->CreatePropertyNameWidget()
			]
			.ValueContent()
			.MinDesiredWidth(250.0f)
			[
				SNew(SObjectPropertyEntryBox)
				.PropertyHandle(WaveHandle)
				.AllowedClass(USoundWave::StaticClass())
				.AllowClear(true)
				.DisplayThumbnail(false)
				.OnShouldFilterAsset_Static(&UE::SoundContainer::Editor::SoundContainerWidgets::ShouldFilterWaveAsset)
				.ThumbnailPool(ThumbnailPool)
			];

		// The entry's window, fades and release, as far as the action's rules apply them, and the level, pitch and filters that
		// stack on the shared ones.
		if (const TSharedPtr<IPropertyHandle> EntryDataHandle = EntryHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FSoundContainerEntry, EntryData)))
		{
			for (const TSharedRef<IPropertyHandle>& Field : GetInstancedStructFields(EntryDataHandle.ToSharedRef()))
			{
				if (!Field->GetProperty() || IsEntryFieldApplied(*SoundRules, Field->GetProperty()->GetFName()))
				{
					Group.AddPropertyRow(Field).Visibility(TAttribute<EVisibility>::CreateSP(this, &FGeneratorSourceContextCustomization::GetCardValuesVisibility)).IsEnabled(TAttribute<bool>::CreateSP(this, &FGeneratorSourceContextCustomization::IsEntryValueEditable, Index));
				}
			}
		}
	}

	void FGeneratorSourceContextCustomization::OnSoundChanged()
	{
		if (!HasValidContextHandle())
		{
			return;
		}

		StructPropertyHandle->NotifyPreChange();

		bool bRebuilt = false;
		for (const FContextView& View : GetContextViews())
		{
			// An entry added in the array has no values yet, and a selector keeps only the waves it picks.
			if (View.Sounds)
			{
				View.Sounds->Conform(*SoundRules);
			}

			// As the owning action's OnPostLoad does: a MetaSound reports its graph's inputs only once initialized, and
			// pruning against a partial set would drop entries it still exposes. Conforming keeps Single mode's one Sound. A
			// sound that is set but missing here, as one that fails to load or a MetaSound Patch, lists no inputs, so every
			// parameter stays.
			if (View.Sound)
			{
				View.Sound->InitResources();
			}
			if (View.Sound || !View.bIsSoundSet)
			{
				bRebuilt |= View.Store->RemoveStaleParameters(View.Sound);
			}
		}

		StructPropertyHandle->NotifyPostChange(EPropertyChangeType::ValueSet);

		// With SourceParametersSoundClass, the new Sound may also show or hide the store, and a container context's rows follow
		// its mode and entries.
		const bool bMayChangeRows = bIsPlayContext || !StructPropertyHandle->GetMetaData(GeneratorSourceContextCustomizationPrivate::SourceParametersSoundClassName).IsEmpty();
		if ((bRebuilt || bMayChangeRows) && PropertyUtilitiesWeak.IsValid())
		{
			PropertyUtilitiesWeak.Pin()->RequestForceRefresh();
		}
	}

	void FGeneratorSourceContextCustomization::OnSoundPicked(const FAssetData& Asset)
	{
		const TSharedPtr<IPropertyHandleArray> SoundsArray = SoundHandle.IsValid() ? SoundHandle->AsArray() : nullptr;
		if (!SoundsArray.IsValid())
		{
			return;
		}

		FScopedTransaction Transaction(LOCTEXT("SetSoundTransaction", "Set Sound"));

		// A pick adds the entry while there is none. The picker's Clear empties the entry rather than removing it, so a
		// binding on it keeps an entry to drive.
		uint32 NumSounds = 0;
		const bool bAddsEntry = SoundsArray->GetNumElements(NumSounds) == FPropertyAccess::Success && NumSounds == 0;
		if (bAddsEntry)
		{
			if (!Asset.IsValid())
			{
				return;
			}

			SoundsArray->AddItem();
		}

		const TSharedPtr<IPropertyHandle> FirstEntry = SoundsArray->GetElement(0);
		const TSharedPtr<IPropertyHandle> FirstWave = FirstEntry.IsValid() ? FirstEntry->GetChildHandle(GET_MEMBER_NAME_CHECKED(FSoundContainerEntry, SoundWave)) : nullptr;
		if (FirstWave.IsValid())
		{
			FirstWave->SetValue(Asset);
		}

		// An entry added here has no change delegate on its wave yet.
		if (bAddsEntry)
		{
			OnSoundChanged();
		}
	}

	void FGeneratorSourceContextCustomization::OnSetParameter(FName ParamName)
	{
		if (!HasValidContextHandle() || ParamName.IsNone())
		{
			return;
		}

		FScopedTransaction Transaction(LOCTEXT("SetParameterTransaction", "Set Parameter"));
		StructPropertyHandle->NotifyPreChange();

		bool bAdded = false;
		for (const FContextView& View : GetContextViews())
		{
			// The candidate, at the sound's resolved default where there is one.
			const SourceParameterEdits::FStoreSound StoreSound { .bIsContextStore = true, .Sound = View.Sound };
			bAdded |= SourceParameterEdits::SetParameter(*View.Store, StoreSound, ParamName);
		}

		StructPropertyHandle->NotifyPostChange(EPropertyChangeType::ValueSet);
		if (bAdded && PropertyUtilitiesWeak.IsValid())
		{
			PropertyUtilitiesWeak.Pin()->RequestForceRefresh();
		}
	}

	void FGeneratorSourceContextCustomization::OnRemoveParameter(FName SanitizedBagName)
	{
		if (!HasValidContextHandle() || SanitizedBagName.IsNone())
		{
			return;
		}

		FScopedTransaction Transaction(LOCTEXT("RemoveParameterTransaction", "Remove Parameter"));
		StructPropertyHandle->NotifyPreChange();

		bool bRemoved = false;
		for (const FContextView& View : GetContextViews())
		{
			bRemoved |= SourceParameterEdits::RemoveParameter(*View.Store, SanitizedBagName);
		}

		StructPropertyHandle->NotifyPostChange(EPropertyChangeType::ValueSet);
		if (bRemoved && PropertyUtilitiesWeak.IsValid())
		{
			PropertyUtilitiesWeak.Pin()->RequestForceRefresh();
		}
	}

	bool FGeneratorSourceContextCustomization::IsResetToDefaultVisible(FName SanitizedBagName)
	{
		using namespace SourceParameterRows;

		if (SanitizedBagName.IsNone())
		{
			return false;
		}

		// This runs every frame as the reset button's visibility.
		for (const FContextView& View : GetContextViews(false /* bLoadSounds */))
		{
			// ResolveDefaultValue queries the Sound asset by its unsanitized parameter name;
			// look it up via the persisted entry instead of round-tripping the sanitized form.
			const FSourceParameterInfo* Info = View.Store->FindParameterInfo(SanitizedBagName);
			if (!Info)
			{
				continue;
			}

			FAudioParameter DefaultValue;
			if (!FGeneratorSourceParameterStore::ResolveDefaultValue(View.Sound, Info->ParameterName, DefaultValue))
			{
				continue;
			}

			if (IsBagValueDifferentFromDefault(View.Store->GetConstParameters(), SanitizedBagName, DefaultValue))
			{
				return true;
			}
		}
		return false;
	}

	void FGeneratorSourceContextCustomization::OnResetToDefault(FName SanitizedBagName)
	{
		using namespace SourceParameterRows;

		if (!HasValidContextHandle() || SanitizedBagName.IsNone())
		{
			return;
		}

		FScopedTransaction Transaction(LOCTEXT("ResetParameterTransaction", "Reset Parameter to Default"));
		StructPropertyHandle->NotifyPreChange();

		for (const FContextView& View : GetContextViews())
		{
			const FSourceParameterInfo* Info = View.Store->FindParameterInfo(SanitizedBagName);
			if (!Info)
			{
				continue;
			}

			FAudioParameter DefaultValue;
			if (!FGeneratorSourceParameterStore::ResolveDefaultValue(View.Sound, Info->ParameterName, DefaultValue))
			{
				continue;
			}

			ApplyDefaultToBag(View.Store->GetParameters(), SanitizedBagName, DefaultValue);
		}

		StructPropertyHandle->NotifyPostChange(EPropertyChangeType::ValueSet);
	}
} // namespace UE::Subsonic::Editor
#undef LOCTEXT_NAMESPACE
