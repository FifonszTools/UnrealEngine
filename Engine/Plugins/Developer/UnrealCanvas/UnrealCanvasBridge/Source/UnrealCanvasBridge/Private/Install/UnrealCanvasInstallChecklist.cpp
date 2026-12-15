// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Install/UnrealCanvasInstallChecklist.h"

#include "Install/UnrealCanvasChildProcess.h"
#include "Internationalization/StringTableCore.h"
#include "Internationalization/StringTableRegistry.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Paths.h"
#include "UnrealCanvasExternalNames.h"

#define LOCTEXT_NAMESPACE "UnrealCanvasInstall"

namespace UE::UnrealCanvasBridge
{
	float FUnrealCanvasInstallChecklistItem::GetProgress() const
	{
		switch (State)
		{
		case EState::Downloading:
		{
			// A total of 0 means the runner does not know it yet, so fall back on the plan's size.
			const int64 Total = BytesTotal > 0 ? BytesTotal : PlanItem.Bytes;
			return Total > 0 ? FMath::Clamp(static_cast<float>(static_cast<double>(BytesDone) / static_cast<double>(Total)), 0.0f, 1.0f) : 0.0f;
		}
		case EState::Installed:
		case EState::AlreadyInstalled:
			return 1.0f;
		default:
			return 0.0f;
		}
	}

	void FUnrealCanvasInstallChecklist::Reset()
	{
		if (bHasPlan || Items.Num() > 0)
		{
			++PlanGeneration;
		}
		Items.Reset();
		bHasPlan = false;
	}

	FUnrealCanvasInstallChecklistItem* FUnrealCanvasInstallChecklist::FindItem(const FString& Id)
	{
		return Items.FindByPredicate([&Id](const FUnrealCanvasInstallChecklistItem& Item)
		{
			return Item.PlanItem.Id.Equals(Id, ESearchCase::CaseSensitive);
		});
	}

	bool FUnrealCanvasInstallChecklist::ApplyEvent(const FUnrealCanvasInstallEvent& Event)
	{
		using EState = FUnrealCanvasInstallChecklistItem::EState;

		if (Event.Type == EUnrealCanvasInstallEventType::Plan)
		{
			if (bHasPlan)
			{
				// C2 sends exactly one plan per run. A second would reorder rows under the user.
				UE_LOGF(LogUnrealCanvasInstall, Verbose, "[UnrealCanvasInstall] Ignoring a second install plan in one run.");
				return false;
			}

			bHasPlan = true;
			++PlanGeneration;
			Items.Reset(Event.PlanItems.Num());
			for (const FUnrealCanvasInstallPlanItem& PlanItem : Event.PlanItems)
			{
				FUnrealCanvasInstallChecklistItem& Item = Items.AddDefaulted_GetRef();
				Item.PlanItem = PlanItem;
				Item.DisplayLabel = GetInstallItemDisplayLabel(PlanItem);
			}
			UE_LOGF(LogUnrealCanvasInstall, Log, "[UnrealCanvasInstall] Install plan: %d item(s).", Items.Num());
			return true;
		}

		FUnrealCanvasInstallChecklistItem* Item = FindItem(Event.ItemId);
		if (!Item)
		{
			// No plan (an older runner never sends one), or an id the plan did not name.
			UE_LOGF(LogUnrealCanvasInstall, Verbose, "[UnrealCanvasInstall] Ignoring an event for unplanned item '%ls'.", *Event.ItemId);
			return false;
		}
		if (Item->IsFinished())
		{
			// Terminal states are final: a late or repeated event cannot undo what the user was shown.
			UE_LOGF(LogUnrealCanvasInstall, Verbose, "[UnrealCanvasInstall] Ignoring an event for finished item '%ls'.", *Event.ItemId);
			return false;
		}

		switch (Event.Type)
		{
		case EUnrealCanvasInstallEventType::ItemStart:
			if (Item->State == EState::Downloading)
			{
				return false;
			}
			Item->State = EState::Downloading;
			return true;

		case EUnrealCanvasInstallEventType::ItemBytes:
			Item->State = EState::Downloading;
			Item->BytesDone = Event.BytesDone;
			Item->BytesTotal = Event.BytesTotal;
			UE_LOGF(LogUnrealCanvasInstall, VeryVerbose, "[UnrealCanvasInstall] %ls: %lld of %lld bytes.",
				*Event.ItemId, Event.BytesDone, Event.BytesTotal);
			return true;

		case EUnrealCanvasInstallEventType::ItemDone:
			Item->State = EState::Installed;
			UE_LOGF(LogUnrealCanvasInstall, Log, "[UnrealCanvasInstall] %ls installed.", *Event.ItemId);
			return true;

		case EUnrealCanvasInstallEventType::ItemSkipped:
			Item->State = EState::AlreadyInstalled;
			UE_LOGF(LogUnrealCanvasInstall, Log, "[UnrealCanvasInstall] %ls already installed.", *Event.ItemId);
			return true;

		case EUnrealCanvasInstallEventType::ItemFailed:
			Item->State = EState::Failed;
			// The runner's diagnostic is English by contract. Shown as it came rather than dropped,
			// since it is the only account of what went wrong.
			Item->FailureMessage = Event.Message.IsEmpty()
				? LOCTEXT("ChecklistItemFailedNoReason", "The installer reported no reason.")
				: FText::FromString(Event.Message);
			UE_LOGF(LogUnrealCanvasInstall, Log, "[UnrealCanvasInstall] %ls failed: %ls", *Event.ItemId, *Event.Message);
			return true;

		default:
			return false;
		}
	}

	void FUnrealCanvasInstallChecklist::MarkRunEnded(bool bRunSucceeded)
	{
		using EState = FUnrealCanvasInstallChecklistItem::EState;

		for (FUnrealCanvasInstallChecklistItem& Item : Items)
		{
			if (Item.IsFinished())
			{
				continue;
			}
			if (bRunSucceeded)
			{
				// A clean exit means every item is in place, reported or not. Showing one as failed
				// under a success banner would contradict the run's own result.
				Item.State = Item.State == EState::Downloading ? EState::Installed : EState::AlreadyInstalled;
			}
			else
			{
				Item.FailureMessage = Item.State == EState::Downloading
					? LOCTEXT("ChecklistItemInterrupted", "The installer stopped before this finished downloading.")
					: LOCTEXT("ChecklistItemNotReached", "The installer stopped before it reached this.");
				Item.State = EState::Failed;
			}
		}
	}

	void RegisterInstallerStringTable()
	{
		const FName TableId(UE::UnrealCanvas::ExternalNames::InstallerStringTableId);
		if (FStringTableRegistry::Get().FindStringTable(TableId).IsValid())
		{
			return;
		}

		// LOCTABLE_FROMFILE_ENGINE rather than a path from IPluginManager, because the text gatherer reads
		// this macro's literal arguments to find the CSV: the Editor localization target's source step
		// covers Engine/Plugins/, so the table is gathered with the rest of this plugin's text. The path
		// is relative to Engine/Content/. The id and namespace must match InstallerStringTableId, which a
		// test checks; the macro takes only literals.
		LOCTABLE_FROMFILE_ENGINE("UnrealCanvasInstaller", "UnrealCanvasInstaller",
			"../Plugins/Developer/UnrealCanvas/UnrealCanvasBridge/Content/Localization/UnrealCanvasInstaller.csv");
	}

	FText GetInstallItemDisplayLabel(const FUnrealCanvasInstallPlanItem& Item)
	{
		const FText Fallback = FText::FromString(Item.Label.IsEmpty() ? Item.Id : Item.Label);

		// C3 has one table; a plan item naming another has no entry to look up.
		if (!Item.Namespace.Equals(UE::UnrealCanvas::ExternalNames::InstallerStringTableId, ESearchCase::CaseSensitive) || Item.Key.IsEmpty())
		{
			return Fallback;
		}

		RegisterInstallerStringTable();

		const FName TableId(UE::UnrealCanvas::ExternalNames::InstallerStringTableId);
		const FStringTableConstPtr Table = FStringTableRegistry::Get().FindStringTable(TableId);
		FString SourceString;
		if (!Table.IsValid() || !Table->GetSourceString(FTextKey(Item.Key), SourceString))
		{
			// An item added since the last gather, or a CSV that failed to load.
			return Fallback;
		}
		return FText::FromStringTable(TableId, Item.Key);
	}
}

#undef LOCTEXT_NAMESPACE
