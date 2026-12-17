// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "HAL/CriticalSection.h"
#include "HAL/Platform.h"
#include "Stats/Stats.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "TickableEditorObject.h"
#include "UObject/NameTypes.h"

class FMessageEndpoint;
class IAssetRegistry;
class IMessageContext;
namespace UE::Cook { class ICookOnTheFlyModule; }
namespace UE::Cook { class ICookOnTheFlyServerConnection; }
struct FAssetData;
struct FZenCookOnTheFlyRegisterServiceMessage;

class FExternalCookOnTheFlyServer
	: public FTickableEditorObject
{
public:
	FExternalCookOnTheFlyServer();
	~FExternalCookOnTheFlyServer();
	void HandleRegisterServiceMessage(const FZenCookOnTheFlyRegisterServiceMessage& Message, const TSharedRef<IMessageContext>& Context);

private:
	virtual void Tick(float DeltaSeconds) override;
	virtual bool IsTickable() const override;
	virtual TStatId GetStatId() const override { return TStatId(); }

	void AssetUpdatedOnDisk(const FAssetData& AssetData);

	UE::Cook::ICookOnTheFlyModule& CookOnTheFlyModule;
	IAssetRegistry& AssetRegistry;
	TSharedPtr<FMessageEndpoint> MessageEndpoint;
	const FString ServiceId;
	TUniquePtr<UE::Cook::ICookOnTheFlyServerConnection> CookOnTheFlyServerConnection;
	FCriticalSection AllPackagesToRecookCritical;
	TSet<FName> AllPackagesToRecook;
};
