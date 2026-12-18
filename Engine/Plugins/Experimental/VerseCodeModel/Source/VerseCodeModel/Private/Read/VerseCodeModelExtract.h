// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Templates/SharedPointer.h"

class FVerseCodeModelProgramReader;
class FVerseCodeModel;
class FVerseCodeModelValue;
class FVerseCodeModelVerseModule;
struct FVerseCodeModelClassHeader;

namespace uLang
{
class CClass;
class CDataDefinition;
class CFunction;
class CSemanticProgram;
}

namespace UE::VerseCodeModel
{

struct FExtractor
{
	static TSharedPtr<FVerseCodeModelClass> ExtractClass(const FVerseCodeModelProgramReader& Reader, FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath);

	static bool RefreshClass(const FVerseCodeModelProgramReader& Reader, FVerseCodeModelClass& Class);

	/**
	 * What the program's class at VersePath, a program path, declares about itself, its members left out: nothing is
	 * made in the model. False for a path the program declares no class at.
	 */
	static bool ExtractClassHeader(const FVerseCodeModelProgramReader& Reader, const UE::Core::FVersePath& VersePath, FVerseCodeModelClassHeader& OutHeader);

	/**
	 * Reads the data members and functions Module declares itself, from every file of it, into its member lists, keeping
	 * the member objects a previous read handed out. Nothing else of the module is read: no class is extracted. False when
	 * the program declares no module at its path.
	 */
	static bool ExtractModuleMembers(const FVerseCodeModelProgramReader& Reader, FVerseCodeModelVerseModule& Module);

	static FString ExtractClassSourceFilePath(const FVerseCodeModelProgramReader& Reader, const UE::Core::FVersePath& VersePath);

	/**
	 * The file the program declares Member in, one of a module's own data members or functions. Empty for a member no
	 * build has seen.
	 */
	static FString ExtractModuleMemberSourceFilePath(const FVerseCodeModelProgramReader& Reader, const FVerseCodeModelMember& Member);

	/** The files that declare a member of Module the program has and the model no longer holds: what a save takes it out of. */
	static void GatherModuleRemovedMemberSourceFilePaths(const FVerseCodeModelProgramReader& Reader, const FVerseCodeModelVerseModule& Module, TArray<FString>& OutFilePaths);

	static TSharedRef<FVerseCodeModelValue> MakeMemberDefaultValue(const uLang::CSemanticProgram& Program, const uLang::CDataDefinition& Member);

	static bool HasDeclaredDefault(const uLang::CDataDefinition& Member);

	/** The type Data is declared as, as a field of that type reads it: a var's pointer looked through. */
	static FVerseCodeModelType ExtractDeclaredType(const uLang::CDataDefinition& Data);

	static bool CanInstantiateClass(const FVerseCodeModelProgramReader& Reader, const UE::Core::FVersePath& ClassVersePath);

	/**
	 * The type parameters of the parametric class at ClassVersePath, a program path, in parameter order and as the
	 * class's own members' declared types spell them. Empty for a class that takes none or that the program does not hold.
	 */
	static TArray<FVerseCodeModelType> ExtractTypeParameters(const FVerseCodeModelProgramReader& Reader, const UE::Core::FVersePath& ClassVersePath);

private:
	/** Rebuilds Owner's own field list from Class, keeping the field objects a previous build handed out. */
	static void ExtractFields(const uLang::CSemanticProgram& Program, const uLang::CClass& Class, FVerseCodeModelClass& Owner);

	/** Rebuilds Owner's block clause list from Class, keeping by position the block clause objects a previous build handed out. */
	static void ExtractBlockClauses(const uLang::CSemanticProgram& Program, const uLang::CClass& Class, FVerseCodeModelClass& Owner);

	/** Rebuilds Owner's own function list from Class, keeping the function objects a previous build handed out. */
	static void ExtractFunctions(const FVerseCodeModelProgramReader& Reader, const uLang::CSemanticProgram& Program, const uLang::CClass& Class, FVerseCodeModelClass& Owner);

	/** The node for one of Owner's own data definitions, read from Field: the one Previous holds for it, taken out of Previous, or a new one. */
	static TSharedRef<FVerseCodeModelField> ReadOwnField(const uLang::CSemanticProgram& Program, const uLang::CDataDefinition& Field, FVerseCodeModelScope& Owner, TMap<UE::Core::FVersePath, TSharedRef<FVerseCodeModelField>>& Previous);

	/** ReadOwnField for one of Owner's own functions. */
	static TSharedRef<FVerseCodeModelFunction> ReadOwnFunction(const FVerseCodeModelProgramReader& Reader, const uLang::CSemanticProgram& Program, const uLang::CFunction& Function, FVerseCodeModelScope& Owner, TArray<TSharedRef<FVerseCodeModelFunction>>& Previous);
};

} // namespace UE::VerseCodeModel
