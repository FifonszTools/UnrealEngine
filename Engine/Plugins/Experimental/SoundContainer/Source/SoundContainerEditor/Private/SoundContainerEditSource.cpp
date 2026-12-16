// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SoundContainerEditSource.h"

#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "PropertyHandle.h"
#include "ScopedTransaction.h"
#include "SoundContainer.h"
#include "SoundContainerEditorHooks.h"
#include "UObject/PropertyPortFlags.h"

#define LOCTEXT_NAMESPACE "SoundContainerEditSource"


namespace UE::SoundContainer::Editor
{
	namespace SoundContainerEditSourcePrivate
	{
		// One edit of the containers a property handle holds, in a transaction. Each write works on a copy of each object's
		// container and sets every object's own value through the handle, a drag's steps as Interactive changes.
		class FPropertySoundContainerEdit final : public ISoundContainerEdit
		{
		public:
			FPropertySoundContainerEdit(const TSharedRef<IPropertyHandle>& InPropertyHandle, const FText& Description, const FSoundContainerRules& InRules)
				: PropertyHandle(InPropertyHandle)
				, Rules(InRules)
				, Transaction(Description)
			{
			}

			virtual ~FPropertySoundContainerEdit() override
			{
				// A drag's last step goes out again as a finished change, which closes the drag, as a slider's release does. The
				// handle can stop resolving before then, as when the panel rebuilds its rows.
				if (!InteractiveValues.IsEmpty() && PropertyHandle->IsValidHandle())
				{
					PropertyHandle->SetPerObjectValues(InteractiveValues, EPropertyValueSetFlags::DefaultFlags);
				}

				// If nothing was written, then the edit leaves no undo entry.
				if (!bHasWritten)
				{
					Transaction.Cancel();
				}
			}

			virtual bool Write(TFunctionRef<void(FSoundContainer& Sounds, const CardModel::FContainerView& View)> WriteSounds, const ESoundContainerEditStep Step) override
			{
				if (!PropertyHandle->IsValidHandle())
				{
					return false;
				}

				// One value per object the panel shows, in the order the handle sets them.
				TArray<const void*> RawData;
				PropertyHandle->AccessRawData(RawData);
				if (RawData.IsEmpty() || RawData.Contains(nullptr))
				{
					return false;
				}

				TArray<FString> Values;
				Values.Reserve(RawData.Num());
				for (const void* Data : RawData)
				{
					FSoundContainer Sounds = *static_cast<const FSoundContainer*>(Data);
					WriteSounds(Sounds, CardModel::FContainerView(Sounds, &Rules, NAME_None, CardModel::FContainerBindings()));

					// The value is its own default, so every property is written out. Against no default, a value that is zero
					// or empty, as an emptied entry list or One Shot, is left out and keeps the old value on import.
					FSoundContainer::StaticStruct()->ExportText(Values.AddDefaulted_GetRef(), &Sounds, &Sounds, nullptr, PPF_None, nullptr);
				}

				const bool bIsInteractive = Step == ESoundContainerEditStep::Interactive;
				const EPropertyValueSetFlags::Type Flags = bIsInteractive ? EPropertyValueSetFlags::InteractiveChange : EPropertyValueSetFlags::DefaultFlags;
				if (PropertyHandle->SetPerObjectValues(Values, Flags) != FPropertyAccess::Success)
				{
					return false;
				}

				bHasWritten = true;
				InteractiveValues = bIsInteractive ? MoveTemp(Values) : TArray<FString>();
				return true;
			}

		private:
			TSharedRef<IPropertyHandle> PropertyHandle;

			// The rules the containers the handle holds play under (see FPropertySoundContainerSource::GetRules).
			const FSoundContainerRules& Rules;

			FScopedTransaction Transaction;

			// The last Interactive step's values, which the edit's end sends again as its change.
			TArray<FString> InteractiveValues;

			bool bHasWritten = false;
		};
	} // namespace SoundContainerEditSourcePrivate

	void FSoundContainerEditSource::ForEachContainerView(TFunctionRef<void(const CardModel::FContainerView& View)> Visit) const
	{
		if (const TOptional<CardModel::FContainerView> View = FindContainerView())
		{
			Visit(*View);
		}
	}

	void FSoundContainerEditSource::SetPlaybackMode(const ESoundContainerPlaybackMode Mode) const
	{
		using namespace CardModel;

		// A container a binding supplies whole keeps its own.
		const auto TakesMode = [Mode](const FContainerView& View)
		{
			return View.Sounds.PlaybackMode != Mode && !IsContainerBound(View);
		};

		bool bChangesAny = false;
		ForEachContainerView([&TakesMode, &bChangesAny](const FContainerView& View)
		{
			bChangesAny |= TakesMode(View);
		});
		if (!bChangesAny)
		{
			return;
		}

		if (const TUniquePtr<ISoundContainerEdit> Edit = BeginEdit(LOCTEXT("SetPlaybackModeTransaction", "Set Playback Mode")))
		{
			Edit->Write([&TakesMode, Mode](FSoundContainer& Sounds, const FContainerView& View)
			{
				if (TakesMode(View))
				{
					Sounds.PlaybackMode = Mode;
				}
			}, ESoundContainerEditStep::Final);
		}
	}

	FText FSoundContainerEditSource::GetReadOnlyToolTip() const
	{
		return FText::GetEmpty();
	}

	FText FSoundContainerEditSource::DescribeKnobBinding(const CardModel::FKnobTarget& Target) const
	{
		return FText::GetEmpty();
	}

	FName FSoundContainerEditSource::FindKnobBinding(const CardModel::FKnobTarget& Target) const
	{
		return NAME_None;
	}

	bool FSoundContainerEditSource::CanBindKnob(const CardModel::FKnobTarget& Target) const
	{
		return false;
	}

	FText FSoundContainerEditSource::FindKnobBindBlockedReason(const CardModel::FKnobTarget& Target) const
	{
		return FText::GetEmpty();
	}

	TSharedPtr<SWidget> FSoundContainerEditSource::MakeKnobBindButton(const CardModel::FKnobTarget& Target, TFunction<bool()> IsHoverSpaceHovered) const
	{
		return nullptr;
	}

	TSharedPtr<SWidget> FSoundContainerEditSource::MakeKnobBindingMenu(const CardModel::FKnobTarget& Target) const
	{
		return nullptr;
	}

	TSharedPtr<SWidget> FSoundContainerEditSource::MakeWaveBindButton(int32 EntryIndex, TFunction<bool()> IsLaneHovered) const
	{
		return nullptr;
	}

	bool FSoundContainerEditSource::CanEditKnob(const CardModel::FKnobTarget& Target) const
	{
		const TOptional<CardModel::FContainerView> View = FindContainerView();
		return View && CanEditKnobOf(*View, Target);
	}

	bool FSoundContainerEditSource::CanEditKnobRandomization(const CardModel::FKnobTarget& Target) const
	{
		const TOptional<CardModel::FContainerView> View = FindContainerView();
		return View && CanEditKnobRandomizationOf(*View, Target);
	}

	bool FSoundContainerEditSource::CanEditKnobOf(const CardModel::FContainerView& View, const CardModel::FKnobTarget& Target) const
	{
		using namespace CardModel;

		return !IsReadOnly() && IsKnobApplied(View, Target.Knob) && !IsKnobBound(View, Target) && !IsKnobHeldAtDefault(View, Target);
	}

	bool FSoundContainerEditSource::CanEditKnobRandomizationOf(const CardModel::FContainerView& View, const CardModel::FKnobTarget& Target) const
	{
		using namespace CardModel;

		return !IsReadOnly() && CanRandomizeKnob(Target) && IsKnobApplied(View, Target.Knob) && !IsContainerBound(View) && !IsKnobHeldAtDefault(View, Target);
	}

	void FSoundContainerEditSource::ResetKnob(const CardModel::FKnobTarget& Target, const CardModel::FKnobSpec& Spec) const
	{
		using namespace CardModel;

		// If the value can randomize, then its randomizing goes back to its default too: off, with no offset, so the knob returns
		// to its value alone. A value the knob cannot edit, such as one a binding drives, keeps it, and each container keeps the
		// default within its own window.
		const auto GetDefaultValue = [&Spec, &Target](const FContainerView& View)
		{
			return ClampKnobToWindow(Spec, GetEditableEntryTimes(View, Target.EntryIndex), ClampKnobValue(Spec, GetKnobDefaultValue(Target.Knob)));
		};
		const auto ResetsValue = [this, &Target, &GetDefaultValue](const FContainerView& View)
		{
			return CanEditKnobOf(View, Target) && ReadKnobValue(View.Sounds, Target) != GetDefaultValue(View);
		};
		const auto ResetsRandomizing = [this, &Target](const FContainerView& View)
		{
			return CanEditKnobRandomizationOf(View, Target) && IsKnobRandomized(View.Sounds, Target);
		};

		bool bResetsAny = false;
		ForEachContainerView([&ResetsValue, &ResetsRandomizing, &bResetsAny](const FContainerView& View)
		{
			bResetsAny |= ResetsValue(View) || ResetsRandomizing(View);
		});
		if (!bResetsAny)
		{
			return;
		}

		if (const TUniquePtr<ISoundContainerEdit> Edit = BeginEdit(FText::Format(LOCTEXT("ResetKnobTransaction", "Reset {0}"), Spec.Caption)))
		{
			Edit->Write([&Target, &GetDefaultValue, &ResetsValue, &ResetsRandomizing](FSoundContainer& Sounds, const FContainerView& View)
			{
				// Weighed before either write, as both read the container the writes change.
				const bool bResetsValue = ResetsValue(View);
				const bool bResetsRandomizing = ResetsRandomizing(View);
				const float DefaultValue = GetDefaultValue(View);
				if (bResetsValue)
				{
					WriteKnobValue(Sounds, Target, DefaultValue);
				}
				if (bResetsRandomizing)
				{
					WriteKnobRandomized(Sounds, Target, false);
				}
			}, ESoundContainerEditStep::Final);
		}
	}

	void FSoundContainerEditSource::SetKnobRandomOffset(const CardModel::FKnobTarget& Target, const float Offset) const
	{
		using namespace CardModel;

		const float NewOffset = FMath::Max(0.0f, Offset);
		const auto TakesOffset = [this, &Target, NewOffset](const FContainerView& View)
		{
			return IsKnobRandomized(View.Sounds, Target) && CanEditKnobRandomizationOf(View, Target) && ReadKnobRandomOffset(View.Sounds, Target) != NewOffset;
		};

		bool bChangesAny = false;
		ForEachContainerView([&TakesOffset, &bChangesAny](const FContainerView& View)
		{
			bChangesAny |= TakesOffset(View);
		});
		if (!bChangesAny)
		{
			return;
		}

		if (const TUniquePtr<ISoundContainerEdit> Edit = BeginEdit(FText::Format(LOCTEXT("SetKnobRandomOffsetTransaction", "Set {0} Random Offset"), GetKnobSpec(Target.Knob, 0.0f).Caption)))
		{
			Edit->Write([&Target, &TakesOffset, NewOffset](FSoundContainer& Sounds, const FContainerView& View)
			{
				if (TakesOffset(View))
				{
					WriteKnobRandomOffset(Sounds, Target, NewOffset);
				}
			}, ESoundContainerEditStep::Final);
		}
	}

	void FSoundContainerEditSource::SetKnobRandomized(const CardModel::FKnobTarget& Target, const bool bRandomize) const
	{
		using namespace CardModel;

		const auto TakesRandomizing = [this, &Target, bRandomize](const FContainerView& View)
		{
			return CanEditKnobRandomizationOf(View, Target) && IsKnobRandomized(View.Sounds, Target) != bRandomize;
		};

		bool bChangesAny = false;
		ForEachContainerView([&TakesRandomizing, &bChangesAny](const FContainerView& View)
		{
			bChangesAny |= TakesRandomizing(View);
		});
		if (!bChangesAny)
		{
			return;
		}

		const FText Caption = GetKnobSpec(Target.Knob, 0.0f).Caption;
		const FText Description = bRandomize
			? FText::Format(LOCTEXT("RandomizeKnobTransaction", "Randomize {0}"), Caption)
			: FText::Format(LOCTEXT("StopRandomizingKnobTransaction", "Stop Randomizing {0}"), Caption);
		if (const TUniquePtr<ISoundContainerEdit> Edit = BeginEdit(Description))
		{
			Edit->Write([&Target, &TakesRandomizing, bRandomize](FSoundContainer& Sounds, const FContainerView& View)
			{
				if (TakesRandomizing(View))
				{
					WriteKnobRandomized(Sounds, Target, bRandomize);
				}
			}, ESoundContainerEditStep::Final);
		}
	}

	void FSoundContainerEditSource::SetKnobValue(const CardModel::FKnobTarget& Target, const CardModel::FKnobSpec& Spec, const float Value) const
	{
		using namespace CardModel;

		// Each container keeps the value within its own window. One whose value a binding drives keeps that, and one whose
		// settings leave the value out, as a loop leaves out its window's end, keeps its own.
		const auto GetKnobValue = [&Spec, &Target, Value](const FContainerView& View)
		{
			return ClampKnobToWindow(Spec, GetEditableEntryTimes(View, Target.EntryIndex), ClampKnobValue(Spec, Value));
		};
		const auto TakesValue = [&Target, &GetKnobValue](const FContainerView& View)
		{
			return IsKnobApplied(View, Target.Knob) && !IsKnobBound(View, Target) && ReadKnobValue(View.Sounds, Target) != GetKnobValue(View);
		};

		bool bChangesAny = false;
		ForEachContainerView([&TakesValue, &bChangesAny](const FContainerView& View)
		{
			bChangesAny |= TakesValue(View);
		});
		if (!bChangesAny)
		{
			return;
		}

		if (const TUniquePtr<ISoundContainerEdit> Edit = BeginEdit(FText::Format(LOCTEXT("SetKnobTransaction", "Set {0}"), Spec.Caption)))
		{
			Edit->Write([&Target, &GetKnobValue, &TakesValue](FSoundContainer& Sounds, const FContainerView& View)
			{
				if (TakesValue(View))
				{
					WriteKnobValue(Sounds, Target, GetKnobValue(View));
				}
			}, ESoundContainerEditStep::Final);
		}
	}

	void FSoundContainerEditSource::DragKnobValue(const CardModel::FKnobTarget& Target, const CardModel::FKnobSpec& Spec, const float Value)
	{
		using namespace CardModel;

		// Each container keeps the value within its own window, and one that leaves the value out or whose value a binding drives
		// keeps its own, as SetKnobValue weighs them.
		const auto GetKnobValue = [&Spec, &Target, Value](const FContainerView& View)
		{
			return ClampKnobToWindow(Spec, GetEditableEntryTimes(View, Target.EntryIndex), ClampKnobValue(Spec, Value));
		};
		const auto TakesValue = [&Target](const FContainerView& View)
		{
			return IsKnobApplied(View, Target.Knob) && !IsKnobBound(View, Target);
		};

		if (!PendingDragEdit.IsValid())
		{
			// Opened by the first change, so a press that moves nothing leaves no undo entry.
			bool bChangesAny = false;
			ForEachContainerView([&Target, &GetKnobValue, &TakesValue, &bChangesAny](const FContainerView& View)
			{
				bChangesAny |= TakesValue(View) && ReadKnobValue(View.Sounds, Target) != GetKnobValue(View);
			});
			if (!bChangesAny)
			{
				return;
			}

			const TOptional<FContainerView> View = FindContainerView();
			PendingDragStartValue = View ? ReadKnobValue(View->Sounds, Target) : GetKnobDefaultValue(Target.Knob);
			PendingDragEdit = BeginEdit(FText::Format(LOCTEXT("SetKnobTransaction", "Set {0}"), Spec.Caption));
			if (!PendingDragEdit.IsValid())
			{
				return;
			}
		}

		PendingDragEdit->Write([&Target, &GetKnobValue, &TakesValue](FSoundContainer& Sounds, const FContainerView& View)
		{
			if (TakesValue(View))
			{
				WriteKnobValue(Sounds, Target, GetKnobValue(View));
			}
		}, ESoundContainerEditStep::Interactive);
	}

	bool FSoundContainerEditSource::BeginKnobOffsetDrag(const CardModel::FKnobTarget& Target, const CardModel::FKnobSpec& Spec)
	{
		using namespace CardModel;

		if (PendingOffsetDrag.IsSet() || PendingDragEdit.IsValid())
		{
			return PendingOffsetDrag.IsSet();
		}

		const TOptional<FContainerView> View = FindContainerView();
		if (!View || !CanEditKnobRandomizationOf(*View, Target) || IsKnobBypassed(Spec, ReadKnobValue(View->Sounds, Target)))
		{
			return false;
		}

		// The drag starts from the value's own arc position, where the knob anchors it, rather than from where the drag's first
		// report puts the knob, which already holds the first movement.
		const float Value = ReadKnobValue(View->Sounds, Target);
		const float Offset = IsKnobRandomized(View->Sounds, Target) ? ReadKnobRandomOffset(View->Sounds, Target) : 0.0f;
		PendingOffsetDrag = FPendingOffsetDrag
		{
			.UpperArcAtPress = KnobValueToArcPosition(Spec, Value + Offset),
			.DragArcAtPress = KnobValueToArcPosition(Spec, Value)
		};
		return true;
	}

	void FSoundContainerEditSource::DragKnobOffset(const CardModel::FKnobTarget& Target, const CardModel::FKnobSpec& Spec, const float ArcPosition)
	{
		using namespace CardModel;

		const TOptional<FContainerView> View = FindContainerView();
		if (!View || !PendingOffsetDrag.IsSet())
		{
			return;
		}

		// The top of the span follows the drag from where it stood as the drag began, so the band's end moves with the mouse.
		const float UpperArcPosition = FMath::Clamp(PendingOffsetDrag->UpperArcAtPress + (ArcPosition - PendingOffsetDrag->DragArcAtPress), 0.0f, 1.0f);
		const float Offset = ArcPositionToKnobRandomOffset(Spec, ReadKnobValue(View->Sounds, Target), UpperArcPosition);
		const auto TakesOffset = [this, &Target, Offset](const FContainerView& EachView)
		{
			return CanEditKnobRandomizationOf(EachView, Target) && !(IsKnobRandomized(EachView.Sounds, Target) && ReadKnobRandomOffset(EachView.Sounds, Target) == Offset);
		};

		if (!PendingDragEdit.IsValid())
		{
			// Opened by the first change, so a press that moves nothing leaves no undo entry.
			bool bChangesAny = false;
			ForEachContainerView([&TakesOffset, &bChangesAny](const FContainerView& EachView)
			{
				bChangesAny |= TakesOffset(EachView);
			});
			if (!bChangesAny)
			{
				return;
			}

			PendingDragEdit = BeginEdit(FText::Format(LOCTEXT("SetKnobRandomOffsetTransaction", "Set {0} Random Offset"), Spec.Caption));
			if (!PendingDragEdit.IsValid())
			{
				return;
			}
		}

		// An Alt drag of a value that does not randomize yet turns randomizing on in the same edit.
		PendingDragEdit->Write([&Target, &TakesOffset, Offset](FSoundContainer& Sounds, const FContainerView& EachView)
		{
			if (TakesOffset(EachView))
			{
				WriteKnobRandomized(Sounds, Target, true);
				WriteKnobRandomOffset(Sounds, Target, Offset);
			}
		}, ESoundContainerEditStep::Interactive);
	}

	float FSoundContainerEditSource::GetDragStartValue(const CardModel::FKnobTarget& Target) const
	{
		if (PendingDragEdit.IsValid())
		{
			return PendingDragStartValue;
		}

		const TOptional<CardModel::FContainerView> View = FindContainerView();
		return View ? CardModel::ReadKnobValue(View->Sounds, Target) : CardModel::GetKnobDefaultValue(Target.Knob);
	}

	void FSoundContainerEditSource::EndDrag()
	{
		PendingDragEdit.Reset();
		PendingOffsetDrag.Reset();
	}

	bool FSoundContainerEditSource::IsDragging() const
	{
		return PendingDragEdit.IsValid();
	}

	bool FSoundContainerEditSource::IsDraggingKnobOffset() const
	{
		return PendingOffsetDrag.IsSet();
	}

	FPropertySoundContainerSource::FPropertySoundContainerSource(const TSharedRef<IPropertyHandle>& InPropertyHandle)
		: PropertyHandle(InPropertyHandle)
	{
	}

	TOptional<CardModel::FContainerView> FPropertySoundContainerSource::FindContainerView() const
	{
		const TArray<FSoundContainer*> Containers = GetContainers();
		if (Containers.IsEmpty())
		{
			return { };
		}
		return CardModel::FContainerView(*Containers[0], &GetRules(), NAME_None, CardModel::FContainerBindings());
	}

	void FPropertySoundContainerSource::ForEachContainerView(TFunctionRef<void(const CardModel::FContainerView& View)> Visit) const
	{
		const FSoundContainerRules& Rules = GetRules();
		for (const FSoundContainer* Sounds : GetContainers())
		{
			Visit(CardModel::FContainerView(*Sounds, &Rules, NAME_None, CardModel::FContainerBindings()));
		}
	}

	bool FPropertySoundContainerSource::IsReadOnly() const
	{
		return !PropertyHandle->IsValidHandle() || PropertyHandle->IsEditConst();
	}

	TUniquePtr<ISoundContainerEdit> FPropertySoundContainerSource::BeginEdit(const FText& Description) const
	{
		if (IsReadOnly())
		{
			return nullptr;
		}

		return MakeUnique<SoundContainerEditSourcePrivate::FPropertySoundContainerEdit>(PropertyHandle, Description, GetRules());
	}

	TArray<FSoundContainer*> FPropertySoundContainerSource::GetContainers() const
	{
		TArray<FSoundContainer*> Containers;

		// A handle that no longer resolves would pass a null node on from AccessRawData.
		if (!PropertyHandle->IsValidHandle())
		{
			return Containers;
		}

		TArray<void*> RawData;
		PropertyHandle->AccessRawData(RawData);
		for (void* Data : RawData)
		{
			if (Data)
			{
				Containers.Add(static_cast<FSoundContainer*>(Data));
			}
		}
		return Containers;
	}

	const FSoundContainerRules& FPropertySoundContainerSource::GetRules() const
	{
		// The path to the container from each UStruct around it, outward: "Container" from the UStruct that declares it, then
		// "Sound.Container" from the one that declares Sound, and so on. An array element adds its index to its array's name.
		FString Path;
		for (TSharedPtr<IPropertyHandle> Handle = PropertyHandle; Handle.IsValid() && Handle->IsValidHandle(); Handle = Handle->GetParentHandle())
		{
			const FProperty* Property = Handle->GetProperty();
			if (!Property)
			{
				break;
			}

			if (Handle->GetIndexInArray() != INDEX_NONE)
			{
				Path = FString::Printf(TEXT("[%d]"), Handle->GetIndexInArray()) + (Path.IsEmpty() || Path.StartsWith(TEXT("[")) ? Path : TEXT(".") + Path);
				continue;
			}

			Path = Property->GetName() + (Path.IsEmpty() || Path.StartsWith(TEXT("[")) ? Path : TEXT(".") + Path);
			if (const UStruct* OwnerStruct = Property->GetOwnerStruct())
			{
				// If a registration names this UStruct and path, then its rules apply, since it holds the container there.
				const FSoundContainerRules& Rules = FindRules(*OwnerStruct, FName(Path));
				if (&Rules != &GetDefaultRules())
				{
					return Rules;
				}
			}
		}
		return GetDefaultRules();
	}
} // namespace UE::SoundContainer::Editor

#undef LOCTEXT_NAMESPACE
