// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIVerseLayout.h"

#include "A2UISurfaces.h"
#include "Api/VerseCodeModelSource.h"
#include "Containers/Set.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Shapes/VerseCodeModelShapes.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"

namespace UE::A2UI
{

namespace VerseLayoutPrivate
{

static FString ToJsonText(const TSharedRef<FJsonObject>& Object)
{
	FString Text;
	FJsonSerializer::Serialize(Object, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text));
	return Text;
}

static void ReadValueBinding(const FString& Name, const FJsonObject& Spec, FVerseLayoutFile& File)
{
	FVerseLayoutBinding& Binding = File.Bindings.AddDefaulted_GetRef();
	Binding.Name = Name;
	Binding.Kind = FVerseLayoutBinding::EKind::Value;
	Spec.TryGetStringField(TEXT("value"), Binding.ValuePath);
	// Any root will do: only the steps are checked here, against the class at load and on every build.
	UE::Core::FVersePath AnyRoot;
	UE::Core::FVersePath::TryMake(AnyRoot, TEXT("/layout"));
	if (!FVerseCodeModelNodePath::Parse(AnyRoot, Binding.ValuePath).IsSet())
	{
		File.Problems.Add(FString::Printf(TEXT("binding '%s': '%s' is not a node path"), *Name, *Binding.ValuePath));
	}

	const TSharedPtr<FJsonObject>* Elements = nullptr;
	if (Spec.TryGetObjectField(TEXT("elements"), Elements))
	{
		for (const auto& Field : (*Elements)->Values)
		{
			FString FieldPath;
			if (!Field.Value.IsValid() || !Field.Value->TryGetString(FieldPath) || FieldPath.IsEmpty())
			{
				File.Problems.Add(FString::Printf(TEXT("binding '%s': element field '%s' is not a node path"), *Name, *FString(Field.Key)));
				continue;
			}
			Binding.ElementFields.Emplace(FString(Field.Key), FieldPath);
		}
	}
}

static void ReadBindings(const FJsonObject& Root, FVerseLayoutFile& File)
{
	const TSharedPtr<FJsonObject>* Bindings = nullptr;
	if (!Root.TryGetObjectField(TEXT("bindings"), Bindings))
	{
		return;
	}

	for (const auto& Entry : (*Bindings)->Values)
	{
		const FString Name(Entry.Key);
		const TSharedPtr<FJsonObject>* Spec = nullptr;
		FString ShapeName;
		if (!Entry.Value.IsValid() || !Entry.Value->TryGetObject(Spec))
		{
			File.Problems.Add(FString::Printf(TEXT("binding '%s' is not an object"), *Name));
		}
		else if ((*Spec)->HasField(TEXT("value")))
		{
			ReadValueBinding(Name, **Spec, File);
		}
		else if ((*Spec)->TryGetStringField(TEXT("shape"), ShapeName) && !ShapeName.IsEmpty())
		{
			FVerseLayoutBinding& Binding = File.Bindings.AddDefaulted_GetRef();
			Binding.Name = Name;
			Binding.Kind = FVerseLayoutBinding::EKind::Shape;
			Binding.ShapeName = FName(*ShapeName);
		}
		else
		{
			File.Problems.Add(FString::Printf(TEXT("binding '%s' names neither a value nor a shape"), *Name));
		}
	}
}

static void ReadShapes(const FJsonObject& Root, FVerseLayoutFile& File)
{
	const TArray<TSharedPtr<FJsonValue>>* Shapes = nullptr;
	if (!Root.TryGetArrayField(TEXT("shapes"), Shapes))
	{
		return;
	}

	for (int32 Index = 0; Index < Shapes->Num(); ++Index)
	{
		const TSharedPtr<FJsonObject>* ShapeObject = nullptr;
		FVerseShape Shape;
		FText Error;
		if (!(*Shapes)[Index].IsValid() || !(*Shapes)[Index]->TryGetObject(ShapeObject))
		{
			File.Problems.Add(FString::Printf(TEXT("shapes[%d] is not an object"), Index));
		}
		else if (!FVerseShapes::FromJson(ToJsonText(ShapeObject->ToSharedRef()), Shape, Error))
		{
			File.Problems.Add(FString::Printf(TEXT("shapes[%d]: %s"), Index, *Error.ToString()));
		}
		else
		{
			File.Shapes.Add(MakeShared<const FVerseShape>(MoveTemp(Shape)));
		}
	}
}

static void ReadValuePaths(const FJsonObject& Root, FVerseLayoutFile& File)
{
	const TArray<TSharedPtr<FJsonValue>>* ValuePaths = nullptr;
	if (Root.TryGetArrayField(TEXT("valuePaths"), ValuePaths))
	{
		for (const TSharedPtr<FJsonValue>& Value : *ValuePaths)
		{
			FString Path;
			if (Value.IsValid() && Value->TryGetString(Path) && !Path.IsEmpty())
			{
				File.ValuePaths.Add(Path);
			}
		}
	}
}

} // namespace VerseLayoutPrivate

const FVerseLayoutBinding* FVerseLayoutFile::FindBinding(const FString& Name) const
{
	return Bindings.FindByPredicate([&Name](const FVerseLayoutBinding& Binding) { return Binding.Name == Name; });
}

TSharedPtr<const FVerseShape> FVerseLayoutFile::FindShape(FName ShapeName) const
{
	for (const TSharedRef<const FVerseShape>& Shape : Shapes)
	{
		if (Shape->Name == ShapeName)
		{
			return Shape;
		}
	}
	return FVerseShapeLibrary::Find(ShapeName);
}

TSharedRef<const FVerseLayoutFile> FVerseLayoutFile::Parse(const FString& Filename, const FString& Text)
{
	using namespace VerseLayoutPrivate;

	const TSharedRef<FVerseLayoutFile> File = MakeShared<FVerseLayoutFile>();
	File->Filename = Filename;
	TSharedPtr<FJsonObject> Root;
	const TArray<TSharedPtr<FJsonValue>>* Components = nullptr;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) || !Root.IsValid())
	{
		File->Problems.Add(FString::Printf(TEXT("'%s' is not a JSON object"), *FPaths::GetCleanFilename(Filename)));
		return File;
	}

	if (!Root->TryGetArrayField(TEXT("components"), Components))
	{
		File->Problems.Add(TEXT("the file has no components array"));
	}
	else
	{
		const FString ComponentProblems = ValidateLayoutComponents(*Components);
		if (ComponentProblems.IsEmpty())
		{
			File->Components = *Components;
		}
		else
		{
			ComponentProblems.ParseIntoArrayLines(File->Problems, false);
		}
	}

	ReadValuePaths(*Root, *File);
	ReadShapes(*Root, *File);
	ReadBindings(*Root, *File);
	return File;
}

namespace VerseLayoutPrivate
{

class FDiskFiles : public IVerseLayoutFiles
{
public:
	virtual bool Read(const FString& Filename, FString& OutText) const override
	{
		return FFileHelper::LoadFileToString(OutText, *Filename);
	}

	virtual TOptional<FDateTime> GetTimeStamp(const FString& Filename) const override
	{
		const FDateTime TimeStamp = IFileManager::Get().GetTimeStamp(*Filename);
		return TimeStamp == FDateTime::MinValue() ? TOptional<FDateTime>() : TOptional<FDateTime>(TimeStamp);
	}

	virtual bool Move(const FString& From, const FString& To) override
	{
		IFileManager& FileManager = IFileManager::Get();
		return FileManager.FileExists(*From) && !FileManager.FileExists(*To) && FileManager.Move(*To, *From, /*bReplace*/ false);
	}
};

} // namespace VerseLayoutPrivate

TSharedRef<IVerseLayoutFiles> IVerseLayoutFiles::MakeDisk()
{
	return MakeShared<VerseLayoutPrivate::FDiskFiles>();
}

void FVerseLayoutMemoryFiles::Write(const FString& Filename, const FString& Text)
{
	// Ticks rather than the clock: two writes in the same instant must still read as a change.
	Files.Add(Filename, FFile{ Text, FDateTime(++Ticks) });
}

bool FVerseLayoutMemoryFiles::Exists(const FString& Filename) const
{
	return Files.Contains(Filename);
}

bool FVerseLayoutMemoryFiles::Read(const FString& Filename, FString& OutText) const
{
	const FFile* File = Files.Find(Filename);
	if (File == nullptr)
	{
		return false;
	}
	OutText = File->Text;
	return true;
}

TOptional<FDateTime> FVerseLayoutMemoryFiles::GetTimeStamp(const FString& Filename) const
{
	const FFile* File = Files.Find(Filename);
	return File != nullptr ? TOptional<FDateTime>(File->TimeStamp) : TOptional<FDateTime>();
}

bool FVerseLayoutMemoryFiles::Move(const FString& From, const FString& To)
{
	FFile File;
	if (Files.Contains(To) || !Files.RemoveAndCopyValue(From, File))
	{
		return false;
	}
	File.TimeStamp = FDateTime(++Ticks);
	Files.Add(To, MoveTemp(File));
	return true;
}

const TCHAR* FVerseLayoutStore::Extension = TEXT(".a2ui.json");

FVerseLayoutStore::FVerseLayoutStore(const TSharedRef<IVerseLayoutFiles>& InFiles)
	: Files(InFiles)
{
}

FString FVerseLayoutStore::GetLayoutFilename(const FVerseCodeModelClass& Class)
{
	return FPaths::Combine(FPaths::GetPath(Class.GetCodeModel()->Source().GetClassSourceFilePath(Class.GetVersePath())), GetVersePathLeaf(Class.GetVersePath()) + Extension);
}

TSharedPtr<const FVerseLayoutFile> FVerseLayoutStore::Load(const FString& Filename, const FDateTime& TimeStamp, int32& OutSerial)
{
	FEntry* Entry = Entries.Find(Filename);
	if (Entry == nullptr || Entry->TimeStamp != TimeStamp)
	{
		FString Text;
		if (!Files->Read(Filename, Text))
		{
			return nullptr;
		}
		Entry = &Entries.Add(Filename, FEntry{ TimeStamp, FVerseLayoutFile::Parse(Filename, Text), NextSerial++ });
	}
	OutSerial = Entry->Serial;
	return Entry->File;
}

FVerseResolvedLayout FVerseLayoutStore::Find(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath)
{
	TArray<UE::Core::FVersePath> Pending = { ClassVersePath };
	TSet<FString> Visited;
	while (!Pending.IsEmpty())
	{
		const UE::Core::FVersePath VersePath = Pending[0];
		Pending.RemoveAt(0);
		bool bAlreadyVisited = false;
		Visited.Add(VersePath.ToString(), &bAlreadyVisited);
		const TSharedPtr<FVerseCodeModelClass> Class = bAlreadyVisited ? nullptr : CodeModel.FindClass(VersePath).Pin();
		if (!Class.IsValid())
		{
			continue;
		}

		const FString Filename = GetLayoutFilename(*Class);
		const TOptional<FDateTime> TimeStamp = Files->GetTimeStamp(Filename);
		FVerseResolvedLayout Resolved;
		if (TimeStamp.IsSet())
		{
			Resolved.File = Load(Filename, TimeStamp.GetValue(), Resolved.Serial);
		}
		if (Resolved.IsValid())
		{
			Resolved.LayoutClassVersePath = Class->GetVersePath();
			return Resolved;
		}

		// Depth first: a class's own supertypes are searched before its siblings in the list that named it.
		int32 InsertAt = 0;
		for (const FVerseCodeModelSupertype& Supertype : Class->GetSupertypes())
		{
			if (!Supertype.IsRemoved())
			{
				Pending.Insert(Supertype.GetVersePath(), InsertAt++);
			}
		}
	}
	return FVerseResolvedLayout();
}

bool FVerseLayoutStore::HandleClassRenamed(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& OldVersePath, const UE::Core::FVersePath& NewVersePath, FString* OutNewFilename)
{
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(NewVersePath).Pin();
	if (!Class.IsValid())
	{
		return false;
	}

	const FString Directory = FPaths::GetPath(CodeModel.Source().GetClassSourceFilePath(NewVersePath));
	const FString OldFilename = FPaths::Combine(Directory, GetVersePathLeaf(OldVersePath) + Extension);
	const FString NewFilename = FPaths::Combine(Directory, GetVersePathLeaf(NewVersePath) + Extension);
	// Verse names are case-sensitive: foo to Foo is a rename, and on Linux a different file.
	if (OldFilename.Equals(NewFilename, ESearchCase::CaseSensitive) || !Files->Move(OldFilename, NewFilename))
	{
		return false;
	}

	Entries.Remove(OldFilename);
	Entries.Remove(NewFilename);
	if (OutNewFilename != nullptr)
	{
		*OutNewFilename = NewFilename;
	}
	return true;
}

void FVerseLayoutStore::Reset()
{
	Entries.Reset();
}

} // namespace UE::A2UI
