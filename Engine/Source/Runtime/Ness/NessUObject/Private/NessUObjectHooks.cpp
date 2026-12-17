// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessUObjectHooks.h"

#if UE_WITH_NESS

#include "NessDrainBinding.h"
#include "NessLinker.h"
#include "NessLoadingHooks.h"
#include "NessLog.h"
#include "NessThreadCheck.h"
#include "NessUObjectGlobals.h"
#include "NessUObjectLoad.h"
#include "NessUObjectPacketInternal.h"
#include "NessUObjectSave.h"
#include "NessUObjectStatsInternal.h"
#include "HAL/CriticalSection.h"
#include "HAL/IConsoleManager.h"
#include "Logging/StructuredLog.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Parse.h"
#include "Misc/ScopeLock.h"
#include "Serialization/Archive.h"
#include "UObject/LinkerLoad.h"
#include "UObject/LinkerSave.h"
#include "UObject/Package.h"
#include "UObject/PropertyBagRepository.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectThreadContext.h"

namespace Ness::UE
{

////////////////////////////////////////////////////////////////////////////////

static int32 GetExportIndex(UObject* Object)
{
	FLinkerLoad* LinkerLoad = Object->GetLinker();

	int32 ExportIndex = Object->GetLinkerIndex();
	const FObjectExport& Export = LinkerLoad->ExportMap[ExportIndex];
	check(Export.Object == Object);

	return ExportIndex;
}

////////////////////////////////////////////////////////////////////////////////
#if UE_NESS_HOOKS_REPORT
namespace Diagnostic
{

static bool GLoadingHooksReportEnabled = false;
static FAutoConsoleVariableRef CVarLoadingHooksReport(
	TEXT("ness.UE.Diagnostic.EnableLoadingHooksReport"),
	GLoadingHooksReportEnabled,
	TEXT("Records how the Ness load hooks load each package and export, see GetLoadingHooksReport"));

static FCriticalSection GLoadingHooksReportLock;
static FLoadingHooksReport GLoadingHooksReport;

FLoadingHooksReport GetLoadingHooksReport()
{
	FScopeLock ScopeLock(&GLoadingHooksReportLock);
	return GLoadingHooksReport;
}

static FLoadingHooksReport::FPackage& FindOrAddReportPackage(const FLinkerLoad& LinkerLoad)
{
	const FName PackageName = LinkerLoad.LinkerRoot ? LinkerLoad.LinkerRoot->GetFName() : FName();
	FLoadingHooksReport::FPackage& Package = GLoadingHooksReport.Packages.FindOrAdd(PackageName);
	if (Package.Exports.IsEmpty())
	{
		Package.Exports.SetNumZeroed(LinkerLoad.ExportMap.Num());
	}
	return Package;
}

static void ReportPackageLoad(const FLinkerLoad* LinkerLoad, FLoadingHooksReport::EPackageLoad Load)
{
	if (!GLoadingHooksReportEnabled || LinkerLoad == nullptr)
	{
		return;
	}

	FScopeLock ScopeLock(&GLoadingHooksReportLock);
	FindOrAddReportPackage(*LinkerLoad).Package = Load;
}

static void ReportExportLoad(const FLinkerLoad* LinkerLoad, int32 ExportIndex, FLoadingHooksReport::EExportLoad Load)
{
	if (!GLoadingHooksReportEnabled || LinkerLoad == nullptr)
	{
		return;
	}

	FScopeLock ScopeLock(&GLoadingHooksReportLock);
	TArray<FLoadingHooksReport::EExportLoad>& Exports = FindOrAddReportPackage(*LinkerLoad).Exports;
	if (Exports.IsValidIndex(ExportIndex))
	{
		Exports[ExportIndex] = Load;
	}
}

} // namespace Diagnostic

#define UE_NESS_HOOKS_REPORT_PACKAGE(LinkerLoad, Load)				Diagnostic::ReportPackageLoad(LinkerLoad, Diagnostic::FLoadingHooksReport::EPackageLoad::Load)
#define UE_NESS_HOOKS_REPORT_EXPORT(LinkerLoad, ExportIndex, Load)	Diagnostic::ReportExportLoad(LinkerLoad, ExportIndex, Diagnostic::FLoadingHooksReport::EExportLoad::Load)
#else
#define UE_NESS_HOOKS_REPORT_PACKAGE(LinkerLoad, Load)
#define UE_NESS_HOOKS_REPORT_EXPORT(LinkerLoad, ExportIndex, Load)
#endif // UE_NESS_HOOKS_REPORT

////////////////////////////////////////////////////////////////////////////////
FLoadingHooks::FLoadingHooks(FState&& State, int64 PacketPos)
: Resolver(State.LinkerLoad)
, BatchLoader(Resolver, GUE.Customs, ReadUObjectPacket(State.LinkerLoad, PacketPos), State.NameRemap)
{
}

bool FLoadingHooks::MatchSchemas() const
{
	return BatchLoader.MatchSchemas();
}

void FLoadingHooks::Prepare()
{
	GetUObjectLoadStats().NumHookedPackages.fetch_add(1, std::memory_order_relaxed);
	BatchLoader.Prepare();
}

bool FLoadingHooks::OnSerializeProperties(FArchive& Archive, UObject* Object)
{
	FUObjectSerializeContext& SerializeContext = *FUObjectThreadContext::Get().GetSerializeContext();
	check(Object == SerializeContext.SerializedObject);

	const int32 ExportIndex = GetExportIndex(Object);
	if (!BatchLoader.LoadProperties(Object, ExportIndex))
	{
		return false;
	}
	UE_NESS_HOOKS_REPORT_EXPORT(Object->GetLinker(), ExportIndex, Properties);

#if WITH_EDITOR
	const FObjectExport& Export = Object->GetLinker()->ExportMap[ExportIndex];

	int64 Pos = Archive.Tell();
	check(Pos == SerializeContext.SerializedObjectScriptStartOffset);

	check(SerializeContext.SerializedObjectScriptStartOffset == Export.SerialOffset + Export.ScriptSerializationStartOffset);

	const int64 ScriptSerializationSize = Export.ScriptSerializationEndOffset - Export.ScriptSerializationStartOffset;
	check(ScriptSerializationSize >= 0);

	Pos += ScriptSerializationSize;
	check(Pos - Export.SerialOffset == Export.ScriptSerializationEndOffset);

	Archive.Seek(Pos);
#else
	// todo: SerializedObjectScriptStartOffset does not exist in client builds
	unimplemented();
#endif

	return true;
}

bool FLoadingHooks::OnSerializeObject(FArchive& Archive, UObject* Object)
{
	if (Object == nullptr)
	{
		return true;
	}

	const int32 ExportIndex = GetExportIndex(Object);
	if (BatchLoader.GetObjectPayloadType(ExportIndex) != EObjectPayloadType::Full)
	{
		return false;
	}

	FUObjectSerializeContext& SerializeContext = *FUObjectThreadContext::Get().GetSerializeContext();
	check(Object == SerializeContext.SerializedObject);

	// UObject::Serialize preloads the class and its defaults ahead of the property block, warn since the class should already be loaded
	UClass* Class = Object->GetClass();
	if (Class->HasAnyFlags(RF_NeedLoad))
	{
		UE_LOGFMT(LogNessUObject, Warning, "Class '{Class}' of Full export '{Object}' still needs loading in the Ness object hook, preloading it", Class->GetPathName(), Object->GetPathName());
		Archive.Preload(Class);
		if (!Object->HasAnyFlags(RF_ClassDefaultObject) && Class->GetDefaultsCount() > 0)
		{
			Archive.Preload(Class->GetDefaultObject());
		}
	}

	BatchLoader.LoadObject(Object, ExportIndex);
	UE_NESS_HOOKS_REPORT_EXPORT(Object->GetLinker(), ExportIndex, Full);
	return true;
}



////////////////////////////////////////////////////////////////////////////////
static FCriticalSection					GHooksMapLock;
static TMap<UPTRINT, FLoadingHooks*>	GHooksMap;

static void EndHooks(UPTRINT Key)
{
	FLoadingHooks* Hooks = nullptr;
	{
		FScopeLock Lock(&GHooksMapLock);
		GHooksMap.RemoveAndCopyValue(Key, Hooks);
	}
	// The hooks own the batch loader and its mount, bindings dropped during the load can only be destroyed after it
	NESS_ASSERT_UNLOCKED();
	{
		NESS_READ_LOCK(Hook_End);
		delete Hooks;
	}
	DrainBindings();
}

static bool FindHooks(UPTRINT Key, FLoadingHooks*& OutHooks)
{
	FScopeLock Lock(&GHooksMapLock);
	if (FLoadingHooks** Hooks = GHooksMap.Find(Key))
	{
		OutHooks = *Hooks;
		return true;
	}
	return false;
}

static void PublishHooks(UPTRINT Key, FLoadingHooks* Hooks)
{
	FScopeLock Lock(&GHooksMapLock);
	checkf(!GHooksMap.Contains(Key), TEXT("Hooks published twice for the same linker, a linker is serialized from one thread at a time (see FLinkerLoad::Mutex)"));
	GHooksMap.Add(Key, Hooks);
}

void HooksSystemInit()
{
#if WITH_EDITOR
	/* FDelegateHandle Handle = */ FCoreUObjectDelegates::OnEndLoadPackage.AddLambda(
		[] (const FEndLoadPackageContext& Context)
		{
			for (const UPackage* Package : Context.LoadedPackages)
			{
				const FLinkerLoad* Linker = Package->GetLinker();
				UPTRINT Key = UPTRINT(Linker);
				EndHooks(Key);
			}
		}
	);
#endif
	/* FDelegateHandle Handle = */ FCoreDelegates::OnGetOnScreenMessages.AddLambda(
		[] (FCoreDelegates::FSeverityMessageMap& Out)
		{
			FString Line = FString::Printf(
				TEXT("Ness: pkgs:%-7d objs:%-7d skip:%-7d inc:%-7d"),
				GetUObjectLoadStats().NumHookedPackages.load(std::memory_order_relaxed),
				GetUObjectLoadStats().NumLoadedExports.load(std::memory_order_relaxed),
				GetUObjectLoadStats().NumSkippedExports.load(std::memory_order_relaxed),
				GetUObjectLoadStats().NumIncompleteExports.load(std::memory_order_relaxed)
			);

			auto Info = FCoreDelegates::EOnScreenMessageSeverity::Info;
			Out.Add(Info, FText::FromString(Line));
		}
	);
}

bool ShouldUseHooks(FArchive& Archive, const UObject* Object)
{
	if (!Archive.IsLoading() || !Archive.IsPersistent() || Archive.HasAnyPortFlags(PPF_Duplicate|PPF_DuplicateForPIE))
	{
		return false;
	}

	// Placeholder objects have a dynamically synthesized class that has nothing to do with the schema the
	// data was saved against. Skip them for now.
	// Todo: handle placeholders in a better way so that we don't look at unrelated schemas (we might need
	// to do some impersonation as well).
	if (::UE::FPropertyBagRepository::IsPropertyBagPlaceholderObject(Object))
	{
		UE_NESS_HOOKS_REPORT_EXPORT(Object->GetLinker(), Object->GetLinkerIndex(), Ignored);
		return false;
	}

	return true;
}

static FLoadingHooks* BeginHooks(UPTRINT Key)
{
	FLinkerLoad& Linker = *(FLinkerLoad*)Key;
	int64 PacketOffset = FindUObjectPacket(Linker);
	if (PacketOffset < 0)
	{
		UE_NESS_HOOKS_REPORT_PACKAGE(&Linker, NoPacket);
		return nullptr;
	}

	FName EmptyName;
	FLoadingHooks::FState State = {
		.LinkerLoad = Linker,
		.NameRemap = {FSensitiveName(EmptyName), FSensitiveName(EmptyName)},
	};
	FLoadingHooks* Hooks;
	{
		NESS_READ_LOCK(Hook_Begin);
		Hooks = new FLoadingHooks(MoveTemp(State), PacketOffset);
	}
	return Hooks;
}

static FLoadingHooks* FindOrInstallHooks(UPTRINT Key)
{
	FLoadingHooks* Hooks = nullptr;
	if (FindHooks(Key, Hooks))
	{
		return Hooks;
	}

	Hooks = BeginHooks(Key);
	if (Hooks == nullptr)
	{
		return nullptr;
	}

	bool bMatched;
	{
		NESS_READ_LOCK(Hook_FindInstall);
		bMatched = Hooks->MatchSchemas();
	}
	if (!bMatched)
	{
		const FLinkerLoad& Linker = *(FLinkerLoad*)Key;
		UE_LOGFMT(LogNessUObject, Warning, "Ness schema mismatch in {Package}; skipping Ness serialization", Linker.LinkerRoot ? Linker.LinkerRoot->GetName() : FString(TEXT("<unknown>")));
		UE_NESS_HOOKS_REPORT_PACKAGE(&Linker, SchemaMismatch);
		PublishHooks(Key, nullptr);
		{
			NESS_READ_LOCK(Hook_Mismatch);
			delete Hooks;
		}
		return nullptr;
	}

	PublishHooks(Key, Hooks);
	UE_NESS_HOOKS_REPORT_PACKAGE((const FLinkerLoad*)Key, Hooked);
	Hooks->Prepare();
	return Hooks;
}

static bool SerializeProperties(const FSerializeOverrideContext& Context)
{
	UObject* Object = const_cast<UObject*>(Context.Object);
	FArchive* Archive = Context.Archive;

	if (!ShouldUseHooks(*Archive, Object))
	{
		return false;
	}

	const FLinkerLoad* Linker = Object->GetLinker();
	if (Linker == nullptr)
	{
		return false;
	}

	FLoadingHooks* Hooks = FindOrInstallHooks(UPTRINT(Linker));
	if (Hooks == nullptr)
	{
		return false;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(SerializeProperties);

	check(Archive != nullptr);
	return Hooks->OnSerializeProperties(*Archive, Object);
}

static bool SerializeObject(const FSerializeOverrideContext& Context)
{
	UObject* Object = const_cast<UObject*>(Context.Object);

	if (Object == nullptr)
	{
		return true;
	}

	FLinkerLoad* Linker = Object->GetLinker();
	check(Linker != nullptr);

	if (!ShouldUseHooks(*Linker, Object))
	{
		return false;
	}

	FLoadingHooks* Hooks = FindOrInstallHooks(UPTRINT(Linker));

	// hooks not in use?
	if (Hooks == nullptr)
	{
		return false;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(SerializeObject);

	return Hooks->OnSerializeObject(*Linker, Object);
}

static bool GObjectPacketReportEnabled = false;
static FCriticalSection GObjectPacketReportLock;
static FUObjectPacketReport GObjectPacketReport;

void SetObjectPacketReportEnabled(bool bEnabled)
{
	GObjectPacketReportEnabled = bEnabled;
}

FUObjectPacketReport GetObjectPacketReport()
{
	FScopeLock ScopeLock(&GObjectPacketReportLock);
	return GObjectPacketReport;
}

static void SerializeSave(const FSerializeOverrideContext& Context)
{
	FLinkerSave* Linker = Context.LinkerSave;
	check(Linker != nullptr);

	FUObjectPacket Packet;
	if (GObjectPacketReportEnabled)
	{
		FScopeLock ScopeLock(&GObjectPacketReportLock);
		Packet = SaveUObjectPacket(*Linker, &GObjectPacketReport);
	}
	else
	{
		Packet = SaveUObjectPacket(*Linker);
	}
	if (!Packet.IsValid())
	{
		return;
	}

	WriteUObjectPacket(*Linker, Packet);
}

void NotifyTypeRegistered(const UField* Field);
void NotifyTypeUnregistered(const UField* Field);

void SetEngineHooks(EHookMode Mode)
{
#if WITH_EDITOR
	static auto LoadThunk = [] (const FSerializeOverrideContext& Context)
	{
		switch (Context.Type)
		{
		case FSerializeOverrideContext::EType::OBJECT:		return SerializeObject(Context);
		case FSerializeOverrideContext::EType::PROPERTIES:	return SerializeProperties(Context);
		}
		return false;
	};

	static auto SaveThunk = [] (const FSerializeOverrideContext& Context)
	{
		if (Context.Type != FSerializeOverrideContext::EType::WRITE)
		{
			return false;
		}

		SerializeSave(Context);
		return true;
	};

	static auto LoadSaveThunk = [] (const FSerializeOverrideContext& Context)
	{
		return SaveThunk(Context) ? true : LoadThunk(Context);
	};

	const bool bLoad = (Mode == EHookMode::All || Mode == EHookMode::Load);
	const bool bSave = (Mode == EHookMode::All || Mode == EHookMode::Save);

	decltype(GSerializeOverride) Thunk = nullptr;

	if (bLoad)
	{
		Thunk = LoadThunk;
		HooksSystemInit();
	}

	if (bSave)
	{
		Thunk = (Thunk != nullptr) ? LoadSaveThunk : SaveThunk;
	}

	GSerializeOverride = Thunk;

	if (Mode != EHookMode::None)
	{
		GTypeHook = [](const FTypeHookContext& Context)
		{
			switch (Context.Type)
			{
			case FTypeHookContext::EType::Registered:	NotifyTypeRegistered(Context.Field); break;
			case FTypeHookContext::EType::Unregistered:	NotifyTypeUnregistered(Context.Field); break;
			}
		};
	}
#endif // WITH_EDITOR
}

} // namespace Ness::UE

#else // UE_WITH_NESS

#include "NessUObjectStatsInternal.h"

namespace Ness::UE
{

void SetObjectPacketReportEnabled(bool bEnabled)
{
}

FUObjectPacketReport GetObjectPacketReport()
{
	return FUObjectPacketReport();
}

} // namespace Ness::UE

#endif // UE_WITH_NESS
