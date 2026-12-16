// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerbToolsetWorld.h"

#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Kismet/KismetSystemLibrary.h"
#include "UObject/Package.h"

DEFINE_LOG_CATEGORY(LogVerbToolset);

namespace UE::VerbToolset
{
	const TCHAR* NoPlayWorldNote = TEXT("no PIE/Game world in this editor process; start PIE");

	namespace Private
	{
		// Game thread only, like every tool.
		static FScopedToolErrorCapture* GActiveErrorCapture = nullptr;

		static const TCHAR* WorldTypeToString(const EWorldType::Type WorldType)
		{
			switch (WorldType)
			{
			case EWorldType::None: return TEXT("None");
			case EWorldType::Game: return TEXT("Game");
			case EWorldType::Editor: return TEXT("Editor");
			case EWorldType::PIE: return TEXT("PIE");
			case EWorldType::EditorPreview: return TEXT("EditorPreview");
			case EWorldType::GamePreview: return TEXT("GamePreview");
			case EWorldType::GameRPC: return TEXT("GameRPC");
			case EWorldType::Inactive: return TEXT("Inactive");
			default: return TEXT("Unknown");
			}
		}

		static const TCHAR* NetModeToString(const ENetMode NetMode)
		{
			switch (NetMode)
			{
			case NM_Standalone: return TEXT("Standalone");
			case NM_DedicatedServer: return TEXT("DedicatedServer");
			case NM_ListenServer: return TEXT("ListenServer");
			case NM_Client: return TEXT("Client");
			default: return TEXT("Unknown");
			}
		}
	}

	bool IsPlayWorld(const UWorld* World)
	{
		return World && (World->WorldType == EWorldType::PIE || World->WorldType == EWorldType::Game);
	}

	UWorld* ResolvePlayWorld(UWorld* World, FString& OutNote)
	{
		if (World)
		{
			const EWorldType::Type WorldType = World->WorldType;
			if (WorldType != EWorldType::PIE && WorldType != EWorldType::Game && WorldType != EWorldType::Editor)
			{
				RaiseToolError(FString::Printf(TEXT("World %s is not a PIE, Game or Editor world; pass one of those."),
					*DescribeWorld(World)));
				return nullptr;
			}
			return World;
		}

		UWorld* AuthorityPlayWorld = nullptr;
		UWorld* AnyPieWorld = nullptr;
		UWorld* AnyGameWorld = nullptr;
		if (GEngine)
		{
			for (const FWorldContext& Context : GEngine->GetWorldContexts())
			{
				UWorld* const ContextWorld = Context.World();
				if (!ContextWorld || !IsPlayWorld(ContextWorld) || ContextWorld->bIsTearingDown)
				{
					continue;
				}

				if (!AuthorityPlayWorld && ContextWorld->GetNetMode() != NM_Client)
				{
					AuthorityPlayWorld = ContextWorld;
				}
				if (ContextWorld->WorldType == EWorldType::PIE && !AnyPieWorld)
				{
					AnyPieWorld = ContextWorld;
				}
				if (ContextWorld->WorldType == EWorldType::Game && !AnyGameWorld)
				{
					AnyGameWorld = ContextWorld;
				}
			}
		}

		UWorld* const Resolved = AuthorityPlayWorld ? AuthorityPlayWorld : AnyPieWorld ? AnyPieWorld : AnyGameWorld;
		if (!Resolved)
		{
			OutNote = NoPlayWorldNote;
		}
		return Resolved;
	}

	FVerbToolsetWorldInfo MakeWorldInfo(const UWorld* World)
	{
		FVerbToolsetWorldInfo Info;
		if (World)
		{
			Info.WorldPath = World->GetPathName();
			Info.WorldName = World->GetName();
			Info.PIEInstanceId = World->WorldType == EWorldType::PIE ? World->GetOutermost()->GetPIEInstanceID() : INDEX_NONE;
			Info.WorldType = Private::WorldTypeToString(World->WorldType);
			Info.NetMode = Private::NetModeToString(World->GetNetMode());
		}
		return Info;
	}

	FString DescribeWorld(const UWorld* World)
	{
		if (!World)
		{
			return TEXT("none");
		}
		const FVerbToolsetWorldInfo Info = MakeWorldInfo(World);
		return Info.PIEInstanceId != INDEX_NONE
			? FString::Printf(TEXT("'%s' (%s, %s, PIE instance %d)"), *Info.WorldPath, *Info.WorldType, *Info.NetMode, Info.PIEInstanceId)
			: FString::Printf(TEXT("'%s' (%s, %s)"), *Info.WorldPath, *Info.WorldType, *Info.NetMode);
	}

	void RaiseToolError(const FString& Message)
	{
		if (FScopedToolErrorCapture* Capture = Private::GActiveErrorCapture)
		{
			UE_LOGF(LogVerbToolset, Display, "Tool error (captured): %ls", *Message);
			Capture->Errors.Add(Message);
			return;
		}

		UE_LOGF(LogVerbToolset, Warning, "%ls", *Message);
		UKismetSystemLibrary::RaiseScriptError(Message);
	}

	FScopedToolErrorCapture::FScopedToolErrorCapture()
		: Previous(Private::GActiveErrorCapture)
	{
		Private::GActiveErrorCapture = this;
	}

	FScopedToolErrorCapture::~FScopedToolErrorCapture()
	{
		Private::GActiveErrorCapture = Previous;
	}

	bool FScopedToolErrorCapture::Contains(const FString& Substring) const
	{
		return Errors.ContainsByPredicate([&Substring](const FString& Error)
		{
			return Error.Contains(Substring, ESearchCase::IgnoreCase);
		});
	}
}
