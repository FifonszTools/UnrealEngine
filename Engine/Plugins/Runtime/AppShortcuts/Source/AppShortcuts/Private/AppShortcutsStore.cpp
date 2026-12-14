// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AppShortcutsStore.h"

#include "AppShortcutsValidation.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace UE::AppShortcuts::Private
{
	constexpr uint8 AllPlacements = static_cast<uint8>(EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress);
	constexpr EAppShortcutPlacement SinglePlacements[] = { EAppShortcutPlacement::HomeScreen, EAppShortcutPlacement::LongPress };

	TSharedRef<FJsonObject> RecordToJson(const FAppShortcutRecord& Record)
	{
		TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
		Json->SetStringField(TEXT("Id"), Record.Id);
		Json->SetStringField(TEXT("Link"), Record.Link);
		Json->SetNumberField(TEXT("IconVersion"), static_cast<double>(Record.IconVersion));
		Json->SetStringField(TEXT("Label"), Record.Label.ToString());
		Json->SetStringField(TEXT("LongLabel"), Record.LongLabel.ToString());
		Json->SetNumberField(TEXT("Placement"), Record.Placement);
		Json->SetStringField(TEXT("CreatedUtc"), Record.CreatedUtc.ToIso8601());
		Json->SetStringField(TEXT("UpdatedUtc"), Record.UpdatedUtc.ToIso8601());
		return Json;
	}

	// The file is ours, but it lives in user-writable storage, so it is validated like any other input.
	bool RecordFromJson(const FJsonObject& Json, FAppShortcutRecord& Out)
	{
		FString Label;
		FString LongLabel;
		int64 IconVersion = 0;
		int32 Placement = 0;
		FString Created;
		FString Updated;
		if (!Json.TryGetStringField(TEXT("Id"), Out.Id) || !IsValidId(Out.Id)
			|| !Json.TryGetStringField(TEXT("Link"), Out.Link) || Out.Link.Len() > MaxLinkLength
			|| !Json.TryGetNumberField(TEXT("IconVersion"), IconVersion) || IconVersion < 0 || IconVersion > MAX_uint32
			|| !Json.TryGetStringField(TEXT("Label"), Label)
			|| !Json.TryGetNumberField(TEXT("Placement"), Placement) || (Placement & ~AllPlacements) != 0)
		{
			return false;
		}
		Json.TryGetStringField(TEXT("LongLabel"), LongLabel);
		Json.TryGetStringField(TEXT("CreatedUtc"), Created);
		Json.TryGetStringField(TEXT("UpdatedUtc"), Updated);

		Out.IconVersion = IconVersion;
		Out.Label = FText::FromString(Label);
		Out.LongLabel = FText::FromString(LongLabel);
		Out.Placement = static_cast<uint8>(Placement);
		FDateTime::ParseIso8601(*Created, Out.CreatedUtc);
		FDateTime::ParseIso8601(*Updated, Out.UpdatedUtc);
		return true;
	}

	TSharedRef<FJsonObject> ResultToJson(const FAppShortcutResult& Result)
	{
		TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
		Json->SetStringField(TEXT("Id"), Result.Id);
		Json->SetStringField(TEXT("Outcome"), StaticEnum<EAppShortcutOutcome>()->GetNameStringByValue(static_cast<int64>(Result.Outcome)));
		Json->SetNumberField(TEXT("Placement"), Result.Placement);
		Json->SetNumberField(TEXT("LatencyMs"), static_cast<double>(Result.LatencyMs));
		Json->SetBoolField(TEXT("Correction"), Result.bCorrection);
		Json->SetBoolField(TEXT("AfterRestart"), Result.bAfterRestart);
		Json->SetStringField(TEXT("Detail"), Result.Detail);
		return Json;
	}

	bool ResultFromJson(const FJsonObject& Json, FAppShortcutResult& Out)
	{
		FString Outcome;
		int32 Placement = 0;
		// Not IsValidId: a rejected request's result carries the id the caller passed, whatever it was.
		if (!Json.TryGetStringField(TEXT("Id"), Out.Id) || Out.Id.Len() > 4 * MaxIdLength
			|| !Json.TryGetStringField(TEXT("Outcome"), Outcome)
			|| !Json.TryGetNumberField(TEXT("Placement"), Placement) || (Placement & ~AllPlacements) != 0)
		{
			return false;
		}
		const int64 Value = StaticEnum<EAppShortcutOutcome>()->GetValueByNameString(Outcome);
		if (Value == INDEX_NONE)
		{
			return false;
		}
		Out.Outcome = static_cast<EAppShortcutOutcome>(Value);
		Out.Placement = static_cast<uint8>(Placement);
		Json.TryGetNumberField(TEXT("LatencyMs"), Out.LatencyMs);
		Json.TryGetBoolField(TEXT("Correction"), Out.bCorrection);
		Json.TryGetBoolField(TEXT("AfterRestart"), Out.bAfterRestart);
		Json.TryGetStringField(TEXT("Detail"), Out.Detail);
		Out.Detail.LeftInline(1024);
		return true;
	}

	FAppShortcutRecord RecordFromRequest(const FAppShortcutRequest& Request)
	{
		FAppShortcutRecord Record;
		Record.Id = Request.Id;
		Record.Link = Request.Link;
		Record.IconVersion = Request.IconVersion;
		Record.Label = Request.Label;
		Record.LongLabel = Request.LongLabel;
		Record.Placement = static_cast<uint8>(Request.GetPlacement());
		return Record;
	}
}

FAppShortcutStore::FAppShortcutStore(FString InFilePath)
	: FilePath(MoveTemp(InFilePath))
{
}

void FAppShortcutStore::Load()
{
	using namespace UE::AppShortcuts::Private;

	Entries.Reset();
	LoadedUtc = FDateTime::UtcNow();

	FString Path = FilePath;
	if (!IFileManager::Get().FileExists(*Path))
	{
		// Where Save has to delete before renaming (see Save), a crash in between leaves only the temp, complete by then.
		Path = FilePath + TEXT(".tmp");
		if (!IFileManager::Get().FileExists(*Path))
		{
			return;
		}
		UE_LOGF(LogAppShortcuts, Warning, "Recovering %ls from an interrupted save", *FilePath);
	}
	FString Text;
	if (!FFileHelper::LoadFileToString(Text, *Path))
	{
		UE_LOGF(LogAppShortcuts, Error, "Could not read %ls; starting with an empty list", *Path);
		return;
	}
	// Promoted at once: the next Save writes the temp path, which would truncate the only good copy.
	const bool bOnlyCopyIsTemp = Path != FilePath && !IFileManager::Get().Move(*FilePath, *Path);
	if (bOnlyCopyIsTemp)
	{
		UE_LOGF(LogAppShortcuts, Warning, "Could not restore %ls from its temp file", *FilePath);
	}

	TSharedPtr<FJsonObject> Root;
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Text);
	if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
	{
		UE_LOGF(LogAppShortcuts, Error, "Corrupt shortcut list %ls; starting with an empty list", *FilePath);
		return;
	}

	int32 FileSchema = 0;
	if (!Root->TryGetNumberField(TEXT("SchemaVersion"), FileSchema) || FileSchema != SchemaVersion)
	{
		UE_LOGF(LogAppShortcuts, Error, "Shortcut list %ls has schema %d, expected %d; starting with an empty list", *FilePath, FileSchema, SchemaVersion);
		return;
	}

	Root->TryGetNumberField(TEXT("ResultSeq"), ResultSeq);
	ResultSeq = FMath::Max<int64>(ResultSeq, 0);
	SavedResultSeq = ResultSeq;

	const TArray<TSharedPtr<FJsonValue>>* JsonResults = nullptr;
	if (Root->TryGetArrayField(TEXT("Undelivered"), JsonResults))
	{
		for (const TSharedPtr<FJsonValue>& Value : *JsonResults)
		{
			const TSharedPtr<FJsonObject>* Object = nullptr;
			FAppShortcutResult Result;
			if (Value.IsValid() && Value->TryGetObject(Object) && ResultFromJson(**Object, Result))
			{
				Undelivered.Add(MoveTemp(Result));
			}
		}
		Undelivered = TArray<FAppShortcutResult>(TConstArrayView<FAppShortcutResult>(Undelivered).Right(MaxUndelivered));
	}

	const TArray<TSharedPtr<FJsonValue>>* JsonEntries = nullptr;
	if (!Root->TryGetArrayField(TEXT("Entries"), JsonEntries))
	{
		return;
	}

	for (const TSharedPtr<FJsonValue>& Value : *JsonEntries)
	{
		const TSharedPtr<FJsonObject>* Object = nullptr;
		const TSharedPtr<FJsonObject>* RequestObject = nullptr;
		FEntry Entry;
		int32 Pending = 0;
		if (!Value.IsValid() || !Value->TryGetObject(Object)
			|| !RecordFromJson(**Object, Entry.Record)
			|| !(*Object)->TryGetObjectField(TEXT("Request"), RequestObject)
			|| !RecordFromJson(**RequestObject, Entry.Request)
			|| Entry.Request.Id != Entry.Record.Id
			|| !(*Object)->TryGetNumberField(TEXT("Pending"), Pending) || (Pending & ~AllPlacements) != 0
			|| FindEntry(Entry.Record.Id))
		{
			UE_LOGF(LogAppShortcuts, Warning, "Skipping invalid entry in %ls", *FilePath);
			continue;
		}
		Entry.Pending = static_cast<EAppShortcutPlacement>(Pending);
		FString PendingSince;
		if (!(*Object)->TryGetStringField(TEXT("PendingSince"), PendingSince) || !FDateTime::ParseIso8601(*PendingSince, Entry.PendingSince))
		{
			Entry.PendingSince = Entry.Request.UpdatedUtc;
		}
		int32 CarriedLoads = 0;
		(*Object)->TryGetNumberField(TEXT("CarriedLoads"), CarriedLoads);
		Entry.CarriedLoads = FMath::Clamp(CarriedLoads, 0, 1000) + 1;
		const TSharedPtr<FJsonObject>* Confirmed = nullptr;
		if ((*Object)->TryGetObjectField(TEXT("ConfirmedUtc"), Confirmed))
		{
			for (EAppShortcutPlacement Single : SinglePlacements)
			{
				FString Time;
				FDateTime Parsed;
				if (EnumHasAnyFlags(Entry.Record.GetPlacement(), Single)
					&& (*Confirmed)->TryGetStringField(LexToString(static_cast<uint8>(Single)), Time) && FDateTime::ParseIso8601(*Time, Parsed))
				{
					Entry.ConfirmedUtc.Add(Single, Parsed);
				}
			}
		}
		Entries.Add(MoveTemp(Entry));
	}
	// Persisted now, not at the next change: a session that changes nothing would otherwise leave the count where it was.
	// Skipped while the temp file is the only copy, so a failed write here can't destroy it.
	if (!bOnlyCopyIsTemp && Entries.ContainsByPredicate([](const FEntry& Entry) { return Entry.Pending != EAppShortcutPlacement::None; }))
	{
		Save();
	}
}

bool FAppShortcutStore::Save() const
{
	using namespace UE::AppShortcuts::Private;

	TArray<TSharedPtr<FJsonValue>> JsonEntries;
	JsonEntries.Reserve(Entries.Num());
	for (const FEntry& Entry : Entries)
	{
		TSharedRef<FJsonObject> Object = RecordToJson(Entry.Record);
		Object->SetObjectField(TEXT("Request"), RecordToJson(Entry.Request));
		Object->SetNumberField(TEXT("Pending"), static_cast<uint8>(Entry.Pending));
		Object->SetStringField(TEXT("PendingSince"), Entry.PendingSince.ToIso8601());
		Object->SetNumberField(TEXT("CarriedLoads"), Entry.CarriedLoads);
		TSharedRef<FJsonObject> Confirmed = MakeShared<FJsonObject>();
		for (const TPair<EAppShortcutPlacement, FDateTime>& Pair : Entry.ConfirmedUtc)
		{
			Confirmed->SetStringField(LexToString(static_cast<uint8>(Pair.Key)), Pair.Value.ToIso8601());
		}
		Object->SetObjectField(TEXT("ConfirmedUtc"), Confirmed);
		JsonEntries.Add(MakeShared<FJsonValueObject>(Object));
	}

	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetNumberField(TEXT("SchemaVersion"), SchemaVersion);
	Root->SetNumberField(TEXT("ResultSeq"), static_cast<double>(ResultSeq));
	Root->SetArrayField(TEXT("Entries"), JsonEntries);
	TArray<TSharedPtr<FJsonValue>> JsonResults;
	for (const FAppShortcutResult& Result : Undelivered)
	{
		JsonResults.Add(MakeShared<FJsonValueObject>(ResultToJson(Result)));
	}
	Root->SetArrayField(TEXT("Undelivered"), JsonResults);

	FString Text;
	TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Text);
	if (!FJsonSerializer::Serialize(Root, Writer))
	{
		return false;
	}

	// Temp then rename: a crash mid-write leaves the previous list intact rather than a truncated file.
	const FString TempPath = FilePath + TEXT(".tmp");
	if (!FFileHelper::SaveStringToFile(Text, *TempPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		UE_LOGF(LogAppShortcuts, Error, "Could not write %ls", *FilePath);
		return false;
	}
	// The raw rename first: on Android and Apple it is POSIX rename, which replaces the file atomically, so no moment
	// exists without the main file. IFileManager's replacing move deletes first; it is only the fallback for Windows,
	// whose rename refuses an existing destination.
	if (!FPlatformFileManager::Get().GetPlatformFile().MoveFile(*FilePath, *TempPath)
		&& !IFileManager::Get().Move(*FilePath, *TempPath, /*bReplace*/ true))
	{
		UE_LOGF(LogAppShortcuts, Error, "Could not write %ls", *FilePath);
		return false;
	}
	SavedResultSeq = ResultSeq;
	return true;
}

void FAppShortcutStore::BeginRequest(const FAppShortcutRequest& Request, const FDateTime& Now)
{
	using namespace UE::AppShortcuts::Private;

	FEntry* Entry = FindEntry(Request.Id);
	if (!Entry)
	{
		Entry = &Entries.AddDefaulted_GetRef();
		Entry->Record.Id = Request.Id;
	}
	Entry->Request = RecordFromRequest(Request);
	Entry->Request.CreatedUtc = Now;
	Entry->Request.UpdatedUtc = Now;
	Entry->Pending |= Request.GetPlacement();
	Entry->PendingSince = Now;
	Entry->CarriedLoads = 0;
	PruneTombstones(Now);
}

bool FAppShortcutStore::ApplyResult(const FAppShortcutResult& Result, const FDateTime& Now)
{
	using namespace UE::AppShortcuts::Private;

	FEntry* Entry = FindEntry(Result.Id);
	const EAppShortcutPlacement Placement = Result.GetPlacement();
	// A correction is the OS confirming a pin after we reported failure, so it may re-create the placement. Whichever
	// attempt it came from, the id is pinned now; only that attempt's label or icon can differ, which UpdateShortcut fixes.
	if (!Entry || (!EnumHasAnyFlags(Entry->Pending, Placement) && !Result.bCorrection))
	{
		return false;
	}
	Entry->Pending &= ~Placement;

	if (Result.IsSuccess())
	{
		// The OS now shows the request's label/icon/link (AlreadyPresent refreshes it too), so the record follows. The
		// platform tries to refresh the id's other placement to match: one record per id (see FEntry).
		const FDateTime Created = Entry->IsVisible() ? Entry->Record.CreatedUtc : Now;
		const uint8 Confirmed = Entry->Record.Placement | static_cast<uint8>(Placement);
		for (EAppShortcutPlacement Single : SinglePlacements)
		{
			// A refresh of a placement it already had keeps the original time.
			if (EnumHasAnyFlags(Placement, Single) && !EnumHasAnyFlags(Entry->Record.GetPlacement(), Single))
			{
				Entry->ConfirmedUtc.Add(Single, Now);
			}
		}
		Entry->Record = Entry->Request;
		Entry->Record.Placement = Confirmed;
		Entry->Record.CreatedUtc = Created;
		Entry->Record.UpdatedUtc = Now;
	}
	else
	{
		Entry->Request.UpdatedUtc = Now;
		PruneTombstones(Now);
	}
	return true;
}

void FAppShortcutStore::SetUndelivered(TConstArrayView<FAppShortcutResult> Results)
{
	// The newest matter most: a game that never binds a listener must not grow the file without bound.
	Undelivered = TArray<FAppShortcutResult>(Results.Right(MaxUndelivered));
}

const FAppShortcutRecord* FAppShortcutStore::Find(FStringView Id) const
{
	const FEntry* Entry = FindEntry(Id);
	return Entry && Entry->IsVisible() ? &Entry->Record : nullptr;
}

TArray<FAppShortcutRecord> FAppShortcutStore::GetActive() const
{
	TArray<FAppShortcutRecord> Out;
	for (const FEntry& Entry : Entries)
	{
		if (Entry.IsVisible())
		{
			Out.Add(Entry.Record);
		}
	}
	return Out;
}

bool FAppShortcutStore::HasPending(FStringView Id) const
{
	const FEntry* Entry = FindEntry(Id);
	return Entry && Entry->Pending != EAppShortcutPlacement::None;
}

TArray<TPair<FString, EAppShortcutPlacement>> FAppShortcutStore::FindStalePending(const FDateTime& Cutoff, const FDateTime& LoadCutoff) const
{
	TArray<TPair<FString, EAppShortcutPlacement>> Stale;
	// A request from before the load may still have its result queued on the device for this process to collect. Only
	// once, though: one already carried through an earlier load had that run's chance, or short sessions would hold it forever.
	const bool bLoadSettled = LoadedUtc < LoadCutoff;
	for (const FEntry& Entry : Entries)
	{
		if (Entry.Pending != EAppShortcutPlacement::None && Entry.PendingSince < Cutoff
			&& (bLoadSettled || Entry.CarriedLoads != 1))
		{
			Stale.Emplace(Entry.Record.Id, Entry.Pending);
		}
	}
	return Stale;
}

bool FAppShortcutStore::Update(FStringView Id, int64 IconVersion, const FText& Label, const FDateTime& Now)
{
	FEntry* Entry = FindEntry(Id);
	if (!Entry || !Entry->IsVisible())
	{
		return false;
	}
	// The request copy too: a late correction copies it into the record, and the OS now has these values.
	for (FAppShortcutRecord* Copy : { &Entry->Record, &Entry->Request })
	{
		Copy->IconVersion = IconVersion;
		if (!Label.IsEmpty())
		{
			Copy->Label = Label;
		}
		Copy->UpdatedUtc = Now;
	}
	return true;
}

bool FAppShortcutStore::RemovePlacements(FStringView Id, EAppShortcutPlacement Placements)
{
	FEntry* Entry = FindEntry(Id);
	if (!Entry)
	{
		return false;
	}
	Entry->Record.Placement &= ~static_cast<uint8>(Placements);
	Entry->Pending &= ~Placements;
	for (EAppShortcutPlacement Single : UE::AppShortcuts::Private::SinglePlacements)
	{
		if (EnumHasAnyFlags(Placements, Single))
		{
			Entry->ConfirmedUtc.Remove(Single);
		}
	}
	if (Entry->Held() == EAppShortcutPlacement::None)
	{
		return Remove(Id);
	}
	return true;
}

bool FAppShortcutStore::Remove(FStringView Id)
{
	return Entries.RemoveAll([Id](const FEntry& Entry) { return Entry.Record.Id == Id; }) > 0;
}

int32 FAppShortcutStore::CountWithPlacement(EAppShortcutPlacement Placement, FStringView ExcludeId) const
{
	int32 Count = 0;
	for (const FEntry& Entry : Entries)
	{
		if (Entry.Record.Id != ExcludeId && EnumHasAnyFlags(Entry.Held(), Placement))
		{
			++Count;
		}
	}
	return Count;
}

const FAppShortcutRecord* FAppShortcutStore::FindOldestWithPlacement(EAppShortcutPlacement Placement, FStringView ExcludeId) const
{
	const FEntry* Oldest = nullptr;
	for (const FEntry& Entry : Entries)
	{
		// Anything pending is skipped: its in-flight success would restore the evicted placement.
		if (Entry.IsVisible() && Entry.Pending == EAppShortcutPlacement::None && Entry.Record.Id != ExcludeId && EnumHasAnyFlags(Entry.Record.GetPlacement(), Placement)
			&& (!Oldest || Entry.ConfirmedSince(Placement) < Oldest->ConfirmedSince(Placement)))
		{
			Oldest = &Entry;
		}
	}
	return Oldest ? &Oldest->Record : nullptr;
}

FAppShortcutStore::FEntry* FAppShortcutStore::FindEntry(FStringView Id)
{
	return Entries.FindByPredicate([Id](const FEntry& Entry) { return Entry.Record.Id == Id; });
}

const FAppShortcutStore::FEntry* FAppShortcutStore::FindEntry(FStringView Id) const
{
	return Entries.FindByPredicate([Id](const FEntry& Entry) { return Entry.Record.Id == Id; });
}

void FAppShortcutStore::PruneTombstones(const FDateTime& Now)
{
	const FDateTime Cutoff = Now - FTimespan::FromDays(TombstoneMaxAgeDays);
	Entries.RemoveAll([&Cutoff](const FEntry& Entry) { return Entry.IsTombstone() && Entry.Request.UpdatedUtc < Cutoff; });

	TArray<int32> Tombstones;
	for (int32 Index = 0; Index < Entries.Num(); ++Index)
	{
		if (Entries[Index].IsTombstone())
		{
			Tombstones.Add(Index);
		}
	}
	if (Tombstones.Num() <= MaxTombstones)
	{
		return;
	}
	// Oldest first, so the most recent failures stay correctable.
	Tombstones.Sort([this](int32 A, int32 B) { return Entries[A].Request.UpdatedUtc < Entries[B].Request.UpdatedUtc; });
	Tombstones.SetNum(Tombstones.Num() - MaxTombstones);
	Tombstones.Sort();
	for (int32 Index = Tombstones.Num() - 1; Index >= 0; --Index)
	{
		Entries.RemoveAt(Tombstones[Index]);
	}
}
