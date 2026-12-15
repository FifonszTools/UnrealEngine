// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Internationalization/Text.h"

namespace UE::UnrealCanvasBridge
{
	/** One entry of a "<tag> plan <json>" line: an item this run will install or report as already installed. */
	struct UNREALCANVASBRIDGE_API FUnrealCanvasInstallPlanItem
	{
		/** Manifest item id. Matches [A-Za-z0-9._-]+. */
		FString Id;

		/** String Table the label lives in ("ns"), and its key there ("key"). */
		FString Namespace;
		FString Key;

		/** English label, shown when the String Table has no entry for Key. */
		FString Label;

		/** Download size for this platform. Never negative. */
		int64 Bytes = 0;
	};

	/** What an install event line says. Each one names the verb it was parsed from. */
	enum class EUnrealCanvasInstallEventType : uint8
	{
		Plan,
		ItemStart,
		ItemBytes,
		ItemDone,
		ItemSkipped,
		ItemFailed,
	};

	/** One parsed "<tag> plan ..." or "<tag> item ..." line. See TryParseInstallEvent. */
	struct UNREALCANVASBRIDGE_API FUnrealCanvasInstallEvent
	{
		EUnrealCanvasInstallEventType Type = EUnrealCanvasInstallEventType::Plan;

		/** The item an item event is about. Empty for Plan. */
		FString ItemId;

		/** ItemBytes only. */
		int64 BytesDone = 0;
		int64 BytesTotal = 0;

		/** ItemFailed only: the runner's English diagnostic, possibly empty. */
		FString Message;

		/** Plan only, in install order. */
		TArray<FUnrealCanvasInstallPlanItem> PlanItems;
	};

	/** How a line of installer output was read. */
	enum class EUnrealCanvasInstallLineKind : uint8
	{
		/** Not an install event: untagged output, or a progress line. The caller handles it as before. */
		NotEvent,
		/** A well-formed plan or item event, written to OutEvent. */
		Event,
		/** Tagged, but with an unknown verb or malformed. Already logged at Verbose; the caller drops it. */
		Ignored,
	};

	/** One row of the install checklist. */
	struct UNREALCANVASBRIDGE_API FUnrealCanvasInstallChecklistItem
	{
		enum class EState : uint8
		{
			/** Planned, and the runner has not started it. */
			Pending,
			Downloading,
			Installed,
			/** Already installed and verified, so nothing was downloaded. */
			AlreadyInstalled,
			Failed,
		};

		FUnrealCanvasInstallPlanItem PlanItem;

		/** The String Table entry when the table has the key, else the plan's label. Resolved once, when
		 *  the plan arrives. A String Table text follows culture changes by itself. */
		FText DisplayLabel;

		EState State = EState::Pending;

		/** From the latest "bytes" event. */
		int64 BytesDone = 0;
		int64 BytesTotal = 0;

		/** Failed only. The runner's diagnostic, or a localized reason when the run ended first. */
		FText FailureMessage;

		bool IsFinished() const
		{
			return State == EState::Installed || State == EState::AlreadyInstalled || State == EState::Failed;
		}

		/** The size to show: the plan's, else the total the runner reported. */
		int64 GetDisplaySize() const
		{
			return PlanItem.Bytes > 0 ? PlanItem.Bytes : BytesTotal;
		}

		/** 0..1 while Downloading, 1 once Installed or AlreadyInstalled, 0 otherwise. */
		float GetProgress() const;
	};

	/**
	 * The per-item state of one installer run, fed from its plan and item events.
	 *
	 * Empty until a plan arrives. A server that predates the plan event never sends one, so the
	 * checklist stays empty for it and every item event it would otherwise apply is dropped.
	 * Each item moves forward only: Pending, then Downloading, then one terminal state, which is final.
	 */
	class UNREALCANVASBRIDGE_API FUnrealCanvasInstallChecklist
	{
	public:
		/** Back to no plan, ready for another run. */
		void Reset();

		/** Fold one event in. @return True when it changed the checklist. */
		bool ApplyEvent(const FUnrealCanvasInstallEvent& Event);

		/**
		 * The runner exited. An item it left Pending or Downloading gets a terminal state, as the
		 * Details list's FinishDownloadItems decides it: after a failed run, Failed; after a successful
		 * one, Installed if it was downloading, else AlreadyInstalled.
		 */
		void MarkRunEnded(bool bRunSucceeded);

		bool HasPlan() const
		{
			return bHasPlan;
		}

		const TArray<FUnrealCanvasInstallChecklistItem>& GetItems() const
		{
			return Items;
		}

		/** Changes whenever the set of rows does (a plan arriving, or Reset), so a view knows to rebuild them. */
		uint32 GetPlanGeneration() const
		{
			return PlanGeneration;
		}

	private:
		FUnrealCanvasInstallChecklistItem* FindItem(const FString& Id);

		TArray<FUnrealCanvasInstallChecklistItem> Items;
		uint32 PlanGeneration = 0;
		bool bHasPlan = false;
	};

	/** Register the installer label String Table (InstallerStringTableId) from
	 *  UnrealCanvasBridge/Content/Localization/UnrealCanvasInstaller.csv, once. */
	UNREALCANVASBRIDGE_API void RegisterInstallerStringTable();

	/** The localized label for a plan item: its String Table entry when the table has the key, else its label. */
	UNREALCANVASBRIDGE_API FText GetInstallItemDisplayLabel(const FUnrealCanvasInstallPlanItem& Item);
}
