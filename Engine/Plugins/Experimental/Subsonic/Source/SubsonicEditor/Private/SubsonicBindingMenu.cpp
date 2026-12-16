// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubsonicBindingMenu.h"

#include "Algo/Sort.h"
#include "Containers/Map.h"
#include "EdGraphSchema_K2.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateStyleRegistry.h"
#include "SubsonicBindingUtils.h"
#include "SubsonicEventCollection.h"
#include "SWaveformLane.h"
#include "Textures/SlateIcon.h"
#include "UObject/UnrealType.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SHyperlink.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SToolTip.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "SubsonicEditor"

namespace UE::Subsonic::Editor::BindingMenu
{
	namespace BindingMenuPrivate
	{
		// A menu radio entry whose checked dot takes the parameter's type color, as a graph pin of the type would.
		TSharedRef<FCheckBoxStyle> MakeEntryStyle(const FProperty& BagProp)
		{
			FEdGraphPinType PinType;
			FLinearColor TypeColor = FLinearColor::White;
			if (const UEdGraphSchema_K2* K2Schema = GetDefault<UEdGraphSchema_K2>())
			{
				if (K2Schema->ConvertPropertyToPinType(&BagProp, PinType))
				{
					TypeColor = K2Schema->GetPinTypeColor(PinType);
				}
			}

			TSharedRef<FCheckBoxStyle> EntryStyle = MakeShared<FCheckBoxStyle>(FAppStyle::Get().GetWidgetStyle<FCheckBoxStyle>("Menu.RadioButton"));
			EntryStyle->CheckedImage.TintColor = FSlateColor(TypeColor);
			EntryStyle->CheckedHoveredImage.TintColor = FSlateColor(TypeColor);
			EntryStyle->CheckedPressedImage.TintColor = FSlateColor(TypeColor);
			return EntryStyle;
		}

		// The store a binding on an action of the event EventName reads the parameter ParameterName from, at OutLevel (see
		// FindParameterLevel). Null at EParameterLevel::None.
		const FSubsonicParameterStore* FindParameterSource(const Core::FSubsonicEventCollectionDefinition& CollectionDef, FName EventName, FName ParameterName, const FProperty* TargetProperty, EParameterLevel& OutLevel)
		{
			// The effective event, so an inherited event's row names the parameters its ancestor defines on it.
			OutLevel = EParameterLevel::None;
			const Core::FSubsonicEvent* Event = CollectionDef.FindEffectiveEvent(EventName);
			if (TargetProperty)
			{
				const Core::BindingUtils::FBindingSource Source = Core::BindingUtils::FindBindingSource(CollectionDef, Event, ParameterName, *TargetProperty);
				if (Source.Store)
				{
					OutLevel = Source.bIsEventParameter ? EParameterLevel::Event : EParameterLevel::Collection;
				}
				return Source.Store;
			}

			// Without a target, by name alone: the event's own, else the collection's nearest.
			if (Event && Event->GetParameters().FindPropertyDescByName(ParameterName))
			{
				OutLevel = EParameterLevel::Event;
				return &Event->GetParameters();
			}

			const FSubsonicParameterStore* SourceStore = nullptr;
			if (CollectionDef.FindEffectiveCollectionParameterDesc(ParameterName, SourceStore) && SourceStore)
			{
				OutLevel = EParameterLevel::Collection;
				return SourceStore;
			}

			return nullptr;
		}

		// The parameters a binding on TargetProperty, on an action of the event EventName, can read, by name: each name the
		// event, the collection or an ancestor defines, with the parameter a binding of it reads (see
		// BindingUtils::FindBindingSource). A name no parameter of which can drive the property is left out.
		TMap<FName, Core::BindingUtils::FBindingSource> GatherCandidates(const Core::FSubsonicEventCollectionDefinition& CollectionDef, FName EventName, const FProperty& TargetProperty)
		{
			const Core::FSubsonicEvent* Event = CollectionDef.FindEffectiveEvent(EventName);
			TSet<FName> Names;
			const auto AddNames = [&Names](const FSubsonicParameterStore& Store)
			{
				Store.ForEachParameter([&Names](const FPropertyBagPropertyDesc& Desc, ESubsonicMemberAccess /* Access */)
				{
					Names.Add(Desc.Name);
				});
			};
			if (Event)
			{
				AddNames(Event->GetParameters());
			}
			AddNames(CollectionDef.GetParameters());
			for (const Core::FSubsonicEventCollectionDefinition* Ancestor : CollectionDef.GetEffectiveAncestors())
			{
				if (Ancestor)
				{
					AddNames(Ancestor->GetParameters());
				}
			}

			TMap<FName, Core::BindingUtils::FBindingSource> Candidates;
			for (const FName Name : Names)
			{
				const Core::BindingUtils::FBindingSource Source = Core::BindingUtils::FindBindingSource(CollectionDef, Event, Name, TargetProperty);
				if (Source.Desc && Source.Desc->CachedProperty && CanOfferParameter(*Source.Desc->CachedProperty, TargetProperty))
				{
					Candidates.Add(Name, Source);
				}
			}
			return Candidates;
		}
	} // namespace BindingMenuPrivate

	bool HasCompatibleParameter(const Core::FSubsonicEventCollectionDefinition& CollectionDef, FName EventName, const FProperty& TargetProperty)
	{
		// Asked as binding buttons draw, so it stops at the first name the menu would offer, and asks FindBindingSource only of
		// a name that a parameter able to drive TargetProperty holds, as each name the menu offers is (see GatherCandidates).
		const Core::FSubsonicEvent* Event = CollectionDef.FindEffectiveEvent(EventName);
		bool bFound = false;
		const auto Search = [&CollectionDef, Event, &TargetProperty, &bFound](const FSubsonicParameterStore& Store)
		{
			Store.ForEachParameter([&CollectionDef, Event, &TargetProperty, &bFound](const FPropertyBagPropertyDesc& Desc, ESubsonicMemberAccess /* Access */)
			{
				if (bFound || !Desc.CachedProperty || !Core::BindingUtils::ArePropertiesBindingCompatible(Desc.CachedProperty, &TargetProperty))
				{
					return;
				}

				const Core::BindingUtils::FBindingSource Source = Core::BindingUtils::FindBindingSource(CollectionDef, Event, Desc.Name, TargetProperty);
				bFound = Source.Desc && Source.Desc->CachedProperty && CanOfferParameter(*Source.Desc->CachedProperty, TargetProperty);
			});
			return bFound;
		};

		if ((Event && Search(Event->GetParameters())) || Search(CollectionDef.GetParameters()))
		{
			return true;
		}

		for (const Core::FSubsonicEventCollectionDefinition* Ancestor : CollectionDef.GetEffectiveAncestors())
		{
			if (Ancestor && Search(Ancestor->GetParameters()))
			{
				return true;
			}
		}
		return false;
	}

	bool CanOfferParameter(const FProperty& Parameter, const FProperty& TargetProperty)
	{
		static const FName ExactClassName(TEXT("ExactClass"));
		const FObjectPropertyBase* ParameterObject = CastField<FObjectPropertyBase>(&Parameter);
		const FObjectPropertyBase* TargetObject = CastField<FObjectPropertyBase>(&TargetProperty);
		return !ParameterObject || !TargetObject || !TargetProperty.HasMetaData(ExactClassName) || ParameterObject->PropertyClass == TargetObject->PropertyClass;
	}

	TSharedRef<SWidget> MakeMenu(const FMenuArgs& Args)
	{
		constexpr bool bInShouldCloseWindowAfterMenuSelection = true;
		TSharedPtr<const FUICommandList> NullCommandList;
		FMenuBuilder MenuBuilder(bInShouldCloseWindowAfterMenuSelection, NullCommandList);

		if (!Args.Collection || !Args.TargetProperty || !Args.GetCurrentBinding)
		{
			return MenuBuilder.MakeWidget();
		}

		// Rebuilt from live data each time the menu opens, so renamed or removed parameters never show with stale names.
		const TMap<FName, Core::BindingUtils::FBindingSource> EntryMap = BindingMenuPrivate::GatherCandidates(*Args.Collection, Args.EventName, *Args.TargetProperty);

		const auto AddEntry = [&MenuBuilder, &Args](const FName BagPropName, const Core::BindingUtils::FBindingSource& Entry)
		{
			const FText SourceLevel = Entry.bIsEventParameter ? LOCTEXT("BindingContext_EventDescription", "Event") : LOCTEXT("BindingContext_CollectionDescription", "Collection");
			const FText Tooltip = FText::Format(LOCTEXT("BindingSourceLevel_Tooltip", "Defined in: {0}"), SourceLevel);

			// With a navigation target supplied, the tooltip is an interactive hyperlink that selects the binding source in
			// the editor when clicked. Without one it is plain text: a link that cannot navigate still reads as clickable,
			// so offering it would advertise an action that does nothing.
			TSharedPtr<SWidget> TooltipContent;
			if (Args.OnNavigate)
			{
				TooltipContent = SNew(SHyperlink)
					.Text(Tooltip)
					.Style(FAppStyle::Get(), "DarkHyperlink")
					.OnNavigate_Lambda([OnNavigate = Args.OnNavigate, bIsEvent = Entry.bIsEventParameter, EventName = Args.EventName]()
					{
						OnNavigate(bIsEvent ? EventName : FName());
					});
			}
			else
			{
				TooltipContent = SNew(STextBlock)
					.Text(Tooltip);
			}

			TSharedRef<FCheckBoxStyle> EntryStyle = BindingMenuPrivate::MakeEntryStyle(*Entry.Desc->CachedProperty);
			TSharedRef<SToolTip> EntryTooltip = SNew(SToolTip)
				.IsInteractive(true)
				.BorderImage(FCoreStyle::Get().GetBrush("ToolTip.BrightBackground"))
				.TextMargin(FMargin(11.0f))
				.Font(FAppStyle::GetFontStyle("PropertyWindow.NormalFont"))
				[
					TooltipContent.ToSharedRef()
				];

			MenuBuilder.AddWidget(
				SNew(SBox)
				.Padding(FMargin(30.0f, 2.0f, 4.0f, 4.0f))
				[
					SNew(SCheckBox)
					.Style(&EntryStyle.Get())
					.Padding(FMargin(8.0f, 0.0f, 0.0f, 0.0f))
					.ToolTip(EntryTooltip)
					.IsChecked_Lambda([GetCurrentBinding = Args.GetCurrentBinding, BagPropName, EntryStyle]()
					{
						return GetCurrentBinding() == BagPropName ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
					})
					.OnCheckStateChanged_Lambda([GetCurrentBinding = Args.GetCurrentBinding, OnBind = Args.OnBind, BagPropName](ECheckBoxState)
					{
						// Only a different parameter rebinds, which avoids a spurious undo entry.
						const bool bIsDifferentParam = GetCurrentBinding() != BagPropName;

						// Always close the menu on click (radio button semantics), and before the edit, so a confirmation
						// the edit asks for is not shown over the open menu.
						FSlateApplication::Get().DismissAllMenus();
						if (bIsDifferentParam && OnBind)
						{
							OnBind(BagPropName);
						}
					})
					[
						SNew(STextBlock)
						.TextStyle(FAppStyle::Get(), "Menu.Label")
						.Text(FText::FromName(BagPropName))
					]
				],
				FText::GetEmpty()
			);
		};

		// The names whose binding reads the event's own parameter, then those it reads from the collection's levels, its own
		// and its ancestors', each under a heading, so the menu says which level a binding reads as a bound row's label does.
		// A collection parameter whose name the event's own parameter holds, and can drive the value with, shows under Event
		// alone, since a binding reads a name at the nearest level (see BindingUtils::FindBindingSource).
		TArray<FName> EventNames;
		TArray<FName> CollectionNames;
		for (const TPair<FName, Core::BindingUtils::FBindingSource>& Candidate : EntryMap)
		{
			(Candidate.Value.bIsEventParameter ? EventNames : CollectionNames).Add(Candidate.Key);
		}

		const auto AddSection = [&MenuBuilder, &EntryMap, &AddEntry](const FName SectionName, const FText& Heading, TArray<FName>& Names)
		{
			if (Names.IsEmpty())
			{
				return;
			}

			Algo::Sort(Names, [](const FName& A, const FName& B) { return A.LexicalLess(B); });
			MenuBuilder.BeginSection(SectionName, Heading);
			for (const FName& Name : Names)
			{
				AddEntry(Name, EntryMap[Name]);
			}
			MenuBuilder.EndSection();
		};
		AddSection("EventParameters", LOCTEXT("BindingMenu_EventParameters", "Event Parameters"), EventNames);
		AddSection("CollectionParameters", LOCTEXT("BindingMenu_CollectionParameters", "Collection Parameters"), CollectionNames);

		if (!Args.GetCurrentBinding().IsNone())
		{
			if (!EntryMap.IsEmpty())
			{
				MenuBuilder.AddMenuSeparator();
			}
			MenuBuilder.AddMenuEntry(
				LOCTEXT("RemoveBinding", "Remove Binding"),
				FText::GetEmpty(),
				FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.X"),
				FUIAction(FExecuteAction::CreateLambda([OnUnbind = Args.OnUnbind]()
				{
					if (OnUnbind)
					{
						OnUnbind();
					}
				}))
			);
		}

		return MenuBuilder.MakeWidget();
	}

	EParameterLevel FindParameterLevel(const Core::FSubsonicEventCollectionDefinition& CollectionDef, FName EventName, FName ParameterName, const FProperty* TargetProperty)
	{
		EParameterLevel Level = EParameterLevel::None;
		BindingMenuPrivate::FindParameterSource(CollectionDef, EventName, ParameterName, TargetProperty, Level);
		return Level;
	}

	TSharedRef<SWidget> MakeButtonFace(TAttribute<bool> IsBound)
	{
		constexpr float IconSize = 16.0f;
		const ISlateStyle* SubsonicStyle = FSlateStyleRegistry::FindSlateStyle("SubsonicStyle");
		const UE::SoundContainer::Editor::FWaveformLaneStyle* LaneStyle = SubsonicStyle ? &SubsonicStyle->GetWidgetStyle<UE::SoundContainer::Editor::FWaveformLaneStyle>("SubsonicEditor.WaveformLane") : &UE::SoundContainer::Editor::FWaveformLaneStyle::GetDefault();

		return SNew(SBorder)
			.BorderImage(&LaneStyle->BindButtonBrush)
			.BorderBackgroundColor_Lambda([IsBound, LaneStyle]()
			{
				return FSlateColor(IsBound.Get() ? LaneStyle->BoundColor : FLinearColor::Transparent);
			})
			.Padding(3.0f)
			[
				SNew(SImage)
				.Image_Lambda([IsBound]()
				{
					return UE::SoundContainer::Editor::GetBindButtonIcon(IsBound.Get());
				})
				.DesiredSizeOverride(FVector2D(IconSize, IconSize))
				.ColorAndOpacity_Lambda([IsBound, LaneStyle]()
				{
					return IsBound.Get() ? FSlateColor(LaneStyle->BoundIconColor) : FSlateColor::UseForeground();
				})
			];
	}

	void SeedBoundValues(const Core::FSubsonicEventCollectionDefinition& CollectionDef, FName EventName, Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct)
	{
		Core::BindingUtils::SeedBindings(CollectionDef, CollectionDef.FindEffectiveEvent(EventName), Action, ActionStruct);
	}
} // namespace UE::Subsonic::Editor::BindingMenu

#undef LOCTEXT_NAMESPACE
