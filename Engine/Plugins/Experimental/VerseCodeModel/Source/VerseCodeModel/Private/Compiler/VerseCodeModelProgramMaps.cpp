// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/VerseCodeModelProgramMaps.h"

#include "Containers/SetUtilities.h"
#include "Misc/Paths.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModelInternal.h"

#include "uLang/Semantics/DataDefinition.h"
#include "uLang/Semantics/Definition.h"
#include "uLang/Semantics/Expression.h"
#include "uLang/Semantics/SemanticClass.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Semantics/SemanticScope.h"
#include "uLang/Syntax/VstNode.h"

namespace UE::VerseCodeModel::Private
{
static int32 FindOrAddPathId(FProgramMaps& Maps, const UE::Core::FVersePath& VersePath)
{
	const uint32 Hash = GetTypeHash(VersePath);
	FSetElementId PathId = Maps.Paths.FindIdByHash(Hash, VersePath);
	if (!PathId.IsValidId())
	{
		Maps.Paths.AddByHash(Hash, VersePath);
		PathId = Maps.Paths.FindIdByHash(Hash, VersePath);
	}

	return PathId.AsInteger();
}

/** Not to be held across FindOrAddPathId, which can move the entries. */
static FProgramPathEntry& GetMutableEntry(FProgramMaps& Maps, int32 PathId)
{
	return Maps.Paths.Get(FSetElementId::FromInteger(PathId)).Value;
}

static void AddInheritanceEdge(FProgramMaps& Maps, const uLang::CClass* Super, int32 SubtypeId)
{
	if (Super == nullptr)
	{
		return;
	}

	const UE::Core::FVersePath SuperVersePath = GetClassVersePath(*Super);
	if (!SuperVersePath.IsValid())
	{
		return;
	}

	// A class cannot inherit itself, but a generic and one of its instantiations share a Verse path,
	// and an edge from a path to itself would make every implementor of it look cyclic.
	const int32 SuperId = FindOrAddPathId(Maps, SuperVersePath);
	if (SuperId == SubtypeId)
	{
		return;
	}

	Maps.DirectSubtypes.FindOrAdd(SuperId).AddUnique(SubtypeId);
	Maps.DirectSupertypes.FindOrAdd(SubtypeId).AddUnique(SuperId);
}
}

namespace UE::VerseCodeModel
{

void BuildProgramMaps(const uLang::CSemanticProgram& Program, FProgramMaps& OutMaps)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("UE::VerseCodeModel::BuildProgramMaps");

	using namespace UE::VerseCodeModel::Private;

	Program.IterateRecurseLogicalScopes(
		[&OutMaps](const uLang::CLogicalScope& Scope) -> uLang::EVisitResult
		{
			for (const uLang::TSRef<uLang::CDefinition>& Definition : Scope.GetDefinitions())
			{
				const UE::Core::FVersePath DefinitionVersePath = GetVersePath(*Definition);
				if (!DefinitionVersePath.IsValid())
				{
					continue;
				}

				const int32 DefinitionId = FindOrAddPathId(OutMaps, DefinitionVersePath);
				FProgramPathEntry& DefinitionEntry = GetMutableEntry(OutMaps, DefinitionId);

				const bool bIsPrototype = Definition->GetPrototypeDefinition() == &*Definition;
				if (DefinitionEntry.Definition != nullptr && !bIsPrototype)
				{
					continue;
				}

				DefinitionEntry.Definition = &*Definition;

				if (Definition->GetKind() == uLang::CDefinition::EKind::Module)
				{
					// Listed under its parent and given an entry of its own, so an empty module still describes.
					OutMaps.ModuleChildren.FindOrAdd(DefinitionId);
					const UE::Core::FVersePath ParentVersePath = GetVersePathParent(DefinitionVersePath);
					if (ParentVersePath.IsValid())
					{
						const int32 ParentId = FindOrAddPathId(OutMaps, ParentVersePath);
						OutMaps.ModuleChildren.FindOrAdd(ParentId).Submodules.AddUnique(DefinitionId);
					}
				}
			}

			if (Scope.GetKind() != uLang::CScope::EKind::Class)
			{
				return uLang::EVisitResult::Continue;
			}

			const uLang::CClass& Class = static_cast<const uLang::CClass&>(Scope);
			const UE::Core::FVersePath ClassVersePath = GetClassVersePath(Class);
			if (!ClassVersePath.IsValid())
			{
				return uLang::EVisitResult::Continue;
			}

			const int32 ClassId = FindOrAddPathId(OutMaps, ClassVersePath);
			{
				FProgramPathEntry& ClassEntry = GetMutableEntry(OutMaps, ClassId);

				const bool bIsGeneric = Class._Generalized == &Class;
				if (ClassEntry.Class != nullptr && !bIsGeneric)
				{
					return uLang::EVisitResult::Continue;
				}

				if (ClassEntry.Class == nullptr)
				{
					OutMaps.ClassIds.Add(ClassId);
				}

				ClassEntry.Class = &Class;
			}

			if (const UE::Core::FVersePath ParentVersePath = GetVersePathParent(ClassVersePath); ParentVersePath.IsValid())
			{
				const int32 ParentId = FindOrAddPathId(OutMaps, ParentVersePath);
				OutMaps.ModuleChildren.FindOrAdd(ParentId).Classes.AddUnique(ClassId);
			}

			AddInheritanceEdge(OutMaps, Class._Superclass, ClassId);

			for (const uLang::CClass* SuperInterface : Class._SuperInterfaces)
			{
				AddInheritanceEdge(OutMaps, SuperInterface, ClassId);
			}

			for (const uLang::TSRef<uLang::CDefinition>& Definition : Class.GetDefinitions())
			{
				const uLang::CDataDefinition* Field = Definition->AsNullable<uLang::CDataDefinition>();
				if (Field == nullptr)
				{
					continue;
				}

				if (const UE::Core::FVersePath FieldVersePath = GetVersePath(*Field); FieldVersePath.IsValid())
				{
					GetMutableEntry(OutMaps, FindOrAddPathId(OutMaps, FieldVersePath)).Field = Field;
				}
			}

			return uLang::EVisitResult::Continue;
		});

	// After the sweep rather than within it: the sweep can replace a class's entry with its generic, and the classes
	// listed under a file are the ones that are left.
	TMap<const Verse::Vst::Snippet*, FString> FileKeys;
	for (const int32 ClassId : OutMaps.ClassIds)
	{
		const uLang::CExprClassDefinition* ClassAst = OutMaps.GetEntry(ClassId).Class->GetAstNode();
		const Verse::Vst::Node* ClassVst = ClassAst != nullptr ? ClassAst->GetMappedVstNode() : nullptr;
		if (ClassVst == nullptr)
		{
			continue;
		}

		const Verse::Vst::Snippet* Snippet = ClassVst->FindSnippet();
		const FString* FileKey = FileKeys.Find(Snippet);
		if (FileKey == nullptr)
		{
			const FString SnippetPath = ToFString(ClassVst->GetSnippetPath());
			FileKey = &FileKeys.Add(Snippet, SnippetPath.IsEmpty() ? FString() : MakeProgramFileKey(SnippetPath));
		}

		if (!FileKey->IsEmpty())
		{
			OutMaps.ClassesByFile.FindOrAdd(*FileKey).Add(ClassId);
		}
	}
}

FString MakeProgramFileKey(const FString& FilePath)
{
	// What FPaths::IsSamePath compares. The map compares its keys without regard to case, as IsSamePath does on Windows only.
	FString FileKey = FPaths::ConvertRelativePathToFull(FilePath);
	FPaths::RemoveDuplicateSlashes(FileKey);
	return FileKey;
}

} // namespace UE::VerseCodeModel
