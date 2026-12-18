// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Misc/DateTime.h"
#include "Misc/Optional.h"
#include "Shapes/VerseCodeModelShape.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

#define UE_API A2UIVERSE_API

class FJsonValue;
class FVerseCodeModel;
class FVerseCodeModelClass;

namespace UE::A2UI
{

/**
 * One binding of a layout file, named so components and actions can refer to it:
 *   {"value": "Reward"}                                         a value of the class, by node path from the class
 *   {"value": "Steps", "elements": {"name": "Name"}}            an array, and per element the values at relative paths
 *   {"shape": "quest_handler"}                                  the rows of a shape: the layout's own, else the library's
 */
struct FVerseLayoutBinding
{
	enum class EKind : uint8
	{
		Value,
		Shape
	};

	FString Name;

	EKind Kind = EKind::Value;

	/** A node path from the class, `Reward` or `Steps.0.Name`. */
	FString ValuePath;

	/** For an array: each element's sub-bindings, name and node path from the element, in the order written. */
	TArray<TPair<FString, FString>> ElementFields;

	FName ShapeName;
};

/**
 * A layout file, `<class>.a2ui.json` beside the Verse source of the class it is named for: the A2UI components, the
 * bindings they read through `/bindings/<name>`, and shapes as data. It holds no code: actions are the stock `verse.*`
 * actions, and domain fix-ups are edit hooks a shape names by id.
 */
struct FVerseLayoutFile
{
	FString Filename;

	TArray<TSharedPtr<FJsonValue>> Components;

	TArray<FString> ValuePaths;

	TArray<FVerseLayoutBinding> Bindings;

	/** Shapes the file defines, found before the library's by FindShape. */
	TArray<TSharedRef<const FVerseShape>> Shapes;

	/** What did not read: the rest of the file stands, and a surface shows these. */
	TArray<FString> Problems;

	UE_API const FVerseLayoutBinding* FindBinding(const FString& Name) const;

	/** The file's own shape of that name, else FVerseShapeLibrary's; null when neither has one. */
	UE_API TSharedPtr<const FVerseShape> FindShape(FName ShapeName) const;

	/** Reads a layout file's text; never fails, what does not read goes to Problems. */
	UE_API static TSharedRef<const FVerseLayoutFile> Parse(const FString& Filename, const FString& Text);
};

/** Where layout files are read from: the disk in the editor, memory in tests. */
class IVerseLayoutFiles
{
public:
	virtual ~IVerseLayoutFiles() = default;

	virtual bool Read(const FString& Filename, FString& OutText) const = 0;

	/** Changes whenever the file does; unset when there is no such file. */
	virtual TOptional<FDateTime> GetTimeStamp(const FString& Filename) const = 0;

	/** False when From is missing or To exists. */
	virtual bool Move(const FString& From, const FString& To) = 0;

	UE_API static TSharedRef<IVerseLayoutFiles> MakeDisk();
};

/** Layout files held in memory, for tests. */
class FVerseLayoutMemoryFiles : public IVerseLayoutFiles
{
public:
	UE_API void Write(const FString& Filename, const FString& Text);

	UE_API bool Exists(const FString& Filename) const;

	UE_API virtual bool Read(const FString& Filename, FString& OutText) const override;

	UE_API virtual TOptional<FDateTime> GetTimeStamp(const FString& Filename) const override;

	UE_API virtual bool Move(const FString& From, const FString& To) override;

private:
	struct FFile
	{
		FString Text;
		FDateTime TimeStamp;
	};

	TMap<FString, FFile> Files;

	int64 Ticks = 0;
};

/** The layout a class is drawn with, and the class it was written for. */
struct FVerseResolvedLayout
{
	TSharedPtr<const FVerseLayoutFile> File;

	/** The class the file is named for: the class itself, or the nearest supertype that has one. */
	UE::Core::FVersePath LayoutClassVersePath;

	/** Moves each time the file is read again, so a surface knows to redraw. */
	int32 Serial = 0;

	bool IsValid() const { return File.IsValid(); }
};

/**
 * Finds the layout of a class: `<class name>.a2ui.json` in the folder of the class's `.verse` file, else the same for
 * each supertype in turn, depth first in the order the class lists them. A subclass takes its supertype's file whole;
 * files are never merged. A file is read again when its time stamp changes.
 */
class FVerseLayoutStore
{
public:
	UE_API static const TCHAR* Extension;

	UE_API explicit FVerseLayoutStore(const TSharedRef<IVerseLayoutFiles>& InFiles);

	/** Where the layout of Class is looked for. */
	UE_API static FString GetLayoutFilename(const FVerseCodeModelClass& Class);

	UE_API FVerseResolvedLayout Find(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath);

	/**
	 * Follows a class rename: the layout file named for the old name is renamed for the new one, beside the class's
	 * source, so the class and its subclasses keep their layout. False when there was no file to move or the new name
	 * already has one. OutNewFilename receives where the file went.
	 */
	UE_API bool HandleClassRenamed(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& OldVersePath, const UE::Core::FVersePath& NewVersePath, FString* OutNewFilename = nullptr);

	/** Forgets what was read, so every file is read again. */
	UE_API void Reset();

private:
	struct FEntry
	{
		FDateTime TimeStamp;
		TSharedPtr<const FVerseLayoutFile> File;
		int32 Serial = 0;
	};

	TSharedPtr<const FVerseLayoutFile> Load(const FString& Filename, const FDateTime& TimeStamp, int32& OutSerial);

	TSharedRef<IVerseLayoutFiles> Files;

	TMap<FString, FEntry> Entries;

	int32 NextSerial = 1;
};

} // namespace UE::A2UI

#undef UE_API
