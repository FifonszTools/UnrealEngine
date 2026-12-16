// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceSubsystem.h"
#include "CadenceSceneGraph.gen.h"
#include "Component.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "IVersePredictsModule.h"
#include "UObject/Package.h"
#include "VerseString.h"
#include "VerseValue.h"
#include "VerseVM/VVMContentScope.h"
#include "VerseVM/VVMVerseClass.h"

DEFINE_LOG_CATEGORY_STATIC(LogCadencePredictsVars, Log, All);
DEFINE_LOG_CATEGORY_STATIC(LogCadencePredicts, Log, All);

namespace UE::CadenceSceneGraph::Private
{
	static bool GLogPredicts = false;
	static FAutoConsoleVariableRef CVarLogPredicts(
		TEXT("cadence.SceneGraph.LogPredicts"),
		GLogPredicts,
		TEXT("Print the messages Verse passes to LogPredicts."));

	static const TCHAR* GetNetModeName(const UWorld* World)
	{
		switch (World ? World->GetNetMode() : NM_MAX)
		{
		case NM_Standalone: return TEXT("Standalone");
		case NM_DedicatedServer: return TEXT("DedicatedServer");
		case NM_ListenServer: return TEXT("ListenServer");
		case NM_Client: return TEXT("Client");
		default: return TEXT("NoWorld");
		}
	}

	/** The object if it is a Verse class instance, the only kind with <predicts> vars, else null. */
	static UObject* ToVerseObject(const FVerseValue& Object)
	{
		UObject* AsObject = Object.IsUObject() ? Object.AsUObjectChecked().Get() : nullptr;
		return (AsObject != nullptr && Cast<UVerseClass>(AsObject->GetClass()) != nullptr) ? AsObject : nullptr;
	}

	/** Warns once per class and name, since a typo would otherwise look like a desync. */
	static void WarnUnknownVar(const UObject& Object, const verse::string& VarName)
	{
		static TSet<FString> Warned;
		const FString Key = FString::Printf(TEXT("%s.%s"), *Object.GetClass()->GetPathName(), *VerseStringToFString(VarName));
		if (!Warned.Contains(Key))
		{
			Warned.Add(Key);
			UE_LOGF(LogCadencePredictsVars, Warning, "MarkPredictsVarDirty: '%ls' is not a <predicts> var of %ls; nothing is marked.",
				*VerseStringToFString(VarName), *Object.GetClass()->GetName());
		}
	}
}

namespace verse
{
	void Cadence::MarkPredictsVarDirty(FVerseValue const& Object, verse::string const& VarName)
	{
		using namespace UE::CadenceSceneGraph::Private;

		UObject* VerseObject = ToVerseObject(Object);
		if (VerseObject == nullptr)
		{
			return;
		}

		/** VersePredicts marks any name it is given, and the serializer cannot send a field the class does not have. */
		const UVerseClass* VerseClass = CastChecked<UVerseClass>(VerseObject->GetClass());
		const FAnsiString VarNameAnsi{StringCast<ANSICHAR>(*VarName).Get()};
		if (VerseClass->FindPredictsVar(VarNameAnsi) == nullptr)
		{
			WarnUnknownVar(*VerseObject, VarName);
			return;
		}

		const UObject* WorldContext = verse::FContentScopeGuard::GetActiveScope()->GetWorldContext();
		UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
		VersePredicts().ServerMarkObjectFieldDirty(World, VerseObject, VarName);
	}

	void Cadence::LogPredicts(TNonNullPtr<verse::component> Source, verse::string const& Message)
	{
		using namespace UE::CadenceSceneGraph::Private;

		if (!GLogPredicts)
		{
			return;
		}

		/** The PIE instance tells single-process PIE worlds apart: they all carry the map's name. */
		const UWorld* World = Source->GetWorld();
		UE_LOGF(LogCadencePredicts, Log, "[%ls PIE%d %ls] Frame=%llu ServerFrame=%llu Resim=%d: %ls",
			World ? *World->GetName() : TEXT("None"),
			World ? World->GetOutermost()->GetPIEInstanceID() : INDEX_NONE,
			GetNetModeName(World),
			UCadenceSubsystem::GetCadenceFrameNumber(World),
			UCadenceSubsystem::GetCadenceServerFrameNumber(World),
			UCadenceSubsystem::IsResimulatingFrame(World) ? 1 : 0,
			*VerseStringToFString(Message));
	}

	void Cadence::MarkPredictsVarsDirty(FVerseValue const& Object)
	{
		using namespace UE::CadenceSceneGraph::Private;

		UObject* VerseObject = ToVerseObject(Object);
		if (VerseObject == nullptr)
		{
			return;
		}

		/** PredictsVars holds each class's own vars, so walk the hierarchy. ServerMarkObjectFieldDirty skips @predicts_extern vars itself. */
		const UVerseClass* VerseClass = CastChecked<UVerseClass>(VerseObject->GetClass());
		const UObject* WorldContext = verse::FContentScopeGuard::GetActiveScope()->GetWorldContext();
		UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
		VerseClass->ForEachClassInHierarchy([VerseObject, World](const UVerseClass* Class)
		{
			for (const TPair<FAnsiString, FPredictsVarInfo>& Var : Class->PredictsVars)
			{
				VersePredicts().ServerMarkObjectFieldDirty(World, VerseObject, FStringToVerseString(FString(*Var.Key)));
			}
			return true;
		});
	}
}
