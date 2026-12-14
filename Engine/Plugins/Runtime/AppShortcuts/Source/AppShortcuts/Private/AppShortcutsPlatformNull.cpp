// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AppShortcutsPlatform.h"
#include "Misc/EnumRange.h"

#if !PLATFORM_ANDROID && !PLATFORM_IOS

/** Desktop/editor: no OS shortcuts. Every placement resolves Unsupported so callers exercise their failure path. */
class FAppShortcutsPlatformNull final : public IAppShortcutsPlatform
{
public:
	virtual void RequestAdd(const FAppShortcutRequest& Request) override
	{
		for (EAppShortcutPlacement Placement : MakeFlagsRange(Request.GetPlacement()))
		{
			FAppShortcutResult& Result = Queued.AddDefaulted_GetRef();
			Result.Id = Request.Id;
			Result.Outcome = EAppShortcutOutcome::Unsupported;
			Result.Placement = static_cast<uint8>(Placement);
			Result.Detail = TEXT("null_platform");
		}
		UE::AppShortcuts::NotifyEventsAvailable();
	}

	virtual EAppShortcutPresence GetPresence(const FString& Id) const override
	{
		return EAppShortcutPresence::Unknown;
	}

	virtual EAppShortcutAvailability GetAvailability(EAppShortcutPlacement Placement) const override
	{
		return EAppShortcutAvailability::Unsupported;
	}

	virtual bool Update(const FAppShortcutRecord& Record, const FAppShortcutIcon& Icon) override
	{
		return false;
	}

	virtual bool Remove(const FString& Id, EAppShortcutPlacement Placements) override
	{
		return true;
	}

	virtual int64 Poll(int64 AfterSeq, TArray<FAppShortcutResult>& OutResults, TArray<FAppShortcutLaunch>& OutLaunches) override
	{
		OutResults.Append(MoveTemp(Queued));
		Queued.Reset();
		return 0;
	}

private:
	TArray<FAppShortcutResult> Queued;
};

TSharedPtr<IAppShortcutsPlatform> CreateAppShortcutsPlatform()
{
	return MakeShared<FAppShortcutsPlatformNull>();
}

#endif
