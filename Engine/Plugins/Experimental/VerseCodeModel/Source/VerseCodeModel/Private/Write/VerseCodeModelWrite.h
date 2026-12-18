// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Types/VerseCodeModelType.h"

class FVerseCodeModel;
class FVerseCodeModelProgramReader;
class FVerseCodeModelClass;
class FVerseCodeModelScope;
class FVerseCodeModelField;
class FVerseCodeModelBlockClause;
class FVerseCodeModelFunction;
class FVerseCodeModelNode;
class FVerseCodeModelValue;
class FVerseCodeModelVerseModule;

namespace Verse::Vst
{
struct Node;
}

namespace UE::VerseCodeModel::Private
{
class FRefusalReasons;
}

namespace UE::VerseCodeModel
{

struct FWriter
{
	/** How RegenerateClassSourceText and RegenerateFileSourceText have made their texts since the process started. */
	struct FRegenerateStats
	{
		/** Made by writing the edits into the file's own text. */
		int32 SplicedNum = 0;

		/** Printed whole from a syntax tree, which reformats a file that had a text. */
		int32 WholeFileNum = 0;

		/** Why the last text counted in WholeFileNum was not made by writing the edits into the file's own text. */
		FString LastWholeFileReason;

		/** Texts made by writing edits that add, remove or replace something, parsed before they were kept. */
		int32 ResultParseNum = 0;

		/** Such texts not parsed, being the text the regeneration before made of the same file and parsed. */
		int32 ResultParseCacheHitNum = 0;

		/** Functions with an edited body written whole as printed, where the others were written by what they differ from their source by. */
		int32 FunctionPrintedNum = 0;
	};

	static const FRegenerateStats& GetRegenerateStats();

	/**
	 * @param Companions	Other modified classes declared in the same file, whose pending writes go into the
	 *						text as well. Each file is regenerated from the last compiled tree, so a class saved
	 *						alone would put the file back to that tree everywhere but its own declaration.
	 * @param ModuleCompanions	Modules with modified members declared in the same file, whose kept members' writes go in too.
	 */
	static bool RegenerateClassSourceText(
		const FVerseCodeModelProgramReader& Reader,
		const FVerseCodeModelClass& Class,
		FString& OutSourceText,
		TConstArrayView<const FVerseCodeModelClass*> Companions = TConstArrayView<const FVerseCodeModelClass*>(),
		TConstArrayView<const FVerseCodeModelVerseModule*> ModuleCompanions = TConstArrayView<const FVerseCodeModelVerseModule*>());

	static bool SaveClass(
		const FVerseCodeModelProgramReader& Reader,
		const FVerseCodeModelClass& Class,
		TConstArrayView<const FVerseCodeModelClass*> Companions = TConstArrayView<const FVerseCodeModelClass*>(),
		TConstArrayView<const FVerseCodeModelVerseModule*> ModuleCompanions = TConstArrayView<const FVerseCodeModelVerseModule*>());

	/**
	 * The text of the file at FilePath with the writes of the modified classes it declares, Classes, and of the members it
	 * declares of each of Modules: made in the file's own text when every write can be, and otherwise printed whole from its
	 * syntax tree, which reformats it. With no class, the file's compiled tree is found through a member of one of Modules.
	 *
	 * @param bOutDeclaresNothing	When given, whether the text is left with no declaration: only its `using` lines, or nothing
	 */
	static bool RegenerateFileSourceText(
		const FVerseCodeModelProgramReader& Reader,
		const FString& FilePath,
		TConstArrayView<const FVerseCodeModelClass*> Classes,
		TConstArrayView<const FVerseCodeModelVerseModule*> Modules,
		FString& OutSourceText,
		bool* bOutDeclaresNothing = nullptr);

	/**
	 * The file of its own a module FVerseCodeModel::AddModule made is declared in, built whole from the module: its
	 * declaration, with the steps of its path the folders do not spell around it, and every member it holds.
	 */
	static bool RegenerateAddedModuleSourceText(
		const FVerseCodeModelProgramReader& Reader,
		const FVerseCodeModelVerseModule& Module,
		FString& OutSourceText);

	/**
	 * RegenerateFileSourceText, written to the file; a file left declaring nothing is deleted. False, with the reason logged,
	 * for a file that may not be written.
	 */
	static bool SaveFile(
		const FVerseCodeModelProgramReader& Reader,
		const FString& FilePath,
		TConstArrayView<const FVerseCodeModelClass*> Classes,
		TConstArrayView<const FVerseCodeModelVerseModule*> Modules);

	/**
	 * The class's declaration regenerated whole for a host to embed: its skeleton from the class itself, every member
	 * inserted into it, every name spelled plain, no archetype member elided. Needs no program but for a kept function,
	 * which is reprinted from the compiled syntax tree.
	 */
	static bool BuildDeclarationText(
		const FVerseCodeModelProgramReader& Reader,
		const FVerseCodeModelClass& Class,
		FString& OutText);

	static FString ExportValueText(
		const FVerseCodeModelProgramReader& Reader,
		const FVerseCodeModelScope& Scope,
		const FVerseCodeModelValue& Value);

	static FString ExportFieldText(
		const FVerseCodeModelProgramReader& Reader,
		const FVerseCodeModelScope& Scope,
		const FVerseCodeModelField& Field);

	static FString ExportClassText(
		const FVerseCodeModelProgramReader& Reader,
		const FVerseCodeModelClass& Class);

	static FString ExportFunctionText(
		const FVerseCodeModelProgramReader& Reader,
		const FVerseCodeModelScope& Scope,
		const FVerseCodeModelFunction& Function);

	/**
	 * The three exports above for a node alone, written in the scope of the class or module that holds it, through its
	 * model. Empty, with the reason logged, for a node no open class or module holds.
	 */
	static FString ExportValueText(const FVerseCodeModelValue& Value);

	static FString ExportFieldText(const FVerseCodeModelField& Field);

	static FString ExportFunctionText(const FVerseCodeModelFunction& Function);

	/**
	 * The scope that holds Node and the reader of its model: a class as the model's instance at its path, a module as
	 * the node the model keeps. Null, with OutReader untouched, for a node no open class or module holds.
	 */
	static const FVerseCodeModelScope* FindHeldOwningScope(const FVerseCodeModelNode& Node, const FVerseCodeModelProgramReader*& OutReader);

	/**
	 * Whether a declaration Class keeps from its source uses the member at MemberProgramVersePath, or an override of it,
	 * by what the compiled program resolved each name to.
	 *
	 * @param Signature	Which overload, for a function; empty for a field.
	 */
	static bool KeptDeclarationsUseMember(
		const FVerseCodeModelProgramReader& Reader,
		const FVerseCodeModelClass& Class,
		const UE::Core::FVersePath& MemberProgramVersePath,
		const FString& Signature);

	/**
	 * Gives every function and block clause Class keeps from its source the texts the next save writes for them, with the
	 * renames no build has seen applied, and has each body tree follow. Not an edit: the write intents stay.
	 *
	 * @param RenamedPaths	The members the rename moved, old path to new, as the model has them.
	 */
	static void RespellKeptBodies(
		const FVerseCodeModelProgramReader& Reader,
		FVerseCodeModelClass& Class,
		const TMap<UE::Core::FVersePath, UE::Core::FVersePath>& RenamedPaths,
		const FString& OldName,
		const FString& NewName);

	/**
	 * Makes Function a kept declaration again when what it would write whole is what its source declares, once the
	 * renames no build has seen are applied: an edit put back by hand is no edit. False, with nothing changed, when it
	 * declares anything else, and for a function the source does not declare.
	 */
	static bool KeepFunctionDeclaredAsSource(FVerseCodeModelFunction& Function);

	/** KeepFunctionDeclaredAsSource for a block clause, whose only text is its body. */
	static bool KeepBlockClauseDeclaredAsSource(FVerseCodeModelBlockClause& BlockClause);

	static UE::Core::FVersePath ResolveDeclaredType(
		const FVerseCodeModelProgramReader& Reader,
		const FVerseCodeModelScope& Scope,
		const FString& NameText,
		TConstArrayView<FString> UsingModulePaths,
		Private::FRefusalReasons& OutReasons);

	static FVerseCodeModelType ParseDeclaredType(
		const FVerseCodeModelProgramReader& Reader,
		const FVerseCodeModelScope& Scope,
		const Verse::Vst::Node& TypeVst,
		TConstArrayView<FString> UsingModulePaths,
		Private::FRefusalReasons& OutReasons);

	static bool IsUsingNode(const Verse::Vst::Node& Node);

	/** FVerseCodeModel::ToProgramVersePath, for the writer's free functions. */
	static UE::Core::FVersePath ToProgramVersePath(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath);

	/** The current path of the class the program declares at ProgramVersePath; null unless it was renamed. */
	static const UE::Core::FVersePath* FindRenamedClassPath(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ProgramVersePath);

	static const Verse::Vst::Node* GetDeclaredNameVst(const Verse::Vst::Node& DeclarationVst);

	static const Verse::Vst::Node* GetDeclaredTypeSpecVst(const Verse::Vst::Node& DeclarationVst);

	static const Verse::Vst::Node* FindAccessSpecifierVst(const Verse::Vst::Node& Node);

	/** Appends `<SpecifierText>` after whatever NameNode states. */
	static void AppendNameSpecifierVst(Verse::Vst::Node& NameNode, const FString& SpecifierText);

	static void CollectAccessScopesVst(const Verse::Vst::Node& SpecifierVst, TArray<FString>& OutScopes);
};

} // namespace UE::VerseCodeModel
