// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessRoundtripTest.h"

#include "NessBindBatch.h"
#include "NessBindEnum.h"
#include "NessBindStruct.h"
#include "NessBuild.h"
#include "NessBuildSchema.h"
#include "NessDrainBinding.h"
#include "NessLoadMember.h"
#include "NessLog.h"
#include "NessMount.h"
#include "NessParse.h"
#include "NessPrint.h"
#include "NessPropertyBindingFactories.h"
#include "NessSave.h"
#include "NessSpecify.h"
#include "NessThreadCheck.h"
#include "NessUObjectDiffInternal.h"
#include "NessUObjectDynamicIdsInternal.h"
#include "NessUObjectGlobals.h"
#include "NessLoadingHooks.h"
#include "NessUObjectLoad.h"
#include "NessUObjectMetaBindingsInternal.h"
#include "NessUObjectPacketInternal.h"
#include "NessUObjectSave.h"
#include "NessUObjectStatsInternal.h"
#include "NessWrite.h"

#include "Algo/Find.h"
#include "Async/ParallelFor.h"
#include "HAL/FileManager.h"
#include "Logging/StructuredLog.h"
#include "Misc/CommandLine.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Serialization/Archive.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Tasks/Task.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/LinkerLoad.h"
#include "UObject/LinkerSave.h"
#include "UObject/OverridableManager.h"
#include "UObject/OverriddenPropertySet.h"
#include "UObject/Package.h"
#include "UObject/PropertyBagRepository.h"
#include "UObject/SavePackage.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"

#if WITH_EDITOR
#include "JsonObjectGraph/Stringify.h"
#endif

namespace Ness::UE
{

////////////////////////////////////////////////////////////////////////////////

enum class EMarkupFormat { Yaml, Json };

struct FInstance;

#if NESS_WITH_TEXT
static uint32 RoundtripTextForDiffTest(const FUObjectPacket& Packet, EMarkupFormat MarkupFormat, TConstArrayView<FInstance> Instances);
[[maybe_unused]] static void RoundtripTextForPackage(const FUObjectPacket& Packet, EMarkupFormat MarkupFormat);
static void PrintPackageToFile(const FUObjectPacket& Packet, EMarkupFormat MarkupFormat, FName PackageName, const FPackagePath& LoadedPath);
static EPrint WithTextSupport(EPrint PrintFlags) { return PrintFlags; }
#else
static uint32 RoundtripTextForDiffTest(const FUObjectPacket&, EMarkupFormat, TConstArrayView<FInstance>) { return 0; }
[[maybe_unused]] static void RoundtripTextForPackage(const FUObjectPacket&, EMarkupFormat) {}
static void PrintPackageToFile(const FUObjectPacket&, EMarkupFormat, FName, const FPackagePath&) {}
static EPrint WithTextSupport(EPrint PrintFlags)
{
	UE_CLOGFMT(EnumHasAnyFlags(PrintFlags, EPrint::Yaml | EPrint::Json), LogNessUObject, Warning, "Ness text is compiled out, see NESS_WITH_TEXT. Ignoring -yaml, -json and the Ness text of -text.");
	return PrintFlags & ~(EPrint::Yaml | EPrint::Json);
}
#endif // NESS_WITH_TEXT

static FStringView GetMarkupExtension(EMarkupFormat MarkupFormat)
{
	return (MarkupFormat == EMarkupFormat::Yaml) ? TEXTVIEW(".yaml") : TEXTVIEW(".json");
}

static FString GetPackageRelativePath(UPackage* Package)
{
	static FString EngineDir = FPaths::ConvertRelativePathToFull(FPaths::EngineDir());
	static FString ProjectDir = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());

	const FString& Extension =
		Package->ContainsMap() ? FPackageName::GetMapPackageExtension() : FPackageName::GetAssetPackageExtension();

	FString LocalFilename;
	bool bHasFilename = FPackageName::TryConvertLongPackageNameToFilename(Package->GetName(), LocalFilename, Extension);
	check(bHasFilename);
	LocalFilename = FPaths::ConvertRelativePathToFull(MoveTemp(LocalFilename));

	if (LocalFilename.StartsWith(EngineDir, ESearchCase::IgnoreCase))
	{
		return TEXT("Engine/") + LocalFilename.Mid(EngineDir.Len());
	}
	else if (LocalFilename.StartsWith(ProjectDir, ESearchCase::IgnoreCase))
	{
		return FApp::GetProjectName() + FString(TEXT("/")) + LocalFilename.Mid(ProjectDir.Len());
	}

	checkNoEntry();
	return {};
}

static FString GetRoundtripDir()
{
	return FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Ness"));
}

static FString GetResaveDir()
{
	return FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("NessPacks"));
}

static FString GetRoundtripPackageFilename(UPackage* Package)
{
	return FPaths::Combine(GetRoundtripDir(), GetPackageRelativePath(Package));
}

static FString GetResavePackageFilename(UPackage* Package)
{
	return FPaths::Combine(GetResaveDir(), GetPackageRelativePath(Package));
}

static bool SavePackage(UPackage* Package, UObject* Asset, const FString& Filename, const FSavePackageArgs& SaveArgs)
{
	check(Package);
	// Set loaded path for any markup printing to end up next to the the saved package
	FPackagePath PackagePath = FPackagePath::FromLocalPath(Filename);
	Package->SetLoadedPath(PackagePath);
	FSavePackageResultStruct SavePackageResult = UPackage::Save(Package, Asset, *Filename, SaveArgs);
	return SavePackageResult.IsSuccessful();
}

static FString GetMarkupFilename(FName PackageName, const FPackagePath& PackagePath, EMarkupFormat MarkupFormat, FStringView Suffix = {})
{
	TStringBuilder<256> NameStr;
	PackageName.AppendString(NameStr);
	
	TStringBuilder<256> Path;
#if UE_SUPPORT_FULL_PACKAGEPATH
	PackagePath.AppendLocalBaseFilenameWithPath(Path);
	// keep path, but replace base name with the in-memory name that may include 8848/8849 roundtrip numbers
	Path.RemoveSuffix(FPathViews::GetBaseFilename(Path.ToView()).Len());
	Path.Append(FPathViews::GetBaseFilename(NameStr));
#else
	Path << FPaths::Combine(GetRoundtripDir(), NameStr);
#endif
	if (Suffix.Len())
	{
		Path << Suffix;
	}
	Path << GetMarkupExtension(MarkupFormat);
	return Path.ToString();
}

static void StringifyUObjectToJsonFile(const UObject* Object)
{
#if WITH_EDITOR
	if (!Object)
	{
		return;
	}

	EJsonStringifyFlags StringifyFlags =
		EJsonStringifyFlags::DisableDeltaEncoding | EJsonStringifyFlags::DisableNativeSerializers;
	if (FUtf8String Json(::UE::JsonObjectGraph::Stringify({Object}, {StringifyFlags})); Json.Len())
	{
		UPackage* Package = Object->GetPackage();
		TStringBuilder<256> Suffix;
		if (Object->GetOuter())
		{
			Suffix.AppendChar('.');
			Object->GetFName().AppendString(Suffix);
		}
		Suffix << ".Stringify";
		FString StringifyPath = GetMarkupFilename(Package->GetFName(), Package->GetLoadedPath(), EMarkupFormat::Json, Suffix.ToView());
		UE_LOGFMT(LogNessUObject, Log, "Writing {StringifyPath} ({KB}KB)...", *StringifyPath, Json.Len() >> 10);
		if (TUniquePtr<FArchive> Ar(IFileManager::Get().CreateFileWriter(*StringifyPath)); Ar)
		{
			Ar->Serialize((void*)*Json, Json.NumBytesWithoutNull());
		}
	}
#endif // WITH_EDITOR
}

struct FMemoryPropertyBatch
{
	template<typename T> using Tag = TId<T>;

	static FSoleMemberSpec Spec(Tag<FName>, FDeclId Id)
	{
		return {Id, GIds.Members.Id, Specify<uint64>()};
	}

	static void Save(FMemberBuilder& Out, FName In, const FSaveContext&)
	{
		Out.Add(GIds.Members.Id, FSensitiveName(In).ToUnstableInt());
	}

	static void Load(FName& Out, FStructLoadView In)
	{
		Out = FSensitiveName::FromUnstableInt(LoadSole<FSensitiveName::IntType>(In)).ToName();
	}

	static FSoleMemberSpec Spec(Tag<FObjectHandle>, FDeclId Id)
	{
		return {Id, GIds.Members.Id, Specify<uint64>()};
	}

	static void Save(FMemberBuilder& Out, FObjectHandle In, const FSaveContext&)
	{
		static_assert(sizeof(FObjectHandle) == sizeof(uint64));
		Out.Add(GIds.Members.Id, reinterpret_cast<const uint64&>(In));
	}
	
	static constexpr void Plan(Tag<FObjectHandle>, FMemcpyLoadPlan& Out)
	{
		Out.Size = sizeof(FObjectHandle);
	}

	static FSoleMemberSpec Spec(Tag<TObjectPtr<const UScriptStruct>>, FDeclId Id)
	{
		return Spec(Tag<FObjectHandle>{}, Id);
	}

	static void Save(FMemberBuilder& Out, TObjectPtr<const UScriptStruct> In, const FSaveContext&)
	{
		static_assert(sizeof(In) == sizeof(uint64));
		Out.Add(GIds.Members.Id, reinterpret_cast<const uint64&>(In));
	}

	static constexpr void Plan(Tag<TObjectPtr<const UScriptStruct>>, FMemcpyLoadPlan& Out)
	{
		Out.Size = sizeof(TObjectPtr<const UScriptStruct>);
	}

	static FSoleMemberSpec Spec(Tag<FWeakObjectPtr>, FDeclId Id)
	{
		return {Id, GIds.Members.Id, Specify<uint64>()};
	}

	static void Save(FMemberBuilder& Out, const FWeakObjectPtr& In, const FSaveContext&)
	{
		// Save the resolved UObject* as a single uint64
		Out.Add(GIds.Members.Id, reinterpret_cast<uint64>(In.Get(true)));
	}

	static void Load(FWeakObjectPtr& Out, FStructLoadView In)
	{
		Out = reinterpret_cast<UObject*>(LoadSole<uint64>(In));
	}

	// static FSoleMemberSpec Spec(Tag<FSoftObjectPath>, FDeclId Id); // FMemoryPropertyBatch uses schema binding

	static FSoleMemberSpec Spec(Tag<FSoftObjectPtr>, FDeclId Id)
	{
		return {Id, GIds.Members.Id, FMemberSpec(GIds.Structs.SoftObjectPath)};
	}

	static void Save(FMemberBuilder& Out, const FSoftObjectPtr& In, const FSaveContext& Ctx)
	{
		FBuiltStruct* SoftPath = SaveStruct(&In.GetUniqueID(), GIds.Structs.SoftObjectPath, Ctx);
		Out.AddStruct(GIds.Members.Id, GIds.Structs.SoftObjectPath, SoftPath);
	}

	static void Load(FSoftObjectPtr& Out, FStructLoadView In)
	{
		Out.ResetWeakPtr();
		LoadSoleStruct(&Out.GetUniqueID(), In);
	}
	
	static FSoleMemberSpec Spec(Tag<FLazyObjectPtr>, FDeclId Id)
	{
		return {Id, GIds.Members.Id, FMemberSpec(GIds.Structs.Guid)};
	}
	
	static void Save(FMemberBuilder& Out, const FLazyObjectPtr& In, const FSaveContext& Ctx)
	{
		FBuiltStruct* Guid = SaveStruct(&In.GetUniqueID(), GIds.Structs.Guid, Ctx);
		Out.AddStruct(GIds.Members.Id, GIds.Structs.Guid, Guid);
	}

	static void Load(FLazyObjectPtr& Out, FStructLoadView In)
	{
		Out.ResetWeakPtr();
		LoadSoleStruct(&Out.GetUniqueID(), In);
	}
};

////////////////////////////////////////////////////////////////////////////////////////////////

using FMemoryPropertyBatchBindings = TCustomPropertyBindings<FMemoryPropertyBatch>;

////////////////////////////////////////////////////////////////////////////////////////////////

struct FMemoryBatch
{
	FUObjectPacket				Packet;
	TArray<FStructId>			RuntimeIds; // To avoid reindexing schema FType
};

class FMemoryBatchSaver
{
public:
	FMemoryBatchSaver(const FCustomBindings& Customs, int32 NumReserve)
	: Bindings(GUE.Schemas, Customs)
	, Ctx{FBindContext{Bindings, GetUEDynamicIds()}, Scratch, &GUE.Defaults}
	{
		SavedObjects.Reserve(NumReserve);
	}

	void Save(FBindId Id, const UObject* Object, const UObject* Arch)
	{
		SavedObjects.Emplace(Id, SaveObject(Object, Arch, Id, Ctx));
	}

	TArray64<uint8> Write(TArray<FStructId>& OutRuntimeIds)
	{
		// Build partial schemas and save their runtime ids on the side
		const FBindDeclarations Types(GUE.Enums, Bindings);
		FSchemasBuilder SchemaBuilders(GIds.Indexer, Types, Scratch, ESchemaFormat::InMemoryNames);
		for (const FSavedObject& Object : SavedObjects)
		{
			SchemaBuilders.NoteStructAndMembers(Object.Id, *Object.Built);
		}
		FBuiltSchemas Schemas = SchemaBuilders.Build();
		OutRuntimeIds = ExtractRuntimeIds(Schemas);

		FWriter Writer(GIds.Indexer, Types, Schemas, ESchemaFormat::InMemoryNames);
		TArray64<uint8> Dest;
		FUObjectPacketBuilder Builder(Dest);
		Write(Writer, Builder);
		Builder.Finish();
		return Dest;
	}

private:
	struct FSavedObject
	{
		FBindId			Id;
		FBuiltStruct*	Built;
	};

	void Write(const FWriter& Writer, FUObjectPacketBuilder& Builder) const
	{
		TArray64<uint8> Tmp;
		FUObjectPacketBuilder::FSection Out;

		// Write schemas
		Out = Builder.Enter(FMagics::Schemas);
		Writer.WriteSchemas(Tmp);
		WriteNumAndArray(Out, TArrayView<const uint8, int64>(Tmp));
		Tmp.Reset();

		// Write objects
		Out = Builder.Enter(FMagics::Values);
		for (const FSavedObject& Object : SavedObjects)
		{
			WriteInt(Tmp, FMagics::SliceMarker);
			WriteInt(Tmp, Writer.GetWriteId(Object.Id).Get().Idx);
			Writer.WriteMembers(Tmp, Object.Id, *Object.Built);
			WriteSkippableSlice(Out, Tmp);
			Tmp.Reset();
		}

		// Write object terminator
		WriteSkippableSlice(Out, TConstArrayView64<uint8>());
	}

	FScratchAllocator			Scratch;
	FBindings					Bindings;
	FSaveContext				Ctx;
	TArray<FSavedObject>		SavedObjects;
};

class FMemoryBatchLoader
{
public:
	FMemoryBatchLoader(const FCustomBindings& Customs, const FUObjectPacket& Packet, TConstArrayView<FStructId> RuntimeIds)
	{
		// Read and mount schemas
		check(Packet.GetNameStream().IsEmpty());
		FSchemaBatchId Batch = MountReadSchemas(ValidateSchemas(Packet.GetSchemas()));

		// Read objects
		FByteReader It(Packet.GetValueStream());
		while (uint64 NumBytes = It.GrabVarIntU())
		{	
			FByteReader ObjIt(It.GrabSlice(NumBytes));
			verify(ObjIt.Grab<uint32>() == FMagics::SliceMarker);
			FStructSchemaId Id = { ObjIt.Grab<uint32>() };
			check(Id != FStructSchemaId{});
			Objects.Add(FStructView::Make({ Id, Batch }, ObjIt, It.Peek()));
		}
		check(!Objects.IsEmpty());
		
		// We are not expecting the packet to carry these streams in the in-memory tests.
		check(Packet.GetDefaultInstanceStream().IsEmpty());
		check(Packet.GetPropertyBagStream().IsEmpty());

		// Finally create load plans
		Plans = CreateLoadPlans(Batch, {GUE.Schemas, Customs}, RuntimeIds, ESchemaFormat::InMemoryNames);
	}

	~FMemoryBatchLoader()
	{
		check(LoadIdx == Objects.Num()); // Test should load all saved objects
		Plans.Reset();
		UnmountReadSchemas(Objects[0].Schema.Batch);
	}

	FORCENOINLINE void Load(UObject* Dst)
	{
		FStructView In = Objects[LoadIdx];
		LoadStruct(Dst, In.Values, In.Schema.Id, *Plans);
		++LoadIdx;
	}

	FORCENOINLINE void Reload(UObject* Dst, int32 ReloadIdx)
	{
		FStructView In = Objects[ReloadIdx];
		LoadStruct(Dst, In.Values, In.Schema.Id, *Plans);
	}

private:
	FLoadBatchPtr				Plans;
	TArray<FStructView>			Objects;
	int32						LoadIdx = 0;
};



#if UE_WITH_NESS

bool ShouldUseHooks(FArchive&, const UObject*);

#endif // UE_WITH_NESS



////////////////////////////////////////////////////////////////////////////////////////////////

// Similar to Ness::UE FMemoryBatch but for storing FArchive property serialization results
struct FArchivedProperties
{
	TArray<uint8>			Data;
};

static constexpr uint32 RoundtripPortFlags = PPF_UseDeprecatedProperties | PPF_ForceTaggedSerialization;

// Match FMemoryPropertyBatch somewhat for a fair comparison, e.g. save FName as integer.
class FPropertyWriter final : public FMemoryWriter
{
public:
	FPropertyWriter(FArchivedProperties& Out)
	: FMemoryWriter(Out.Data)
	{
		SetPortFlags(RoundtripPortFlags);
	}

	FORCENOINLINE void WriteProperties(UObject* Object, UObject* Defaults, bool bCallSerialize)
	{
		if (bCallSerialize)
		{
			TGuardValue<UObject*> GuardObject(SerializedObject, Object);
			TGuardValue<UObject*> GuardArchetype(SerializedArchetype, Defaults);
			Object->Serialize(*this);
		}
		else
		{
			UClass* Class = Object->GetClass();
			// See DiffClass in UObject::SerializeScriptProperties
			UClass* DefaultsClass = Object->HasAnyFlags(RF_ClassDefaultObject) ? Class->GetSuperClass() : Class;
			Class->SerializeTaggedProperties(*this, reinterpret_cast<uint8*>(Object), DefaultsClass, reinterpret_cast<uint8*>(Defaults));
		}
	}

	// UObject::Serialize/SerializeScriptProperties delta-serializes against GetArchetypeFromLoader() so provide the Defaults passed to WriteProperties
	virtual UObject* GetArchetypeFromLoader(const UObject* Obj) override	{ return Obj == SerializedObject ? SerializedArchetype : nullptr; }

	virtual FArchive& operator<<(FName& Value) override				{ return WriteValue(FSensitiveName(Value).ToUnstableInt());}
	virtual FArchive& operator<<(UObject*& Value) override			{ return WriteValue(reinterpret_cast<uint64&>(Value)); }
	virtual FArchive& operator<<(FObjectPtr& Value) override		{ return WriteValue(reinterpret_cast<uint64&>(Value)); }
	virtual FArchive& operator<<(FWeakObjectPtr& Value) override	{ return WriteValue(reinterpret_cast<uint64&>(Value)); }
	virtual FArchive& operator<<(FLazyObjectPtr& Value) override	{ return WriteValue(Value.GetUniqueID()); }
	virtual FArchive& operator<<(FSoftObjectPtr& Value) override	{ Value.GetUniqueID().SerializePath(*this); return *this; }
	virtual FArchive& operator<<(FSoftObjectPath& Value) override	{ Value.SerializePath(*this); return *this; }
	virtual FString GetArchiveName() const override					{ return "FPropertyWriter"; }

	template<typename T>
	FArchive& WriteValue(T Value)
	{
		return *this << Value;
	}

private:
	UObject* SerializedObject = nullptr;
	UObject* SerializedArchetype = nullptr;
};

class FPropertyReader final : public FMemoryReader
{
public:
	FPropertyReader(const FArchivedProperties& Out)
	: FMemoryReader(Out.Data)
	{
		SetPortFlags(RoundtripPortFlags);
	}

	FORCENOINLINE void ReadProperties(UObject* Object, UObject* Defaults, bool bCallSerialize)
	{
		if (bCallSerialize)
		{
			TGuardValue<UObject*> GuardObject(SerializedObject, Object);
			TGuardValue<UObject*> GuardArchetype(SerializedArchetype, Defaults);
			Object->Serialize(*this);
		}
		else
		{
			UClass* Class = Object->GetClass();
			// See DiffClass in UObject::SerializeScriptProperties
			UClass* DefaultsClass = Object->HasAnyFlags(RF_ClassDefaultObject) ? Class->GetSuperClass() : Class;
			Class->SerializeTaggedProperties(*this, reinterpret_cast<uint8*>(Object), DefaultsClass, reinterpret_cast<uint8*>(Defaults));
		}
	}

	// UObject::Serialize/SerializeScriptProperties delta-serializes against GetArchetypeFromLoader() so provide the Defaults passed to ReadProperties
	virtual UObject* GetArchetypeFromLoader(const UObject* Obj) override	{ return Obj == SerializedObject ? SerializedArchetype : nullptr; }

	virtual FArchive& operator<<(FName& Value) override
	{
		Value = FSensitiveName::FromUnstableInt(ReadValue<FSensitiveName::IntType>()).ToName();
		return *this;
	}

	virtual FArchive& operator<<(UObject*& Value) override			{ reinterpret_cast<uint64&>(Value) = ReadValue<uint64>(); return *this; }
	virtual FArchive& operator<<(FObjectPtr& Value) override		{ reinterpret_cast<uint64&>(Value) = ReadValue<uint64>(); return *this; }
	virtual FArchive& operator<<(FWeakObjectPtr& Value) override	{ reinterpret_cast<uint64&>(Value) = ReadValue<uint64>(); return *this; }
	virtual FArchive& operator<<(FLazyObjectPtr& Value) override	{ Value.ResetWeakPtr(); Value.GetUniqueID() = ReadValue<FUniqueObjectGuid>(); return *this; }
	virtual FArchive& operator<<(FSoftObjectPtr& Value) override	{ Value.ResetWeakPtr(); Value.GetUniqueID().SerializePath(*this); return *this; }
	virtual FArchive& operator<<(FSoftObjectPath& Value) override	{ Value.SerializePath(*this); return *this; }
	virtual FString GetArchiveName() const override					{ return "FPropertyReader"; }

	template<typename T>
	T ReadValue()
	{
		T Out;
		*this << Out;
		return Out;
	}

private:
	UObject* SerializedObject = nullptr;
	UObject* SerializedArchetype = nullptr;
};

////////////////////////////////////////////////////////////////////////////////////////////////

struct FInstance
{
	FString PathName;
	UObject* Orig;
	UObject* Arch;
	UObject* Base;
	UObject* Ness;
	UObject* TPS;
	UObject* UPS;
	FBindId Id;
	bool bCallSerialize = false;

	void Init()
	{
		UClass* Class = Orig->GetClass();
		Class->GetDefaultObject(/* create lazily */ true);
		Arch = Orig->GetArchetype();
		check(Arch != Orig);

		if (Arch->GetClass() != Class)
		{
			Arch->GetClass()->GetDefaultObject(/* create lazily */ true);
		}

		// Silence "Enum name collision" warning spam issued per enumerator per clone in UEnum::AddNamesToPrimaryList.
		// Harmless side effect for memory roundtripping: the last clone ends up owning the package entry in AllEnumNames.
		if (Orig->IsA<UEnum>())
		{
			Orig->SetFlags(RF_NewerVersionExists);
		}

		NESS_READ_LOCK(RoundTrip);
		const UClass* EffectiveClass = FindEffectiveClass(Class);
		checkf(EffectiveClass, TEXT("Memory roundtrip objects are expected to have passed the IncludeObject check"));
		Id = GIds.Indexer.IndexBindId(IndexType(EffectiveClass));

		// Call UObject::Serialize instead of SerializeTaggedProperties for UClasses with a Ness custom binding.
		// The UField clones aren't linked and can't be loaded via Serialize, e.g. UClass asserts.
		bCallSerialize = !Orig->IsA<UField>() && GUE.Customs.FindStruct(Id);
	}
};

static UObject* MakeEmptyInstance(UObject* Obj, FName Name)
{
	FStaticConstructObjectParameters Params(Obj->GetClass());
	Params.Outer = Obj->GetOuter();//GetTransientPackage();
	Params.Name = Name;
	Params.SetFlags = Obj->GetFlags();
	Params.Template = Obj->GetArchetype();
	Params.ExternalPackage = (Params.SetFlags & RF_HasExternalPackage) ? Obj->GetExternalPackage() : nullptr;
	Params.bAssumeTemplateIsArchetype = true;
	Params.bCopyTransientsFromClassDefaults = !(Params.SetFlags & RF_ClassDefaultObject);
	UObject* Result = StaticConstructObject_Internal(Params);

	// When creating CDOs the name passed-in will be ignored and the default name will be used instead.
	// (e.g., Default__MyType). To avoid reusing the same instance we force a rename.
	if (Result->GetFName() != Name)
	{
		Result->Rename(*Name.ToString(), nullptr, REN_DontCreateRedirectors | REN_DoNotDirty | REN_NonTransactional);
	}

	return Result;
}

static bool IncludeClass(UClass* Class)
{
	static const FName Exclusions[] = {
		"CitySampleUnrealEdEngine", // Cloning MTAccessDetector crash
		"GameFeaturePluginStateMachine", // Cloning ensure
		"WorldSettings", // QAGame
		// CitySample - Enum value 8 is undeclared in /Script/Engine.ERichCurveTangentMode, illegal value detected in /Script/Engine.RichCurveKey::TangentMode
		// Enum value 7 is undeclared in /Script/Text3D.EText3DFontStyleFlags, illegal value detected in /Script/Text3DEditor.Text3DEditorFont::FontStyleFlags
		// FontStyleFlags	Monospace | Bold | Italic (7 '\a')	UnrealEditor-Text3DEditor.dll!EText3DFontStyleFlags
		"Text3DEditorFontSubsystem",
	};
	static const FName SuperExclusions[] = { "LevelScriptActor" };

	if (!!Algo::Find(Exclusions, Class->GetFName()))
	{
		return false;
	}

	// Exclude IDOs
	static constexpr EClassFlags IdoFlags = CLASS_NotPlaceable | CLASS_Hidden | CLASS_HideDropDown;
	if (Class->HasAllClassFlags(IdoFlags))
	{
		return false;
	}

	// Exclude REINST_/TRASHCLASS_ classes retired by blueprint recompilation
	if (Class->HasAnyClassFlags(CLASS_NewerVersionExists))
	{
		return false;
	}

	for (UStruct* Super = Class->GetInheritanceSuper(); Super; Super = Super->GetInheritanceSuper())
	{
		if (!!Algo::Find(SuperExclusions, Super->GetFName()))
		{
			return false;
		}
	}
	return true;
}

FORCENOINLINE static void SaveNess(FMemoryBatchSaver& Batch, TConstArrayView<FInstance> Instances)
{
	for (const FInstance& Instance : Instances)
	{
		Batch.Save(Instance.Id, Instance.Orig, Instance.Arch);
	}
}

FORCENOINLINE static void LoadNess(FMemoryBatchLoader& Batch, TConstArrayView<FInstance> Instances)
{
	for (const FInstance& Instance : Instances)
	{	
		Batch.Load(Instance.Ness);
	}
}

template<bool bUps>
FORCENOINLINE void SaveArchive(FPropertyWriter& Archive, TConstArrayView<FInstance> Instances)
{
	Archive.SetUseUnversionedPropertySerialization(bUps);
	for (const FInstance& Instance : Instances)
	{
		Archive.WriteProperties(Instance.Orig, Instance.Arch, Instance.bCallSerialize);
	}
}

template<bool bUps>
FORCENOINLINE void LoadArchive(FPropertyReader& Archive, TConstArrayView<FInstance> Instances)
{
	Archive.SetUseUnversionedPropertySerialization(bUps);
	for (const FInstance& Instance : Instances)
	{
		Archive.ReadProperties(bUps ? Instance.UPS : Instance.TPS, Instance.Arch, Instance.bCallSerialize);
	}
}

////////////////////////////////////////////////////////////////////////////////

struct FDiffDebug
{
	TArray<FInstance*> Instances;
	volatile const UTF8CHAR* Str;
};
static FDiffDebug GNessDiff, GTpsDiff, GUpsDiff;

////////////////////////////////////////////////////////////////////////////////

using FPinnedMap = TMap<UPackage*, TArray<UObject*>>;
static void PinPackage(UPackage* Package, FPinnedMap& PinnedObjects)
{
	if (Package == nullptr)
	{
		return;
	}

	// Transient objects are never saved so they need no protection from GC. Pinning
	// them can also break Blueprint recompilation - new objects can't replace prior
	// ones that still have a ref count.
	TArray<UObject*>& Pinned = PinnedObjects.Add(Package);
	ForEachObjectWithPackage(Package, [&Pinned](UObject* Object)
	{
		Object->AddRef();
		Pinned.Add(Object);
		return true;
	}, EGetObjectsFlags::IncludeNestedObjects, RF_Transient);
	Package->AddRef();
	Pinned.Add(Package);
}

static void UnpinPackage(UPackage* Package, FPinnedMap& PinnedObjects)
{
	if (Package == nullptr)
	{
		return;
	}

	TArray<UObject*> Pinned;
	verify(PinnedObjects.RemoveAndCopyValue(Package, Pinned));
	for (UObject* Object : Pinned)
	{
		Object->ReleaseRef();
	}
}

#if UE_WITH_NESS

static void PrintPackage(FLinkerLoad& Linker, EPrint PrintFlags);

struct FScopedLoadHooks;
class FLinkerSandbox
{
public:
	explicit FLinkerSandbox(ESandboxMode InSandboxMode)
	: SandboxDir(FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Ness"))))
	, SandboxMode(InSandboxMode)
	{}

	// Roundtrip api
	FString Save(TConstArrayView<UObject*> Objects, TConstArrayView<FName> SkipPackages, EPrint PrintFlags);
	int32 LoadAndDiff(const FLinkerDiffSettings& DiffSettings, FDropPackagesFunc DropPackagesFunc);

	// Hooks api
	void SaveNess(FLinkerSave& LinkerSave);
	bool LoadObject(const FSerializeOverrideContext& Context);
	bool LoadProperties(const FSerializeOverrideContext& Context);

private:
	friend  FScopedLoadHooks;

	static constexpr uint32 BaseNumber = 8848'00;
	static constexpr uint32 NessNumber = 8849'00;

	TArray<UPackage*> LoadPackages(const TCHAR* Kind);
	void ClearLoadedNessPackages();

	void PinPackage(UPackage* Package);
	void UnpinPackage(UPackage* Package);

	FLoadingHooks* EnsureBegin(UObject* Object);

	FString SandboxDir;
	ESandboxMode SandboxMode;
	EPrint PrintFlags = EPrint::None;
	uint32 NumExcludedPackages = 0;
	TArray<FName> SavedPackageNames;
	TArray<UPackage*> SavedPackages;
	TMap<UPackage*, TArray<UObject*>> PinnedObjects;
	TMap<FName, TUniquePtr<FLoadingHooks>> LoadingNessPackages;
	TSet<const UObject*> SkippedObjects;
	FUObjectPacketReport ObjectPacketReport;
};

void FLinkerSandbox::SaveNess(FLinkerSave& LinkerSave)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(SaveNess);
	FName PackageName = LinkerSave.LinkerRoot->GetFName();

	UE_LOGFMT(LogNessUObject, Log, " Saving Ness for {PackageName}...", PackageName);
	FUObjectPacket Packet = SaveUObjectPacket(LinkerSave, &ObjectPacketReport);
	if (!Packet.IsValid())
	{
		// Every export was skipped; write no packet so the package loads via its legacy stream.
		return;
	}
	WriteUObjectPacket(LinkerSave, Packet);

	if (EnumHasAnyFlags(PrintFlags, EPrint::Yaml))
	{
		RoundtripTextForPackage(Packet, EMarkupFormat::Yaml);
	}
	if (EnumHasAnyFlags(PrintFlags, EPrint::Json))
	{
		RoundtripTextForPackage(Packet, EMarkupFormat::Json);
	}
}

void FLinkerSandbox::ClearLoadedNessPackages()
{
	{
		NESS_READ_LOCK(RoundTrip);
		LoadingNessPackages.Empty();
	}
	DrainBindings();
}

TArray<UPackage*> FLinkerSandbox::LoadPackages(const TCHAR* Kind)
{
	UE_LOGFMT(LogNessUObject, Display, "Loading {Num} {Kind} packages...", SavedPackageNames.Num(), Kind);
	const double Start = FPlatformTime::Seconds();

	TArray<UPackage*> Packages;
	Packages.Reserve(SavedPackageNames.Num());
	for (FName PackageName : SavedPackageNames)
	{
		UPackage* Package = FindObjectFast<UPackage>(/*Outer*/nullptr, PackageName);
		if (Package)
		{
			UE_LOGFMT(LogNessUObject, Log, " {Kind} {Package} already loaded via an import", Kind, PackageName);
		}
		else
		{
			UE_LOGFMT(LogNessUObject, Log, " Loading {Kind} {Package}", Kind, PackageName);
			Package = NewObject<UPackage>(/*Outer*/nullptr, PackageName);
			LoadPackageAsync(FPackagePath::FromPackageNameUnchecked(PackageName));
		}
		Packages.Add(Package);

		if (Packages.Num() % 100 == 0)
		{
			FlushAsyncLoading();
		}
	}
	FlushAsyncLoading();

	UE_LOGF(LogNessUObject, Display, "Loaded %d %ls packages in %.2f s",
		Packages.Num(), Kind, FPlatformTime::Seconds() - Start);
	return Packages;
}

FLoadingHooks* FLinkerSandbox::EnsureBegin(UObject* Object)
{
	FName PackageName = Object->GetPackage()->GetFName();
	if (TUniquePtr<FLoadingHooks>* Hooks = LoadingNessPackages.Find(PackageName))
	{
		return Hooks->Get();
	}

	FLinkerLoad& LinkerLoad = *static_cast<FLinkerLoad*>(Object->GetLinker());
	const int64 PacketOffset = FindUObjectPacket(LinkerLoad);
	if (PacketOffset <= 0)
	{
		// No packet means every export was skipped at save; the null entry records that
		LoadingNessPackages.Add(PackageName);
		return nullptr;
	}

	FName LoadedName = LinkerLoad.LinkerRoot->GetFName();
	FName SavedName = LinkerLoad.Summary.PackageName.IsEmpty() ? LoadedName : FName(*LinkerLoad.Summary.PackageName);
	TPair<FSensitiveName, FSensitiveName> RemapPackageName{FSensitiveName(SavedName), FSensitiveName(LoadedName)};
	FLoadingHooks::FState State = {
		.LinkerLoad = LinkerLoad,
		.NameRemap = RemapPackageName,
	};
	TUniquePtr<FLoadingHooks> NewHooks;
	{
		NESS_READ_LOCK(RoundTrip);
		NewHooks = MakeUnique<FLoadingHooks>(MoveTemp(State), PacketOffset);
	}
	FLoadingHooks* Hooks = LoadingNessPackages.Add(PackageName, MoveTemp(NewHooks)).Get();
	Hooks->Prepare();
	return Hooks;
}

// see SerializeObject in NessUObjectHooks
bool FLinkerSandbox::LoadObject(const FSerializeOverrideContext& Context)
{
	UObject* Object = const_cast<UObject*>(Context.Object);

	if (Object == nullptr)
	{
		return true;
	}

	FLinkerLoad* Linker = Object->GetLinker();
#if WITH_EDITORONLY_DATA
	if (Linker == nullptr)
	{
		// InstanceDataObject objects are transient and have no linker of their own.
		checkf(::UE::FPropertyBagRepository::Get().FindInstanceForDataObject(Object) != nullptr,
			TEXT("Object '%s' has no linker and is not an InstanceDataObject"), *Object->GetFullName());
		return false;
	}
#endif

	if (!ShouldUseHooks(*Linker, Object))
	{
		return false;
	}

	FLoadingHooks* Hooks = EnsureBegin(Object);
	if (!Hooks)
	{
		return false;
	}

	// do not track SkippedObjects here, returning false will end up in LoadProperties anyways
	return Hooks->OnSerializeObject(*Linker, Object);
}

// see SerializeProperties in NessUObjectHooks
bool FLinkerSandbox::LoadProperties(const FSerializeOverrideContext& Context)
{
	UObject* Object = const_cast<UObject*>(Context.Object);
	FArchive* Archive = Context.Archive;

	if (!ShouldUseHooks(*Archive, Object))
	{
		return false;
	}

#if WITH_EDITORONLY_DATA
	FLinkerLoad* Linker = Object->GetLinker();
	if (Linker == nullptr)
	{
		// InstanceDataObject objects are transient and have no linker of their own.
		checkf(::UE::FPropertyBagRepository::Get().FindInstanceForDataObject(Object) != nullptr,
			TEXT("Object '%s' has no linker and is not an InstanceDataObject"), *Object->GetFullName());
		return false;
	}
#endif

	FLoadingHooks* Hooks = EnsureBegin(Object);
	const bool bLoaded = Hooks && Hooks->OnSerializeProperties(*Archive, Object);
	if (!bLoaded)
	{
		SkippedObjects.Add(Object);
	}

	return bLoaded;
}

#endif

////////////////////////////////////////////////////////////////////////////////

static bool IncludeObject(UObject* Object)
{
	UClass* Class = Object->GetClass();
	if (Object->HasAllFlags(RF_ClassDefaultObject) && (Class->HasAllClassFlags(CLASS_Native) || Object->GetOuter() == GetTransientPackage()))
	{
		return false;
	}
	
	bool bHasEffectiveClass;
	{
		NESS_READ_LOCK(RoundTrip);
		bHasEffectiveClass = FindEffectiveClass(Class) != nullptr;
	}
	if (!bHasEffectiveClass || !IncludeClass(Class))
	{
		return false;
	}

	for (UObject* Outer = Object; Outer; Outer = Outer->GetOuter())
	{
		UClass* OuterClass = Cast<UClass>(Outer);
		if (OuterClass && !IncludeClass(OuterClass))
		{
			return false;
		}
	}
	return true;
}

using FDiffSet = TSet<FDiffPath>;

FDiffSet Flatten(const FDiffTree& DiffTree)
{
	FDiffSet DiffSet;

	FDiffPath CurrentPath;
	CurrentPath.Reserve(DiffTree.Num());

	for (int32 N = DiffTree.Num() - 1; N >= 0; --N)
	{
		FDiffNode Node = DiffTree[N];

		int32 PrecedingSibling = Node.PrecedingSibling;

		// The preceding sibling index has no meaning when we convert into a path.
		Node.PrecedingSibling = INDEX_NONE;
		CurrentPath.Add(Node);

		bool bHasPrecedingSibling = (PrecedingSibling != INDEX_NONE);

		// Terminate the path if we have finished a 'run'.
		if ((N == 0) || bHasPrecedingSibling)
		{
			DiffSet.Add(CurrentPath);

			if (bHasPrecedingSibling)
			{
				// The previous sibling shares the same parent path as this node.
				CurrentPath.Pop();
			}
		}
	}

	return DiffSet;
}

int32 RoundtripViaPlainBatch(TConstArrayView<UObject*> Objects, TConstArrayView<FName> SkipPackages, ERoundtrip RoundtripFlags, EPrint PrintFlags)
{
	PrintFlags = WithTextSupport(PrintFlags);
	TRACE_CPUPROFILER_EVENT_SCOPE(RoundtripViaPlainBatch);

	const TSet<FName> SkipPackageSet(SkipPackages);
	TArray<FInstance> Instances;
	if (Objects.Num())
	{
		UE_LOGFMT(LogNessUObject, Display, "Gathering UObjects in Assets...");
		for (UObject* Object : Objects)
		{
			if (SkipPackageSet.Num() && SkipPackageSet.Contains(Object->GetPackage()->GetFName()))
			{
				continue;
			}
			if (Object->IsA<UPackage>())
			{
				ForEachObjectWithPackage(Object->GetPackage(), [&Instances](UObject* Obj)
				{
					if (IncludeObject(Obj))
					{
						Instances.Emplace(Obj->GetPathName(), Obj);
					}
					return true;
				});
			}
			else if (IncludeObject(Object))
			{
				Instances.Emplace(Object->GetPathName(), Object);
			}
		}
	}
	else
	{
		UE_LOGFMT(LogNessUObject, Display, "Gathering all non-empty UObjects...");
		static constexpr EObjectFlags SkipFlags =  RF_MirroredGarbage | RF_InheritableComponentTemplate;
		for (TObjectIterator<UObject> It(SkipFlags); It; ++It)
		{
			UObject* Object = *It;
			if (SkipPackageSet.Num() && SkipPackageSet.Contains(Object->GetPackage()->GetFName()))
			{
				continue;
			}
			if (IncludeObject(Object))
			{
				Instances.Emplace(Object->GetPathName(), Object);
			}
		}
	}

	UE_LOGFMT(LogNessUObject, Display, "Sorting {Num} UObjects ...", Instances.Num());
	Algo::Sort(Instances, [](const FInstance& A, const FInstance& B)
	{
		return FPlatformString::Strcmp(*A.PathName, *B.PathName) < 0;
	});

	// Create CDOs if needed and then clones for Ness and TPS tests
	UE_LOGFMT(LogNessUObject, Display, "Cloning {Num} UObjects up to 4 times...", Instances.Num());
	for (FInstance& Instance : Instances)
	{
		Instance.Init();
	}
	FlushAsyncLoading();

	{
		NESS_WRITE_LOCK(RoundTrip);
		SchemaBindPendingDataDefinedTypes();

		for (const FInstance& Instance : Instances)
		{
			if (const UStruct* Struct = Cast<UStruct>(Instance.Orig))
			{
				CacheParametricProperties(Struct);
			}
		}
	}
	DispatchDefaultBinds();

	for (FInstance& Instance : Instances)
	{
		uint32 N = static_cast<uint32>(1 + &Instance - Instances.GetData());
		Instance.Base = Instance.Arch ? MakeEmptyInstance(Instance.Orig, FName("Base", N)) : nullptr;
		Instance.Ness = MakeEmptyInstance(Instance.Orig, FName("Ness", N));
		if (EnumHasAnyFlags(RoundtripFlags, ERoundtrip::TPS))
		{
			Instance.TPS = MakeEmptyInstance(Instance.Orig, FName("TPS", N));
		}
		if (EnumHasAnyFlags(RoundtripFlags, ERoundtrip::UPS))
		{
			Instance.UPS = MakeEmptyInstance(Instance.Orig, FName("UPS", N));
		}

		check(!Instance.Ness || (Instance.Ness != Instance.Base));
		check(!Instance.TPS || (Instance.TPS != Instance.Base));
		check(!Instance.UPS || (Instance.UPS != Instance.Base));
	}

	// We want to ignore diffs that happen during TPS serialization when comparing the
	// results of Ness::UE serialization. For this reason we start with TPS. Such
	// differences could be a result of the way objects are instantiated in the test.
	FArchivedProperties Tps;
	if (EnumHasAnyFlags(RoundtripFlags, ERoundtrip::TPS))
	{
		UE_LOGFMT(LogNessUObject, Display, "Saving UObjects to TPS archive...");
		FPropertyWriter Archive(/* out */ Tps);
		SaveArchive<false>(Archive, Instances);
	}

	if (EnumHasAnyFlags(RoundtripFlags, ERoundtrip::TPS))
	{
		UE_LOGFMT(LogNessUObject, Display, "Loading UObjects from TPS archive...");
		FPropertyReader Archive(Tps);
		LoadArchive<false>(Archive, Instances);
	}

	FMemoryBatch Plain;
	TOptional<FMemoryPropertyBatchBindings> CustomsStorage;
	{
		NESS_WRITE_LOCK(RoundTrip);
		CustomsStorage.Emplace(GUE.Customs);
	}
	ON_SCOPE_EXIT
	{
		NESS_WRITE_LOCK(RoundTrip);
		CustomsStorage.Reset();
	};
	FMemoryPropertyBatchBindings& Customs = *CustomsStorage;

	static const FName SkipClasses[] = {
	"BodySetup", // Skips some structs due to native FCollisionResponse::operator==
	"NiagaraScript", "NiagaraNodeFunctionCall", "NiagaraMeshRendererProperties", // FNiagaraTypeDefinition::Serialize resets ClassStructOrEnum
	"PropertyBag", // PropertyBag can't be serialized directly in the memory roundtrip tests
	};

	const EDiffGather GatherMode = EDiffGather::All;

	// Map: OriginalInstance -> Diff Paths, that we use as an ignore list.
	// When a diff happens during the original vs TPS comparison we want to
	// exclude it during the original vs Ness::UE comparison.
	TMap<UObject*, FDiffSet> IgnoreDiffMap;

	if (EnumHasAnyFlags(RoundtripFlags, ERoundtrip::TPS))
	{
		// Diff original vs TPS
		UE_LOGFMT(LogNessUObject, Display, "Diffing UObjects roundtripped via TPS...");
		NESS_READ_LOCK(RoundTrip);
		FDiffContext DiffCtx = { FDefaultRuntime::MakeBindContext(Customs.Overlay), GatherMode };
		TUtf8StringBuilder<256> TpsDiffs;
		TArray<int32> TpsDiffIdxs;
		for (FInstance& Instance : Instances)
		{
			if (Algo::Find(SkipClasses, Instance.Orig->GetClass()->GetFName()))
			{
				continue;
			}

			if (DiffStructs(Instance.Orig, Instance.TPS, Instance.Id, /* in-out */ DiffCtx))
			{
				check(!DiffCtx.Diffs.IsEmpty());

				FDiffSet DiffSet = Flatten(DiffCtx.Diffs);
				check((GatherMode == EDiffGather::All) || (DiffSet.Num() == 1));

				GTpsDiff.Instances.Add(&Instance);
				PrintDiffs(/* out */ TpsDiffs, GIds.Indexer, DiffSet.Array());

				IgnoreDiffMap.Add(Instance.Orig, MoveTemp(DiffSet));

				DiffCtx.Reset();
				TpsDiffs.Append(" in ");
				TpsDiffs.Append(Instance.Orig->GetFullName());
				TpsDiffs.Append("\n");
				TpsDiffIdxs.Add(static_cast<int32>(&Instance - &Instances[0]));
				
				//FArchivedProperties Tmp;
				//FPropertyWriter(/* out */ Tmp).WriteProperties(Instance.Orig, Instance.Base);
				//FPropertyReader(Tmp).ReadProperties(Instance.UPS, Instance.Base);

				//FDiffContext TmpCtx = DiffCtx;
				//bool bOU = DiffStructs(Instance.Id, Instance.Orig, Instance.UPS, /* in-out */ TmpCtx);
				//bool bOT = DiffStructs(Instance.Id, Instance.Orig, Instance.TPS, /* in-out */ TmpCtx);
				//bool bOP = DiffStructs(Instance.Id, Instance.Orig, Instance.Ness, /* in-out */ TmpCtx);
				//TUtf8StringBuilder<256> TmpDiff;
				//PrintDiff(/* out */ TmpDiff, TmpCtx.Out, GIds.Indexer);
			}
		}
		GTpsDiff.Str = TpsDiffs.GetData();
		UE_LOGFMT(LogNessUObject, Display, "Detected {Diffs} diffs in {Objs} UObjects saved in a {KB}KB value stream using TPS", TpsDiffIdxs.Num(), Instances.Num(), Tps.Data.NumBytes() / 1024);
	}

	// Save
	uint32 NumTextDiffs = 0;
	UE_LOGFMT(LogNessUObject, Display, "Saving UObjects to Ness with InMemoryNames...");
	{
		NESS_WRITE_LOCK(RoundTrip);
		FMemoryBatchSaver Batch(Customs.Overlay, GUObjectArray.GetObjectArrayNum());
		SaveNess(Batch, Instances);
		Plain.Packet = Batch.Write(/* out */ Plain.RuntimeIds);

		if (EnumHasAnyFlags(PrintFlags, EPrint::Yaml))
		{
			NumTextDiffs += RoundtripTextForDiffTest(Plain.Packet, EMarkupFormat::Yaml, Instances);
		}
		if (EnumHasAnyFlags(PrintFlags, EPrint::Json))
		{
			NumTextDiffs += RoundtripTextForDiffTest(Plain.Packet, EMarkupFormat::Json, Instances);
		}
	}

	// Load
	uint32 NumNessDiffs = 0;
	{
		UE_LOGFMT(LogNessUObject, Display, "Loading UObjects from Ness...");
		TOptional<FMemoryBatchLoader> Batch;
		{
			NESS_READ_LOCK(RoundTrip);
			Batch.Emplace(Customs.Overlay, Plain.Packet, Plain.RuntimeIds);
		}
		LoadNess(*Batch, Instances);

		// Diff original vs Ness::UE
		UE_LOGFMT(LogNessUObject, Display, "Diffing UObjects roundtripped via Ness...");
		NESS_READ_LOCK(RoundTrip);
		Batch.Reset();
		FDiffContext DiffCtx = { FDefaultRuntime::MakeBindContext(Customs.Overlay), GatherMode };
		TUtf8StringBuilder<256> NessDiffPaths;

		for (FInstance& Instance : Instances)
		{
			if (Algo::Find(SkipClasses, Instance.Orig->GetClass()->GetFName()))
			{
				continue;
			}

			if (DiffStructs(Instance.Orig, Instance.Ness, Instance.Id, /* in-out */ DiffCtx))
			{
				check(!DiffCtx.Diffs.IsEmpty());

				FDiffSet DiffSet = Flatten(DiffCtx.Diffs);
				check((GatherMode == EDiffGather::All) || (DiffSet.Num() == 1));

				FDiffSet FiltertedDiffs;
				const FDiffSet* IgnoreDiffs = IgnoreDiffMap.Find(Instance.Orig);
				if (IgnoreDiffs)
				{
					FiltertedDiffs = DiffSet.Difference(*IgnoreDiffs);
				}

				FDiffSet& Diffs = IgnoreDiffs ? FiltertedDiffs : DiffSet;

				if (!Diffs.IsEmpty())
				{
					NessDiffPaths.Append("\n");
					GNessDiff.Instances.Add(&Instance);
					PrintDiffs(/* out */ NessDiffPaths, GIds.Indexer, Diffs.Array());

					//Batch.Reload(Instance.UPS, &Instance - Instances.GetData());
					NessDiffPaths.Append(" in ");
					NessDiffPaths.Append(Instance.Orig->GetFullName());
					++NumNessDiffs;
				}

				DiffCtx.Reset();
			}
		}
		GNessDiff.Str = NessDiffPaths.GetData();
		UE_LOGFMT(LogNessUObject, Display, "Finished diffing {Objs} UObjects saved in a {KB}KB value stream using Ness", Instances.Num(), Plain.Packet.GetSize() / 1024);
		UE_CLOGFMT(NumNessDiffs, LogNessUObject, Error, "Detected {Diffs} diffs in UObjects roundtripped via Ness:{DiffText}", NumNessDiffs, NessDiffPaths.ToString());
		for (const FInstance* Instance : GNessDiff.Instances)
		{
			if (Instance->Orig->IsA<UClass>())
			{
				// Stringify may crash on cloned classes which are missing their CDOs
				continue;
			}
			StringifyUObjectToJsonFile(Instance->Orig);
			StringifyUObjectToJsonFile(Instance->Ness);
		}
	}

	if (EnumHasAnyFlags(RoundtripFlags, ERoundtrip::UPS))
	{
		FArchivedProperties Ups;
		UE_LOGFMT(LogNessUObject, Display, "Saving UObjects to UPS archive...");
		{
			FPropertyWriter Archive(/* out */ Ups);
			SaveArchive<true>(Archive, Instances);
		}

		UE_LOGFMT(LogNessUObject, Display, "Loading UObjects from UPS archive...");
		{
			FPropertyReader Archive(Ups);
			LoadArchive<true>(Archive, Instances);
		}

		// Diff original vs UPS
		UE_LOGFMT(LogNessUObject, Display, "Diffing UObjects roundtripped via UPS...");
		NESS_READ_LOCK(RoundTrip);
		FDiffContext DiffCtx = { FDefaultRuntime::MakeBindContext(Customs.Overlay), GatherMode };
		TUtf8StringBuilder<256> UpsDiffs;
		TArray<int32> UpsDiffIdxs;
		for (FInstance& Instance : Instances)
		{
			if (Algo::Find(SkipClasses, Instance.Orig->GetClass()->GetFName()))
			{
				continue;
			}

			if (DiffStructs(Instance.Orig, Instance.UPS, Instance.Id, /* in-out */ DiffCtx))
			{
				check(!DiffCtx.Diffs.IsEmpty());

				FDiffSet DiffSet = Flatten(DiffCtx.Diffs);
				check((GatherMode == EDiffGather::All) || (DiffSet.Num() == 1));

				GUpsDiff.Instances.Add(&Instance);
				PrintDiffs(/* out */ UpsDiffs, GIds.Indexer, DiffSet.Array());
				
				DiffCtx.Reset();
				UpsDiffs.Append(" in ");
				UpsDiffs.Append(Instance.Orig->GetFullName());
				UpsDiffs.Append("\n");	
				UpsDiffIdxs.Add(static_cast<int32>(&Instance - &Instances[0]));
			}
		}
		GUpsDiff.Str = UpsDiffs.GetData();
		UE_LOGFMT(LogNessUObject, Display, "Detected {Diffs} diffs in {Objs} UObjects saved in a {KB}KB value stream using UPS", UpsDiffIdxs.Num(), Instances.Num(), Ups.Data.NumBytes() / 1024);
	}

	return NumTextDiffs + NumNessDiffs;
}

////////////////////////////////////////////////////////////////////////////////

#if UE_WITH_NESS

struct FScopedSaveHooks
{
	FORCENOINLINE FScopedSaveHooks(FLinkerSandbox* Sandbox)
	: SerializeOverrideFunc(GSerializeOverride)
	{
		SaveSandbox = Sandbox;
		GSerializeOverride = [] (const FSerializeOverrideContext& Context)
		{
			if (Context.Type != FSerializeOverrideContext::EType::WRITE)
			{
				return false;
			}

			SaveNess(*(Context.LinkerSave));
			return true;
		};
	}

	~FScopedSaveHooks()
	{
		GSerializeOverride = SerializeOverrideFunc;
	}

	static void SaveNess(FLinkerSave& LinkerSave)
	{
		SaveSandbox->SaveNess(LinkerSave);
	}

	bool (*SerializeOverrideFunc)(const FSerializeOverrideContext&) = nullptr;
	inline static FLinkerSandbox* SaveSandbox;
};

struct FScopedLoadHooks
{
	FScopedLoadHooks(FLinkerSandbox* Sandbox) : SerializeOverrideFunc(GSerializeOverride)
	{
		check(LoadSandbox == nullptr);
		LoadSandbox = Sandbox;
		GSerializeOverride = [] (const FSerializeOverrideContext& Context)
		{
			switch (Context.Type)
			{
			case FSerializeOverrideContext::EType::OBJECT:		return SerializeObject(Context);
			case FSerializeOverrideContext::EType::PROPERTIES:	return SerializeProperties(Context);
			default:											return false;
			}
		};
	}

	~FScopedLoadHooks()
	{
		if (LoadSandbox)
		{
			LoadSandbox->ClearLoadedNessPackages();
		}
		LoadSandbox = nullptr;
		GSerializeOverride = SerializeOverrideFunc;
	}

	static bool SerializeObject(const FSerializeOverrideContext& Context)
	{
		return LoadSandbox->LoadObject(Context);
	}
	static bool SerializeProperties(const FSerializeOverrideContext& Context)
	{
		return LoadSandbox->LoadProperties(Context);
	}

	bool (*SerializeOverrideFunc)(const FSerializeOverrideContext&) = nullptr;
	inline static FLinkerSandbox* LoadSandbox;
};
#else
struct FScopeEmptyBase
{
	FScopeEmptyBase() {}
	~FScopeEmptyBase() {}
};
struct FScopedSaveHooks : public FScopeEmptyBase
{
	FScopedSaveHooks(FLinkerSandbox* Sandbox) {};
};
struct FScopedLoadHooks : public FScopeEmptyBase
{
	FScopedLoadHooks(FLinkerSandbox* Sandbox) {};
};
class FLinkerSandbox
{
public:
	explicit FLinkerSandbox(ESandboxMode InSandboxMode) {}
	FString Save(TConstArrayView<UObject*>, TConstArrayView<FName>, EPrint) { return {}; }
	int32 LoadAndDiff(const FLinkerDiffSettings&, FDropPackagesFunc) { return 0; }
};
#endif // UE_WITH_NESS

// Transforms /Game/Package_01 which is represented as "/Game/Package" and number 1 into being
// represented as "/Game/Package_01" and number 0, so that number 0 can be replace by a new number.
// This works for packages named: /Game/Package_01, /Game/Package_02, ..., /Game/Package_10
static FName GenerateDroppedPackageName(FName Name, int32 NewNumber = 0)
{
	if (NewNumber == 0)
	{
		return MakeUniqueObjectName(nullptr, UPackage::StaticClass(), NAME_TrashedPackage);
	}
	if (Name.GetNumber())
	{
		Name = FName(*Name.ToString(), 0);
	}
	return FName(Name, NewNumber);
}

// Always drop all loaded blueprints even when roundtripping single assets,
// else they can hold stale references to blueprint generated classes inside the dropped packages.
static void CollectLoadedBlueprintsToDrop(TArray<UPackage*>& Packages)
{
	TSet<UPackage*> ExistingSet;
	ExistingSet.Reserve(Packages.Num());
	for (UPackage* Pkg : Packages)
	{
		ExistingSet.Add(Pkg);
	}

	TArray<UObject*> AllPackages;
	GetObjectsOfClass(UPackage::StaticClass(), AllPackages);

	for (UObject* PackageObj : AllPackages)
	{
		if (!PackageObj->HasAnyFlags(RF_WasLoaded) || PackageObj->HasAnyFlags(RF_NewerVersionExists))
		{
			continue;
		}
		UPackage* Package = Cast<UPackage>(PackageObj);
		if (Package->HasAnyPackageFlags(PKG_CompiledIn))
		{
			continue;
		}
		if (ExistingSet.Contains(Package))
		{
			continue;
		}

		bool bShouldDrop = false;
		ForEachObjectWithPackage(Package, [&bShouldDrop](UObject* Object)
		{
			UClass* Class = Object->GetClass();
			if (Class->HasAnyClassFlags(CLASS_CompiledFromBlueprint))
			{
				bShouldDrop = true;
				return false;
			}
			return true;
		});
		if (bShouldDrop)
		{
			Packages.Add(Package);
		}
	}
}

static void DropPackages(TArray<UPackage*>&& Packages, FDropPackagesFunc DropPackagesFunc, int32 NewNumber = INDEX_NONE)
{
	UE_LOGFMT(LogNessUObject, Display, "Dropping schemas for {Num} packages...", Packages.Num());
	// Drop schemas only for the saved packages.
	TArray<const UStruct*> Structs;
	TArray<const UEnum*> Enums;
	for (UPackage* Package : Packages)
	{
		ForEachObjectWithPackage(Package, [&Structs, &Enums](UObject* Object)
		{
			if(const UStruct* Struct = Cast<UStruct>(Object))
			{
				Structs.Add(Struct);
			}
			else if (const UEnum* Enum = Cast<UEnum>(Object))
			{
				Enums.Add(Enum);
			}
			return true;
		});
	}
	{
		NESS_WRITE_LOCK(RoundTrip);
		DropTypes(Structs, Enums);
	}

	// Drop all blueprints to not have any old ones lingering aobut, but keep their schemas.
	// Blueprint dependencies will be reloaded from disk using the legacy path.
	// Schemas from the original load should still match.
	CollectLoadedBlueprintsToDrop(Packages);
	UE_LOGFMT(LogNessUObject, Display, "Dropping {Num} packages...", Packages.Num());

	DropPackagesFunc(MoveTemp(Packages), NewNumber);
}

#if UE_WITH_NESS
void FLinkerSandbox::PinPackage(UPackage* Package)
{
	Ness::UE::PinPackage(Package, PinnedObjects);
}

void FLinkerSandbox::UnpinPackage(UPackage* Package)
{
	Ness::UE::UnpinPackage(Package, PinnedObjects);
}

FString FLinkerSandbox::Save(TConstArrayView<UObject*> Objects, TConstArrayView<FName> SkipPackages, EPrint InPrintFlags)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FLinkerRoundtrip_Save);
	checkf(SavedPackages.IsEmpty(), TEXT("FLinkerSandbox::Save can only be called once per instance"));
	PrintFlags = WithTextSupport(InPrintFlags);

	const TSet<FName> SkipPackageSet(SkipPackages);

	if (SandboxMode == ESandboxMode::Wipe)
	{
		IFileManager::Get().DeleteDirectory(*SandboxDir, /*RequireExists*/ false, /*Tree*/ true);
	}

	{
		TArray<UObject*> AllPackages;
		// Collect all packages
		if (!Objects.Num())
		{
			GetObjectsOfClass(UPackage::StaticClass(), AllPackages);
		}
		// Collect specified packages
		if (Objects.Num())
		{
			for (UObject* Object : Objects)
			{
				AllPackages.AddUnique(Object->GetPackage());
			}
		}

		// Filter out in-memory packages
		// and pin the remaining packages and their objects because UPackage::Save may trigger GC after bp compilation
		for (UObject* PackageObj : AllPackages)
		{
			if (!PackageObj->HasAnyFlags(RF_WasLoaded))
			{
				continue;
			}
			UPackage* Package = Cast<UPackage>(PackageObj);
			if (Package->HasAnyPackageFlags(PKG_CompiledIn))
			{
				continue;
			}

			// Packages explicitly excluded via -skipassets= (e.g. packages with corrupt data that crash during schema building).
			bool bExclude = SkipPackageSet.Contains(Package->GetFName());
			NumExcludedPackages += bExclude;
			if (bExclude)
			{
				continue;
			}

			SavedPackages.Add(Package);
			PinPackage(Package);
		}
	}
	const int32 NumPackagesToSave = SavedPackages.Num();


	UE_LOGFMT(LogNessUObject, Display, "Saving {NumPackagesToSave}/{TotalNum} packages...",
		NumPackagesToSave, NumPackagesToSave + NumExcludedPackages);

	uint32 NumSkippedSaves = 0;
	{
		FScopedSaveHooks SaveScope(this);

		TRACE_CPUPROFILER_EVENT_SCOPE(SavePackages);
		for (TArray<UPackage*>::TIterator It(SavedPackages); It; ++It)
		{
			UPackage* Package = *It;
			FSavePackageArgs SaveArgs;
			SaveArgs.TopLevelFlags = RF_Standalone;
			SaveArgs.SaveFlags = SAVE_Async;

			const FString Filename = GetRoundtripPackageFilename(Package);
			const bool bSkipSave = (SandboxMode == ESandboxMode::Bypass)
				|| (SandboxMode == ESandboxMode::Reuse && IFileManager::Get().FileExists(*Filename));
			NumSkippedSaves += bSkipSave;
			if (bSkipSave || SavePackage(Package, nullptr, Filename, SaveArgs))
			{
				SavedPackageNames.Add(Package->GetFName());
			}
			else
			{
				++NumExcludedPackages;
				UnpinPackage(Package);
				It.RemoveCurrent();
			}
		}

		UPackage::WaitForAsyncFileWrites();
		// Unpin remaining packages, no more GC is expected, and some DropPackage callbacks tend to recreate uobjects.
		for (UPackage* Package : SavedPackages)
		{
			UnpinPackage(Package);
		}
	}
	if (SandboxMode == ESandboxMode::Reuse && NumSkippedSaves)
	{
		UE_LOGFMT(LogNessUObject, Display, "Reused {NumReused} packages already saved in {Dir}", NumSkippedSaves, SandboxDir);
	}
	check(SavedPackages.Num() == SavedPackageNames.Num());
	return SandboxDir;
}

int32 FLinkerSandbox::LoadAndDiff(const FLinkerDiffSettings& DiffSettings, FDropPackagesFunc DropPackagesFunc)
{
	int32 RoundtripResult = 0;
	TRACE_CPUPROFILER_EVENT_SCOPE(FLinkerRoundtrip_LoadAndDiff);

	TArray<UPackage*> BasePackages;
	TArray<UPackage*> NessPackages;
	const int32 NumPackages = SavedPackages.Num();
	uint32 NumIgnoredDiffs = 0;
	uint32 NumDetectedDiffs = 0;
	uint32 NumOverrideDiffs = 0;
	uint32 NumTextDiffs = 0;
	uint32 NumSkippedPackages = 0;

	// Roundtrip Ness and diff against base (TPS or UPS)
	// Fresh skip set for this pass; the Ness load below fills it (per-object and whole-package skips).
	SkippedObjects.Reset();

	{
		TRACE_CPUPROFILER_EVENT_SCOPE(DropSavedPackages);
		DropPackages(CopyTemp(SavedPackages), DropPackagesFunc);
		for (FName PackageName : SavedPackageNames)
		{
			UE_CLOGFMT(!!FindObjectFast<UPackage>(/*Outer*/nullptr, PackageName),
				LogNessUObject, Warning, "Package {Package} still exists after drop, it was probably reloaded. "
				"It may cause false-postive diffs since both object graphs may load on top of this existing package",
				PackageName);
		}
	}

	{
		TRACE_CPUPROFILER_EVENT_SCOPE(LoadNessPackages);
		if (SandboxMode == ESandboxMode::Bypass)
		{
			NessPackages = LoadPackages(TEXT("bypass"));
		}
		else
		{
			FScopedLoadHooks LoadScope(this);
			NessPackages = LoadPackages(TEXT("ness"));

			for (FName PackageName : SavedPackageNames)
			{
				const TUniquePtr<FLoadingHooks>* Hooks = LoadingNessPackages.Find(PackageName);
				NumSkippedPackages += !(Hooks && Hooks->IsValid());
			}
		}
	}

	{
		TRACE_CPUPROFILER_EVENT_SCOPE(DropNessPackages);
		DropPackages(CopyTemp(NessPackages), DropPackagesFunc, FLinkerSandbox::NessNumber);
	}

	{
		TRACE_CPUPROFILER_EVENT_SCOPE(LoadBasePackages);
		BasePackages = LoadPackages(TEXT("base"));
	}

	{
		TRACE_CPUPROFILER_EVENT_SCOPE(DropBasePackages);
		DropPackages(CopyTemp(BasePackages), DropPackagesFunc, FLinkerSandbox::BaseNumber);
	}

	ObjectPacketReport.Print();

	{
		TRACE_CPUPROFILER_EVENT_SCOPE(DiffPackages);
		UE_LOGFMT(LogNessUObject, Display, "Diffing {Num} packages...", NumPackages);

		EParallelForFlags Flags = EParallelForFlags::Unbalanced;
		Flags |= FPlatformMisc::IsDebuggerPresent() ? EParallelForFlags::ForceSingleThread : EParallelForFlags::None;

		FDiffObjectFilter Filter =
		{
			DiffSettings.BypassNativeIdenticalStructs,
			DiffSettings.IgnoreStructs,
			DiffSettings.IgnorePropertiesForStructs,
			DiffSettings.IgnorePropertiesForBases,
		};

		std::atomic<uint32> NumDiffs = 0;
		std::atomic<uint32> NumIgnored = 0;
		std::atomic<uint32> NumOverrides = 0;

		FGCScopeGuard GCGuard;
		// Make batches big enough to dispatch to around the number of allowed reference collector worker context
		constexpr int32 MaxConcurrentBatches = 16;
		const int32 DiffMinBatchSize = FMath::Max(128, FMath::DivideAndRoundUp(NumPackages, MaxConcurrentBatches));
		ParallelFor(TEXT("DiffPackage"), NumPackages, DiffMinBatchSize,
			[this, &NumDiffs, &NumIgnored, &NumOverrides, &BasePackages, &NessPackages, &Filter, &DiffSettings](int32 I)
		{
			FDiffObjectContext Ctx = CreateDefaultDiffObjectContext(BasePackages[I], NessPackages[I], Filter, DiffSettings.DiffFunctions, FLinkerSandbox::BaseNumber, FLinkerSandbox::NessNumber);
			Ctx.SkippedObjects = SkippedObjects.Num() ? &SkippedObjects : nullptr;
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(DiffObjects);
				DiffObjects(Ctx);
			}
			if (Ctx.Diffs.Num())
			{
				TUtf8StringBuilder<2048> Diff;
				PrintDiff(Diff, Ctx);
				UE_LOGFMT(LogNessUObject, Display, "");
				UE_LOGFMT(LogNessUObject, Error, "Detected diff in package {PackageName}:\n{Diff}",
					SavedPackageNames[I], Diff.ToString());
				++NumDiffs;

				{
					TRACE_CPUPROFILER_EVENT_SCOPE(PrintToMarkup);
					if (FLinkerLoad* Linker = NessPackages[I]->GetLinker())
					{
						PrintPackage(*Linker, WithTextSupport(EPrint::Yaml | EPrint::Json));
					}
				}

				{
					TRACE_CPUPROFILER_EVENT_SCOPE(StringifyToJson);
					const FDiffObjectNode& RootNode = Ctx.Diffs.Last();
					const FDiffObjectNode* ObjectDiffNode = GetObjectDiffNode(Ctx);
					StringifyUObjectToJsonFile(static_cast<const UObject*>(RootNode.A));
					StringifyUObjectToJsonFile(static_cast<const UObject*>(RootNode.B));
					if (ObjectDiffNode && ObjectDiffNode != &RootNode)
					{
						StringifyUObjectToJsonFile(static_cast<const UObject*>(ObjectDiffNode->A));
						StringifyUObjectToJsonFile(static_cast<const UObject*>(ObjectDiffNode->B));
					}
				}
			}
			else if (Ctx.NumIgnoredDiffs)
			{
				++NumIgnored;
			}

			if (Ctx.OverrideDiffs.Num())
			{
				FOverridableManager& OverrideManager = FOverridableManager::Get();

				TStringBuilder<2048> OverrideDiffs;
				for (FDiffOverride& Diff : Ctx.OverrideDiffs)
				{
					const FOverriddenPropertySet* OverridesA = OverrideManager.GetOverriddenProperties(Diff.A);
					const FOverriddenPropertySet* OverridesB = OverrideManager.GetOverriddenProperties(Diff.B);

					OverrideDiffs << TEXT("A: ") << Diff.A->GetPathName() << TEXT("\n");
					OverrideDiffs << TEXT("A overrides:\n") << (OverridesA ? OverridesA->ToDebugString() : FString(TEXT("NULL"))) << TEXT("\n");
					OverrideDiffs << TEXT("B overrides:\n") << (OverridesB ? OverridesB->ToDebugString() : FString(TEXT("NULL"))) << TEXT("\n");
				}

				UE_LOGFMT(LogNessUObject, Display, "");
				UE_LOGFMT(LogNessUObject, Error, "Detected override diff in package {PackageName}:\n{Diff}",
					SavedPackageNames[I], OverrideDiffs.ToString());
				++NumOverrides;
			}
		}, Flags);
		NumIgnoredDiffs = NumIgnored;
		NumDetectedDiffs = NumDiffs;
		NumOverrideDiffs = NumOverrides;
	}

	RoundtripResult = NumDetectedDiffs + NumOverrideDiffs + NumTextDiffs;
	UE_LOGFMT(LogNessUObject, Display, "");
	UE_CLOGFMT(RoundtripResult, LogNessUObject, Display, "See log file for paths to text dumps of diffing objects.");
	UE_LOGFMT(LogNessUObject, Display, "----------------------------------------");
	UE_LOGFMT(LogNessUObject, Display, "Linker Roundtripping Stats");
	UE_LOGFMT(LogNessUObject, Display, "----------------------------------------");
	UE_LOGFMT(LogNessUObject, Display, "Loaded packages:      {Num}", SavedPackageNames.Num());
	UE_LOGFMT(LogNessUObject, Display, "Excluded packages:    {NumExcludedPackages}", NumExcludedPackages);
	UE_LOGFMT(LogNessUObject, Display, "Skipped packages:     {NumSkippedPackages}", NumSkippedPackages);
	UE_LOGFMT(LogNessUObject, Display, "Loaded exports:       {NumLoaded}", GetUObjectLoadStats().NumLoadedExports.load());
	UE_LOGFMT(LogNessUObject, Display, "Full exports:         {NumFull}", GetUObjectLoadStats().NumLoadedFullExports.load());
	UE_LOGFMT(LogNessUObject, Display, "Skipped exports:      {NumSkipped}", GetUObjectLoadStats().NumSkippedExports.load());
	UE_LOGFMT(LogNessUObject, Display, "Incomplete exports:   {NumIncomplete}", GetUObjectLoadStats().NumIncompleteExports.load());
	UE_LOGFMT(LogNessUObject, Display, "Loaded property bags: {NumPropertyBags}", GetUObjectLoadStats().NumLoadedPropertyBags.load());
	UE_LOGFMT(LogNessUObject, Display, "Bound meta schemas:   {NumMetaBound}", GetUObjectLoadStats().NumBoundMetaSchemas.load());
	UE_LOGFMT(LogNessUObject, Display, "Updated load plans:   {NumPlansUpdated}", GetUObjectLoadStats().NumUpdatedLoadPlans.load());
	UE_LOGFMT(LogNessUObject, Display, "Freed bindings:       {NumFreed} ({NumImmediate} immediate, {NumParked} parked, {NumDrained} drained, {NumLeft} still parked, peak {Peak} parked)",
		GetUObjectLoadStats().NumFreedBindings.load(), GetUObjectLoadStats().NumImmediateBindingFrees.load(), GetUObjectLoadStats().NumParkedBindings.load(),
		GetUObjectLoadStats().NumDrainedBindings.load(), GUE.Factories->ExpiredBindings.Num(), GetUObjectLoadStats().PeakParkedBindings.load());
	UE_LOGFMT(LogNessUObject, Display, "Ignored diffs:        {NumIgnored}", NumIgnoredDiffs);
	UE_LOGFMT(LogNessUObject, Display, "Detected diffs:       {NumDiffs}", NumDetectedDiffs);
	UE_LOGFMT(LogNessUObject, Display, "Override diffs:       {NumOverrideDiffs}", NumOverrideDiffs);
	UE_CLOGFMT(EnumHasAnyFlags(PrintFlags, EPrint::Yaml | EPrint::Json),
			  LogNessUObject, Display, "Text diffs:           {NumTextDiffs}", NumTextDiffs);
	UE_LOGFMT(LogNessUObject, Display, "----------------------------------------");
	UE_LOGFMT(LogNessUObject, Display, "Result: {Status}", RoundtripResult ? "Failure" : "Success");

	TRACE_CPUPROFILER_EVENT_FLUSH();
	
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(CollectGarbage);
		UE_LOGFMT(LogNessUObject, Log, "Collecting garbage...");
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	}

	return RoundtripResult;
}
#endif // UE_WITH_NESS

////////////////////////////////////////////////////////////////////////////////

FLinkerRoundtrip::FLinkerRoundtrip(ESandboxMode SandboxMode) : Impl(MakeUnique<FLinkerSandbox>(SandboxMode)) {}
FLinkerRoundtrip::~FLinkerRoundtrip() = default;
FString FLinkerRoundtrip::Save(TConstArrayView<UObject*> Objects, TConstArrayView<FName> SkipPackages, EPrint PrintFlags)
{
	return Impl->Save(Objects, SkipPackages, PrintFlags);
}
int32 FLinkerRoundtrip::LoadAndDiff(const FLinkerDiffSettings& DiffSettings, FDropPackagesFunc DropPackagesFunc)
{
	return Impl->LoadAndDiff(DiffSettings, DropPackagesFunc);
}

////////////////////////////////////////////////////////////////////////////////

#if UE_WITH_NESS
FLinkerSandbox& GetTestPackageSandbox()
{
	static FLinkerSandbox GTestPackageSandbox(ESandboxMode::Wipe);
	checkf(IsNessCommandlineEnabled(), TEXT("Using Ness test packages requires the '-ness' command line argument."));
	return GTestPackageSandbox;
}
#endif

bool SaveTestPackage(UPackage* Package, UObject* Asset, const FString& Filename, const FSavePackageArgs& SaveArgs)
{
	bool bDidSave = false;
#if UE_WITH_NESS
	FScopedSaveHooks SaveScope(&GetTestPackageSandbox());
	bDidSave = SavePackage(Package, Asset, Filename, SaveArgs);
#endif
	return bDidSave;
}

UPackage* LoadTestPackage(UPackage* Package, const FString& Filename, ELoadFlags LoadFlags)
{
#if UE_WITH_NESS
	FScopedLoadHooks LoadScope(&GetTestPackageSandbox());
	Package = LoadPackage(Package, FPackagePath::FromLocalPath(Filename), LoadFlags);
#endif
	return Package;
}

////////////////////////////////////////////////////////////////////////////////

static void PrintPackage(TFunctionRef<FUObjectPacket ()> ReadPacket, const UPackage& Package, EPrint PrintFlags)
{
	auto LaunchPrintPackageTask = [&ReadPacket, &Package](EMarkupFormat Format)
	{
		FUObjectPacket Packet = ReadPacket();
		if (!Packet.IsValid())
		{
			return;
		}

		::UE::Tasks::Launch(TEXT("RoundtripPrint"), [
			Packet = MoveTemp(Packet),
			Format,
			Name = Package.GetFName(),
			PackagePath = Package.GetLoadedPath()
		] () {
			PrintPackageToFile(Packet, Format, Name, PackagePath);
		});
	};

	if (EnumHasAnyFlags(PrintFlags, EPrint::Yaml))
	{
		LaunchPrintPackageTask(EMarkupFormat::Yaml);
	}
	if (EnumHasAnyFlags(PrintFlags, EPrint::Json))
	{
		LaunchPrintPackageTask(EMarkupFormat::Json);
	}
}

static void PrintPackage(const FLinkerSave& Linker, EPrint PrintFlags)
{
	PrintPackage([&Linker] { return ReadUObjectPacket(Linker); }, *Linker.LinkerRoot, PrintFlags);
}

static void PrintPackage(FLinkerLoad& Linker, EPrint PrintFlags)
{
	if (const int64 PacketOffset = FindUObjectPacket(Linker); PacketOffset > 0)
	{
		PrintPackage([&Linker, PacketOffset] { return ReadUObjectPacket(Linker, PacketOffset); }, *Linker.LinkerRoot, PrintFlags);
	}
}

TArray<UPackage*> GatherLoadedPackages(TConstArrayView<UObject*> Objects, TConstArrayView<FName> SkipPackages)
{
	const TSet<FName> SkipPackageSet(SkipPackages);

	TArray<UObject*> GatheredObjects;

	if (Objects.IsEmpty())
	{
		static constexpr EObjectFlags SkipFlags =  RF_MirroredGarbage|RF_InheritableComponentTemplate;
		for (TObjectIterator<UObject> Iter(SkipFlags); Iter; ++Iter)
		{
			UObject* Object = *Iter;
			if (IncludeObject(Object))
			{
				GatheredObjects.Add(Object);
			}
		}
		Objects = GatheredObjects;
	}

	TArray<UObject*> AllPackages;
	for (UObject* Object : Objects)
	{
		AllPackages.AddUnique(Object->GetPackage());
	}

	if (!AllPackages.Num())
	{
		GetObjectsOfClass(UPackage::StaticClass(), AllPackages);
	}

	TArray<UPackage*> Packages;
	for (UObject* PackageAsObject : AllPackages)
	{
		UPackage* Package = Cast<UPackage>(PackageAsObject);
		if (SkipPackageSet.Contains(Package->GetFName()))
		{
			continue;
		}
		if (Package->HasAnyFlags(RF_HasExternalPackage|RF_WasLoaded))
		{
			Packages.Add(Package);
		}
	}
	return Packages;
}

int32 ResavePackages(TConstArrayView<UObject*> Objects, TConstArrayView<FName> SkipPackages, EPrint PrintFlags)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ResavePackages);

	PrintFlags = WithTextSupport(PrintFlags);
	const TArray<UPackage*> Packages = GatherLoadedPackages(Objects, SkipPackages);
	FPinnedMap PackagePins;
	for (UPackage* Package : Packages)
	{
		PinPackage(Package, PackagePins);
	}

	UE_LOGFMT(LogNessUObject, Display, "Saving {Num} packages...", Packages.Num());

#if UE_WITH_NESS
	static decltype(GSerializeOverride) PrevOverride = GSerializeOverride;
	if (PrevOverride != nullptr) // null when resaving without the Ness payload (-ness=bind)
	{
		static EPrint SavePrintFlags;
		SavePrintFlags = PrintFlags;
		static auto SaveThunk = [] (const FSerializeOverrideContext& Context)
		{
			check(PrevOverride != nullptr);
			bool bRet = PrevOverride(Context);

			if (Context.Type != FSerializeOverrideContext::EType::SAVED)
			{
				return bRet;
			}

			if (!EnumHasAnyFlags(SavePrintFlags, EPrint::Json | EPrint::Yaml))
			{
				return bRet;
			}

			PrintPackage(*Context.LinkerSave, SavePrintFlags);

			return true;
		};

		GSerializeOverride = SaveThunk;
	}
	ON_SCOPE_EXIT { GSerializeOverride = PrevOverride; };
#endif // UE_WITH_NESS

	FSavePackageArgs SaveArgs;
	SaveArgs.TopLevelFlags = RF_Standalone;
	SaveArgs.SaveFlags = SAVE_Async;

	int32 NumSaved = 0;
	for (UPackage* Package : Packages)
	{
		FString Filename = GetResavePackageFilename(Package);
		if (!SavePackage(Package, nullptr, Filename, SaveArgs))
		{
			continue;
		}

		++NumSaved;

#if UE_WITH_NESS
		if (EnumHasAnyFlags(PrintFlags, EPrint::Stringify))
		{
			StringifyUObjectToJsonFile(Package);
		}
#endif // UE_WITH_NESS
	}

	UPackage::WaitForAsyncFileWrites();

	for (UPackage* Package : Packages)
	{
		UnpinPackage(Package, PackagePins);
	}

	UE_LOGFMT(LogNessUObject, Display, "Saved {Num}/{Total} packages.", NumSaved, Packages.Num());
	return 0;
}

} // namespace Ness::UE

////////////////////////////////////////////////////////////////////////////////

#if NESS_WITH_TEXT

namespace Ness::UE
{

class FStableNameBatchIds final : public FStableBatchIds
{
	TConstArrayView<FSensitiveName> Names;
public:
	FStableNameBatchIds(FSchemaBatchId Batch, TConstArrayView<FSensitiveName> InNames) : FStableBatchIds(Batch), Names(InNames) {}
	using FStableBatchIds::AppendString;

	virtual uint32				NumNames() const override							{ return static_cast<uint32>(Names.Num()); }
	virtual void				AppendString(FUtf8Builder& Out, FNameId Name) const override { Names[Name.Idx].AppendString(Out); }
};

[[nodiscard]] static FSchemaBatchId ParseBatch(
	TArray64<uint8>& OutData,
	TArray<FStructView>& OutObjects,
	FUtf8StringView MarkupView,
	EMarkupFormat MarkupFormat=EMarkupFormat::Yaml)
{
	// Parse markup
	switch (MarkupFormat)
	{
	case EMarkupFormat::Yaml: ParseYamlBatch(OutData, MarkupView); break;
	case EMarkupFormat::Json: ParseJsonBatch(OutData, MarkupView); break;
	}

	// Grab and mount parsed schemas
	FByteReader It(MakeMemoryView(OutData));
	const uint32 SchemasSize = It.Grab<uint32>();
	FMemoryView SchemasView = It.GrabSlice(SchemasSize);
	const FSchemaBatch* Schemas = ValidateSchemas(SchemasView);
	FSchemaBatchId Batch = MountReadSchemas(Schemas);

	// Grab parsed objects
	while (uint64 NumBytes = It.GrabVarIntU())
	{	
		FByteReader ObjIt(It.GrabSlice(NumBytes));
		FStructSchemaId Schema = { ObjIt.Grab<uint32>() };
		OutObjects.Add(FStructView::Make({ Schema, Batch }, ObjIt, It.Peek()));
	}
	
	return Batch;
}

static uint32 RoundtripText(
	const FBatchIds& BatchIds,
	TConstArrayView<FStructView> Objects,
	TConstArrayView<FInstance> Instances,
	ESchemaFormat Format,
	EMarkupFormat MarkupFormat,
	FUtf8StringBuilderBase& OutMarkup)
{
	// Print markup
	UE_LOGFMT(LogNessUObject, Log, "Printing to Ness text using {Format}...", ToString(Format));
	OutMarkup.Reserve(INT_MAX);
	switch (MarkupFormat)
	{
	case EMarkupFormat::Yaml: PrintYamlBatch(OutMarkup, BatchIds, Objects); break;
	case EMarkupFormat::Json: PrintJsonBatch(OutMarkup, BatchIds, Objects); break;
	}
	FUtf8StringView MarkupView = OutMarkup.ToView();

	// Parse text markup
	UE_LOGFMT(LogNessUObject, Log, "Parsing Ness text using {Format}...", ToString(Format));
	TArray64<uint8> Data;
	TArray<FStructView> ParsedObjects;
	FSchemaBatchId ParsedBatch = ParseBatch(Data, ParsedObjects, MarkupView, MarkupFormat);

	uint32 NumDiffs = 0;
	if (Format == ESchemaFormat::StableNames && Instances.Num())
	{
		UE_LOGFMT(LogNessUObject, Display, "Diffing Ness parsed objects using {Format}...", ToString(Format));

		// Diff schemas
		check(!DiffSchemas(BatchIds.GetBatchId(), ParsedBatch));

		// Diff objects
		check(Objects.Num() == ParsedObjects.Num());
		check(Objects.Num() >= Instances.Num());
		const int32 NumObjects = FMath::Min(Objects.Num(), ParsedObjects.Num());
		TUtf8StringBuilder<256> Diffs;
		for (int32 I = 0; I < NumObjects; ++I)
		{
			FStructView In = Objects[I];
			FStructView Parsed = ParsedObjects[I];
			FReadDiffPath DiffPath;
			if (DiffStruct(In, Parsed, DiffPath))
			{
				PrintDiff(Diffs, BatchIds, DiffPath);
				Diffs.Append(" in ");
				if (I < Instances.Num())
				{
					Diffs.Append(Instances[I].PathName);
				}
				else
				{
					Diffs.Append("<default instance>");
				}
				Diffs.Append("\n");
				++NumDiffs;
			}
		}
		const TCHAR* Extension = (MarkupFormat == EMarkupFormat::Yaml) ? TEXT("yaml") : TEXT("json");
		UE_LOGFMT(LogNessUObject, Display, "Finished diffing {Objs} Ness parsed objects from {KB}KB {Format} text using StableNames", NumObjects, OutMarkup.Len() >> 10, Extension);
		UE_CLOGFMT(NumDiffs, LogNessUObject, Error, "Detected {NumDiffs} diffs in Ness parsed {Format} text:\n{Diffs}", NumDiffs, Extension, Diffs.ToString());
	}

	// Unmount parsed schemas
	UnmountReadSchemas(ParsedBatch);
	return NumDiffs;
}

class FBatchTextRoundtripper
{
public:
	FBatchTextRoundtripper(const FUObjectPacket& Packet, ESchemaFormat InFormat, EMarkupFormat InMarkupFormat)
	: Format(InFormat)
	, MarkupFormat(InMarkupFormat)
	{
		// Read FNames when using Stable Names (InMemoryNames packets have no names section)
		if (Format == ESchemaFormat::StableNames)
		{
			FByteReader It(Packet.GetNameStream());
			Names = ReadStableNames(It);
		}

		const FSchemaBatch* SavedSchemas = ValidateSchemas(Packet.GetSchemas());
		FSchemaBatchId Batch = MountReadSchemas(SavedSchemas);

		// Read objects
		{
			FByteReader It(Packet.GetValueStream());
			while (uint64 NumBytes = It.GrabVarIntU())
			{
				FByteReader ObjIt(It.GrabSlice(NumBytes));
				verify(ObjIt.Grab<uint32>() == FMagics::SliceMarker);
				FStructSchemaId Id = { ObjIt.Grab<uint32>() };
				Objects.Add(FStructView::Make({ Id, Batch }, ObjIt, It.Peek()));
			}
		}

		// Read default instances stored on the side, keyed by object index
		if (FMemoryView Stream = Packet.GetDefaultInstanceStream(); !Stream.IsEmpty())
		{
			FByteReader It(Stream);
			while (uint64 NumBytes = It.GrabVarIntU())
			{
				FByteReader InstanceIt(It.GrabSlice(NumBytes));
				(void)InstanceIt.Grab<uint32>(); // object index
				const FStructSchemaId DefaultInstanceId = { InstanceIt.Grab<uint32>() };
				DefaultInstances.Add(FStructView::Make({ DefaultInstanceId, Batch }, InstanceIt, It.Peek()));
			}
		}

		// Read property bags stored on the side
		if (FMemoryView Stream = Packet.GetPropertyBagStream(); !Stream.IsEmpty())
		{
			FByteReader It(Stream);
			while (uint64 NumBytes = It.GrabVarIntU())
			{
				FByteReader BagIt(It.GrabSlice(NumBytes));
				const FStructSchemaId PropertyBagId = { BagIt.Grab<uint32>() };
				PropertyBags.Add(FStructView::Make({ PropertyBagId, Batch }, BagIt, It.Peek()));
			}
		}

		check(!Objects.IsEmpty());

		// Create BatchIds 
		if (Format == ESchemaFormat::StableNames)
		{
			BatchIds = MakeUnique<FStableNameBatchIds>(Batch, Names);
		}
		else
		{
			BatchIds = MakeUnique<FMemoryBatchIds>(Batch, GIds.Indexer);
		}
	}

	~FBatchTextRoundtripper()
	{
		UnmountReadSchemas(BatchIds->GetBatchId());
	}

	uint32 RoundtripTextForDiffTest(TConstArrayView<FInstance> Instances) const
	{
		check(DefaultInstances.IsEmpty());
		check(PropertyBags.IsEmpty());
		TUtf8StringBuilder<64> Markup;
		uint32 NumDiffs = RoundtripText(*BatchIds, Objects, Instances, Format, MarkupFormat, Markup);
		FStringView Filename = (Format == ESchemaFormat::InMemoryNames) ?
			TEXTVIEW("DiffTest_InMemoryNames") : TEXTVIEW("DiffTest_StableNames");
		FString MarkupPath = FPaths::Combine(GetRoundtripDir(), Filename);
		MarkupPath += GetMarkupExtension(MarkupFormat);
		WriteTextFile(Markup.ToView(), *MarkupPath);
		return NumDiffs;
	}

	uint32 RoundtripTextForPackage() const
	{
		const TArray<FStructView> AllStructs = GetAllStructs();
		TUtf8StringBuilder<64> Markup;
		return RoundtripText(*BatchIds, AllStructs, {}, Format, MarkupFormat, Markup);
	}

	void PrintPackageToFile(const UPackage* Package) const
	{
		PrintPackageToFile(Package->GetFName(), Package->GetLoadedPath());
	}

	void PrintPackageToFile(FName PackageName, const FPackagePath& LoadedPath) const
	{
		PrintMarkup(*GetMarkupFilename(PackageName, LoadedPath, MarkupFormat));
	}

private:
	static void WriteTextFile(FUtf8StringView MarkupView, const TCHAR* MarkupPath)
	{
		if (TUniquePtr<FArchive> FileWriter(IFileManager::Get().CreateFileWriter(MarkupPath)); FileWriter)
		{
			UE_LOGFMT(LogNessUObject, Log, "Writing {MarkupPath} ({KB}KB)",
					MarkupPath, MarkupView.Len() >> 10);
			FileWriter->Serialize((void*)MarkupView.GetData(), MarkupView.Len());
		}
	}

	void PrintMarkup(const TCHAR* MarkupPath) const
	{
		const TArray<FStructView> AllStructs = GetAllStructs();
		TUtf8StringBuilder<64> Markup;
		Markup.Reserve(2 << 10);
		switch (MarkupFormat)
		{
		case EMarkupFormat::Yaml: PrintYamlBatch(Markup, *BatchIds, AllStructs); break;
		case EMarkupFormat::Json: PrintJsonBatch(Markup, *BatchIds, AllStructs); break;
		}
		WriteTextFile(Markup.ToView(), MarkupPath);
	}

	TArray<FStructView> GetAllStructs() const
	{
		TArray<FStructView> AllObjects;
		AllObjects.Reserve(Objects.Num() + DefaultInstances.Num() + PropertyBags.Num());
		AllObjects.Append(Objects);
		AllObjects.Append(DefaultInstances);
		AllObjects.Append(PropertyBags);
		return AllObjects;
	}

	TArray<FStructView>			Objects;
	TArray<FStructView>			DefaultInstances;
	TArray<FStructView>			PropertyBags;
	TArray<FSensitiveName>		Names;
	TUniquePtr<FBatchIds>		BatchIds;
	ESchemaFormat				Format;
	EMarkupFormat				MarkupFormat;
};

static uint32 RoundtripTextForDiffTest(const FUObjectPacket& Packet, EMarkupFormat MarkupFormat, TConstArrayView<FInstance> Instances)
{
	return FBatchTextRoundtripper(Packet, ESchemaFormat::InMemoryNames, MarkupFormat).RoundtripTextForDiffTest(Instances);
}

static void RoundtripTextForPackage(const FUObjectPacket& Packet, EMarkupFormat MarkupFormat)
{
	FBatchTextRoundtripper(Packet, ESchemaFormat::StableNames, MarkupFormat).RoundtripTextForPackage();
}

static void PrintPackageToFile(const FUObjectPacket& Packet, EMarkupFormat MarkupFormat, FName PackageName, const FPackagePath& LoadedPath)
{
	FBatchTextRoundtripper(Packet, ESchemaFormat::StableNames, MarkupFormat).PrintPackageToFile(PackageName, LoadedPath);
}

} // namespace Ness::UE

#endif // NESS_WITH_TEXT
