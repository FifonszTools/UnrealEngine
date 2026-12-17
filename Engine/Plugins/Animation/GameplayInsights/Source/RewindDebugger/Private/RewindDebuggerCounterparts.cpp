// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RewindDebuggerCounterparts.h"

#include "GameFramework/Actor.h"
#include "IGameplayProvider.h"
#include "IRewindDebugger.h"

namespace UE::RewindDebugger
{

// A listen server holds authority just like a dedicated one, local player notwithstanding.
static bool IsAuthorityWorld(const FWorldInfo& WorldInfo)
{
	return WorldInfo.NetMode == FWorldInfo::ENetMode::DedicatedServer || WorldInfo.NetMode == FWorldInfo::ENetMode::ListenServer;
}

// An editor world has no connection a selection could be the other end of.
static bool IsGameplayWorld(const FWorldInfo& WorldInfo)
{
	return WorldInfo.Type == FWorldInfo::EType::Game || WorldInfo.Type == FWorldInfo::EType::PIE;
}

// FObjectInfo::Name can be null, which %ls has no defined behaviour for.
static const TCHAR* NameOrUnnamed(const TCHAR* Name)
{
	return Name != nullptr ? Name : TEXT("<unnamed>");
}

void AppendCounterpartsFromProvider(const IGameplayProvider& GameplayProvider, const double Time, TArray<::RewindDebugger::FObjectId>& InOutObjectIds)
{
	using FObjectId = ::RewindDebugger::FObjectId;

	// A recording with fewer than two gameplay worlds cannot hold a counterpart; counting worlds is cheap where the object walk below is not.
	int32 GameplayWorldCount = 0;
	GameplayProvider.EnumerateWorlds([&GameplayWorldCount](const FWorldInfo& WorldInfo)
		{
			GameplayWorldCount += IsGameplayWorld(WorldInfo) ? 1 : 0;
		});

	if (GameplayWorldCount < 2)
	{
		return;
	}

	// Match SceneGraph entities by class path to avoid an EntityFramework module dependency.
	static constexpr const TCHAR* SceneGraphBaseEntityClassPath = TEXT("/Script/Entity.BaseEntity");

	TArray<uint64, TInlineAllocator<2>> EligibleBaseClassIds;
	if (const FClassInfo* ActorClassInfo = GameplayProvider.FindClassInfo(*AActor::StaticClass()->GetPathName()))
	{
		EligibleBaseClassIds.Add(ActorClassInfo->Id);
	}
	if (const FClassInfo* BaseEntityClassInfo = GameplayProvider.FindClassInfo(SceneGraphBaseEntityClassPath))
	{
		EligibleBaseClassIds.Add(BaseEntityClassInfo->Id);
	}

	if (EligibleBaseClassIds.IsEmpty())
	{
		return;
	}

	auto IsEligibleClass = [&GameplayProvider, &EligibleBaseClassIds](const uint64 ClassId)
	{
		for (const uint64 BaseClassId : EligibleBaseClassIds)
		{
			if (GameplayProvider.IsSubClassOf(ClassId, BaseClassId))
			{
				return true;
			}
		}
		return false;
	};

	// Actors and SceneGraph entities only: components arrive as children of their owner's counterpart track.
	TSet<uint64> SelectedClassIds;
	for (const FObjectId& ObjectId : InOutObjectIds)
	{
		if (const FObjectInfo* Info = GameplayProvider.FindObjectInfo(ObjectId.GetMainId()))
		{
			if (IsEligibleClass(Info->ClassId))
			{
				SelectedClassIds.Add(Info->ClassId);
			}
		}
	}

	if (SelectedClassIds.IsEmpty())
	{
		return;
	}

	// Of two candidates for the same selection, prefers the one holding authority, being the copy the selection is missing.
	auto IsBetterCounterpart = [](const uint64 CurrentBestId, const bool bCandidateIsAuthority, const bool bCurrentBestIsAuthority)
	{
		return CurrentBestId == 0 || (bCandidateIsAuthority && !bCurrentBestIsAuthority);
	};

	// Time-scoped for correctness rather than cost: the unscoped overload also returns long-destroyed instances.
	TSet<uint64> Candidates;
	GameplayProvider.EnumerateObjects(Time, Time, [&Candidates, &SelectedClassIds](const FObjectInfo& CandidateInfo)
		{
			if (SelectedClassIds.Contains(CandidateInfo.ClassId))
			{
				Candidates.Add(CandidateInfo.GetUObjectId());
			}
		});

	TArray<FObjectId, TInlineAllocator<4>> Counterparts;
	for (const FObjectId& SelectedId : InOutObjectIds)
	{
		const FObjectInfo* SelectedInfo = GameplayProvider.FindObjectInfo(SelectedId.GetMainId());
		if (SelectedInfo == nullptr)
		{
			continue;
		}

		if (!SelectedClassIds.Contains(SelectedInfo->ClassId))
		{
			continue;
		}

		// A selection in an editor or preview world has no other copy of itself to find.
		const FWorldInfo* SelectedWorld = GameplayProvider.FindWorldInfoFromObject(SelectedId.GetMainId());
		if (SelectedWorld == nullptr || !IsGameplayWorld(*SelectedWorld))
		{
			continue;
		}

		// A reverse hit is a candidate rather than an answer, hence the aliveness, class and world filters below.
		const uint64 SelectedNetId = GameplayProvider.GetObjectNetId(SelectedId.GetMainId());
		if (SelectedNetId == 0)
		{
			continue;
		}

		uint64 NetIdCounterpart = 0;
		bool bNetIdCounterpartIsAuthority = false;
		GameplayProvider.EnumerateObjectsWithNetId(SelectedNetId,
			[&GameplayProvider, &SelectedId, SelectedInfo, SelectedWorld, &Candidates, &IsBetterCounterpart,
				&NetIdCounterpart, &bNetIdCounterpartIsAuthority](const uint64 CandidateId)
			{
				if (CandidateId == SelectedId.GetMainId() || !Candidates.Contains(CandidateId))
				{
					return;
				}

				const FObjectInfo* CandidateInfo = GameplayProvider.FindObjectInfo(CandidateId);
				if (CandidateInfo == nullptr || CandidateInfo->ClassId != SelectedInfo->ClassId)
				{
					return;
				}

				const FWorldInfo* CandidateWorld = GameplayProvider.FindWorldInfoFromObject(CandidateId);
				if (CandidateWorld == nullptr || !IsGameplayWorld(*CandidateWorld) || CandidateWorld->Id == SelectedWorld->Id)
				{
					return;
				}

				const bool bCandidateIsAuthority = IsAuthorityWorld(*CandidateWorld);
				if (IsBetterCounterpart(NetIdCounterpart, bCandidateIsAuthority, bNetIdCounterpartIsAuthority))
				{
					NetIdCounterpart = CandidateId;
					bNetIdCounterpartIsAuthority = bCandidateIsAuthority;
				}
			});

		if (NetIdCounterpart != 0)
		{
			Counterparts.AddUnique(FObjectId{NetIdCounterpart});

			if (const FObjectInfo* CounterpartInfo = GameplayProvider.FindObjectInfo(NetIdCounterpart))
			{
				UE_LOGF(LogRewindDebugger, Verbose, "Cross-world counterpart for '%ls': '%ls' by replication id %llu.",
					NameOrUnnamed(SelectedInfo->Name),
					NameOrUnnamed(CounterpartInfo->Name),
					SelectedNetId);
			}
		}
	}

	// Appended after the selection so the picked object stays the first root track.
	for (const FObjectId& CounterpartId : Counterparts)
	{
		InOutObjectIds.AddUnique(CounterpartId);
	}
}

} // namespace UE::RewindDebugger
