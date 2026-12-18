// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIFeatureRegistry.h"

#include "A2UIFeatureFactory.h"
#include "A2UIFeatures.h"
#include "Containers/Ticker.h"
#include "DirectoryWatcherModule.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "IDirectoryWatcher.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Policies/PrettyJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "TedsFeatureOrchestrator.h"

namespace UE::A2UIFeatures
{

// FFeatureDocument

FFeatureDocument::FFeatureDocument(FName InSurfaceId, FName InFeatureId)
	: SurfaceId(InSurfaceId)
	, FeatureId(InFeatureId)
	, Definition(MakeShared<FJsonObject>())
{
}

bool FFeatureDocument::Update(const TSharedRef<FJsonObject>& InDefinition, const FString& InText, const FString& InFilename, bool bInPublished)
{
	const bool bChanged = bRemoved || InText != Text || InFilename != Filename;
	Definition = InDefinition;
	Text = InText;
	Filename = InFilename;
	bPublished = bInPublished;
	bRemoved = false;
	if (bChanged)
	{
		++Serial;
		Changed.Broadcast();
	}
	return bChanged;
}

void FFeatureDocument::MarkRemoved()
{
	if (!bRemoved)
	{
		bRemoved = true;
		++Serial;
		Changed.Broadcast();
	}
}

FString FFeatureDocument::GetVersion() const
{
	return FString::Printf(TEXT("a2ui-feature://%s/%s?v=%d"), *SurfaceId.ToString(), *FeatureId.ToString(), Serial);
}

void FFeatureDocument::GetComponents(TArray<TSharedPtr<FJsonValue>>& OutComponents) const
{
	const TArray<TSharedPtr<FJsonValue>>* Components = nullptr;
	if (Definition->TryGetArrayField(TEXT("components"), Components))
	{
		OutComponents = *Components;
	}
	else
	{
		OutComponents.Reset();
	}
}

// The registry

namespace Registry
{
	struct FWatch
	{
		FString Directory;
		FDelegateHandle Handle;
	};

	struct FSurface
	{
		FName SurfaceId;
		FString FeaturesDirectory;
		FString SpacesDirectory;
		TMap<FName, TSharedRef<FFeatureDocument>> Documents;
		TMap<FName, TSharedPtr<UE::Editor::DataStorage::FeatureOrchestrator::IFeatureFactory>> Factories;
		TArray<FWatch> Watches;
		FTSTicker::FDelegateHandle PendingFeaturesReload;
		FTSTicker::FDelegateHandle PendingSpacesReload;
	};

	TMap<FName, FSurface>& GetSurfaces()
	{
		static TMap<FName, FSurface> Surfaces;
		return Surfaces;
	}

	struct FReadFeature
	{
		TSharedRef<FJsonObject> Definition;
		FString Text;
		FString Filename;
		bool bPublished = false;
	};

	/** Reads the feature files of a folder into the map, replacing what a folder read earlier had with the same id. */
	void ReadFolder(FName SurfaceId, const FString& Directory, bool bPublished, TMap<FName, FReadFeature>& InOutRead)
	{
		TArray<FString> Filenames;
		IFileManager::Get().FindFiles(Filenames, *(Directory / TEXT("*.json")), true, false);
		Filenames.Sort();

		TSet<FName> ReadHere;
		for (const FString& Name : Filenames)
		{
			const FString Filename = FPaths::ConvertRelativePathToFull(Directory / Name);
			FString Text;
			TSharedPtr<FJsonObject> Definition;
			if (!FFileHelper::LoadFileToString(Text, *Filename) || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Definition) || !Definition.IsValid())
			{
				UE_LOGF(LogTemp, Warning, "A2UI Features: '%ls' is not a JSON object; skipped.", *Filename);
				continue;
			}

			FString Id;
			if (!Definition->TryGetStringField(TEXT("id"), Id) || Id.IsEmpty())
			{
				UE_LOGF(LogTemp, Warning, "A2UI Features: '%ls' has no id; skipped.", *Filename);
				continue;
			}

			const FName FeatureId(*Id);
			if (ReadHere.Contains(FeatureId))
			{
				UE_LOGF(LogTemp, Warning, "A2UI Features: '%ls' is a second feature '%ls' of '%ls'; skipped.", *Filename, *Id, *SurfaceId.ToString());
				continue;
			}
			ReadHere.Add(FeatureId);
			InOutRead.Add(FeatureId, FReadFeature{ Definition.ToSharedRef(), Text, Filename, bPublished });
		}
	}

	/** Reads the surface's features again: updates the documents in place, registers a factory per new one, and withdraws the ones gone. */
	void LoadFeatures(FSurface& Surface)
	{
		using namespace UE::Editor::DataStorage::FeatureOrchestrator;

		TMap<FName, FReadFeature> Read;
		ReadFolder(Surface.SurfaceId, Surface.FeaturesDirectory, false, Read);
		ReadFolder(Surface.SurfaceId, GetPublishedFeaturesDirectory(Surface.SurfaceId), true, Read);

		for (TPair<FName, FReadFeature>& Entry : Read)
		{
			if (const TSharedRef<FFeatureDocument>* Existing = Surface.Documents.Find(Entry.Key))
			{
				(*Existing)->Update(Entry.Value.Definition, Entry.Value.Text, Entry.Value.Filename, Entry.Value.bPublished);
				continue;
			}

			// A factory added now only reaches the panes opened from now on.
			const TSharedRef<FFeatureDocument> Document = MakeShared<FFeatureDocument>(Surface.SurfaceId, Entry.Key);
			Document->Update(Entry.Value.Definition, Entry.Value.Text, Entry.Value.Filename, Entry.Value.bPublished);
			const TSharedPtr<IFeatureFactory> Factory = MakeShared<FA2UIFeatureFactory>(Document);
			RegisterFeatureFactory(Factory);
			Surface.Documents.Add(Entry.Key, Document);
			Surface.Factories.Add(Entry.Key, Factory);
		}

		// A feature whose file is gone is unavailable from now on; open panes keep its factory until they close.
		for (auto It = Surface.Documents.CreateIterator(); It; ++It)
		{
			if (!Read.Contains(It.Key()))
			{
				It.Value()->MarkRemoved();
				if (const TSharedPtr<IFeatureFactory>* Factory = Surface.Factories.Find(It.Key()))
				{
					UnregisterFeatureFactory(*Factory);
				}
				Surface.Factories.Remove(It.Key());
				It.RemoveCurrent();
			}
		}

		GetRevision()->Set(GetRevision()->Get() + 1);
	}

	void ScheduleFeaturesReload(FName SurfaceId)
	{
		FSurface* Surface = GetSurfaces().Find(SurfaceId);
		if (!Surface || Surface->PendingFeaturesReload.IsValid())
		{
			return;
		}

		// Deferred, so an editor saving a file in several writes reloads it once.
		Surface->PendingFeaturesReload = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([SurfaceId](float)
		{
			if (FSurface* Pending = GetSurfaces().Find(SurfaceId))
			{
				Pending->PendingFeaturesReload.Reset();
				LoadFeatures(*Pending);
			}
			return false;
		}), 0.1f);
	}

	void ScheduleSpacesReload(FName SurfaceId)
	{
		FSurface* Surface = GetSurfaces().Find(SurfaceId);
		if (!Surface || Surface->PendingSpacesReload.IsValid())
		{
			return;
		}

		Surface->PendingSpacesReload = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([SurfaceId](float)
		{
			if (FSurface* Pending = GetSurfaces().Find(SurfaceId))
			{
				Pending->PendingSpacesReload.Reset();
				OnSpacesChanged().Broadcast();
			}
			return false;
		}), 0.1f);
	}

	void Watch(FSurface& Surface, const FString& Directory, TFunction<void(FName)> OnChange)
	{
		if (Directory.IsEmpty())
		{
			return;
		}

		IFileManager::Get().MakeDirectory(*Directory, true);
		FDirectoryWatcherModule& DirectoryWatcher = FModuleManager::LoadModuleChecked<FDirectoryWatcherModule>(TEXT("DirectoryWatcher"));
		FWatch& NewWatch = Surface.Watches.AddDefaulted_GetRef();
		NewWatch.Directory = Directory;
		DirectoryWatcher.Get()->RegisterDirectoryChangedCallback_Handle(Directory, IDirectoryWatcher::FDirectoryChanged::CreateLambda([SurfaceId = Surface.SurfaceId, OnChange](const TArray<FFileChangeData>& Changes)
		{
			for (const FFileChangeData& Change : Changes)
			{
				if (FPaths::GetExtension(Change.Filename).Equals(TEXT("json"), ESearchCase::IgnoreCase))
				{
					OnChange(SurfaceId);
					return;
				}
			}
		}), NewWatch.Handle);
	}

	void Unwatch(FSurface& Surface)
	{
		if (FDirectoryWatcherModule* DirectoryWatcher = FModuleManager::GetModulePtr<FDirectoryWatcherModule>(TEXT("DirectoryWatcher")))
		{
			for (const FWatch& Existing : Surface.Watches)
			{
				DirectoryWatcher->Get()->UnregisterDirectoryChangedCallback_Handle(Existing.Directory, Existing.Handle);
			}
		}
		Surface.Watches.Reset();
		FTSTicker::GetCoreTicker().RemoveTicker(Surface.PendingFeaturesReload);
		FTSTicker::GetCoreTicker().RemoveTicker(Surface.PendingSpacesReload);
	}

	void TakeDown(FSurface& Surface)
	{
		Unwatch(Surface);
		for (TPair<FName, TSharedRef<FFeatureDocument>>& Document : Surface.Documents)
		{
			Document.Value->MarkRemoved();
		}
		for (const TPair<FName, TSharedPtr<UE::Editor::DataStorage::FeatureOrchestrator::IFeatureFactory>>& Factory : Surface.Factories)
		{
			UE::Editor::DataStorage::FeatureOrchestrator::UnregisterFeatureFactory(Factory.Value);
		}
		Surface.Factories.Reset();
		Surface.Documents.Reset();
	}
}

void RegisterSurface(FName SurfaceId, const FString& FeaturesDirectory, const FString& SpacesDirectory)
{
	UnregisterSurface(SurfaceId);

	Registry::FSurface& Surface = Registry::GetSurfaces().Add(SurfaceId);
	Surface.SurfaceId = SurfaceId;
	Surface.FeaturesDirectory = FPaths::ConvertRelativePathToFull(FeaturesDirectory);
	Surface.SpacesDirectory = SpacesDirectory.IsEmpty() ? FString() : FPaths::ConvertRelativePathToFull(SpacesDirectory);
	Registry::LoadFeatures(Surface);

	Registry::Watch(Surface, Surface.FeaturesDirectory, &Registry::ScheduleFeaturesReload);
	Registry::Watch(Surface, GetPublishedFeaturesDirectory(SurfaceId), &Registry::ScheduleFeaturesReload);
	Registry::Watch(Surface, Surface.SpacesDirectory, &Registry::ScheduleSpacesReload);
	OnSpacesChanged().Broadcast();
}

void UnregisterSurface(FName SurfaceId)
{
	Registry::FSurface Removed;
	if (Registry::GetSurfaces().RemoveAndCopyValue(SurfaceId, Removed))
	{
		Registry::TakeDown(Removed);
		GetRevision()->Set(GetRevision()->Get() + 1);
		OnSpacesChanged().Broadcast();
	}
}

TArray<FName> GetSurfaceIds()
{
	TArray<FName> Ids;
	Registry::GetSurfaces().GetKeys(Ids);
	Ids.Sort(FNameLexicalLess());
	return Ids;
}

bool IsSurfaceRegistered(FName SurfaceId)
{
	return Registry::GetSurfaces().Contains(SurfaceId);
}

TArray<TSharedRef<FFeatureDocument>> GetFeatures(FName SurfaceId)
{
	TArray<TSharedRef<FFeatureDocument>> Features;
	if (const Registry::FSurface* Surface = Registry::GetSurfaces().Find(SurfaceId))
	{
		Surface->Documents.GenerateValueArray(Features);
		Features.Sort([](const TSharedRef<FFeatureDocument>& A, const TSharedRef<FFeatureDocument>& B)
		{
			return A->GetFeatureId().LexicalLess(B->GetFeatureId());
		});
	}
	return Features;
}

TSharedPtr<FFeatureDocument> FindFeature(FName SurfaceId, FName FeatureId)
{
	const Registry::FSurface* Surface = Registry::GetSurfaces().Find(SurfaceId);
	const TSharedRef<FFeatureDocument>* Document = Surface ? Surface->Documents.Find(FeatureId) : nullptr;
	return Document ? TSharedPtr<FFeatureDocument>(*Document) : nullptr;
}

FString GetSpacesDirectory(FName SurfaceId)
{
	const Registry::FSurface* Surface = Registry::GetSurfaces().Find(SurfaceId);
	return Surface ? Surface->SpacesDirectory : FString();
}

FString GetPublishedFeaturesDirectory(FName SurfaceId)
{
	return FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("A2UIFeatures") / SurfaceId.ToString() / TEXT("Features"));
}

FString PublishFeature(FName SurfaceId, FName FeatureId, const TSharedPtr<FJsonObject>& Definition)
{
	Registry::FSurface* Surface = Registry::GetSurfaces().Find(SurfaceId);
	if (!Surface)
	{
		return FString::Printf(TEXT("No surface '%s' has features."), *SurfaceId.ToString());
	}

	// One file per published feature, named by its id.
	FString SafeName = FeatureId.ToString();
	for (TCHAR& Char : SafeName)
	{
		if (!FChar::IsAlnum(Char) && Char != TEXT('.') && Char != TEXT('_') && Char != TEXT('-'))
		{
			Char = TEXT('_');
		}
	}
	const FString Filename = GetPublishedFeaturesDirectory(SurfaceId) / SafeName + TEXT(".json");

	if (!Definition.IsValid())
	{
		if (IFileManager::Get().FileExists(*Filename) && !IFileManager::Get().Delete(*Filename))
		{
			return FString::Printf(TEXT("'%s' could not be deleted."), *Filename);
		}
	}
	else
	{
		Definition->SetStringField(TEXT("id"), FeatureId.ToString());
		FString Text;
		const TSharedRef<TJsonWriter<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>::Create(&Text);
		if (!FJsonSerializer::Serialize(Definition.ToSharedRef(), Writer) || !FFileHelper::SaveStringToFile(Text, *Filename, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			return FString::Printf(TEXT("'%s' could not be written."), *Filename);
		}
	}

	// Now, rather than when the folder's watcher notices, so the caller sees the result.
	FTSTicker::GetCoreTicker().RemoveTicker(Surface->PendingFeaturesReload);
	Surface->PendingFeaturesReload.Reset();
	Registry::LoadFeatures(*Surface);
	return FString();
}

UE::Signals::TWritableSignal<uint64>::FPtr GetRevision()
{
	static const UE::Signals::TWritableSignal<uint64>::FPtr Revision = UE::Signals::Writable<uint64>(0);
	return Revision;
}

FSimpleMulticastDelegate& OnSpacesChanged()
{
	static FSimpleMulticastDelegate Delegate;
	return Delegate;
}

void ShutdownRegistry()
{
	for (TPair<FName, Registry::FSurface>& Surface : Registry::GetSurfaces())
	{
		Registry::TakeDown(Surface.Value);
	}
	Registry::GetSurfaces().Reset();
}

}
