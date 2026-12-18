// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Delegates/Delegate.h"
#include "Delegates/IDelegateInstance.h"
#include "Misc/DateTime.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Templates/SharedPointer.h"

#include "Api/VerseCodeModelSource.h"
#include "Compiler/VerseCodeModelProgramMaps.h"
#include "uLang/Syntax/VstNode.h"

namespace UE::VerseCodeModel::Private
{
class FRefusalReasons;
}

namespace uLang
{
class CClass;
class CDataDefinition;
class CDefinition;
class CFunction;
class CScope;
class CSemanticProgram;
class ISourceSnippet;
}

class FVerseCodeModel;
class FVerseCodeModelCompiler;
class IVerseCodeModelProgram;
class FVerseCodeModelField;
class FVerseCodeModelFunction;
class FVerseCodeModelValue;
class FVerseCodeModelVerseModule;

namespace UE::VerseCodeModel
{
class FCompiledProgram;
class FSourceText;
}

enum class EVerseCodeModelState : uint8;
enum class EVersePathKind : uint8;

struct FVerseCodeModelAccessCheck;
struct FVerseCodeModelMemoryReport;

/** What an `@attribute` is written before, as the compiler tells apart the scopes an attribute class allows. */
enum class EVerseCodeModelAttributeTarget : uint8
{
	Class,
	/** A class that inherits from `attribute`: one tagged @attribscope_class goes on it too. */
	AttributeClass,
	Struct,
	Interface,
	/** A data member of a class. */
	Data,
	Function
};

class FVerseCodeModelProgramReader final
{
private:
	struct FPrivateToken
	{
		explicit FPrivateToken() = default;
	};

public:
	UE_NONCOPYABLE(FVerseCodeModelProgramReader)

	/**
	 * Reads whichever program Compiler holds and follows it as each compile replaces it; before the compiler's first
	 * program, the native packages' program, compiled on first need once every module has loaded.
	 */
	FVerseCodeModelProgramReader(FPrivateToken, TSharedRef<FVerseCodeModelCompiler> InCompiler);

	~FVerseCodeModelProgramReader();

	/**
	 * Broadcast whenever this reader's view of the Verse program changes, so that anything previously
	 * returned may now be stale - typically once a Verse build has completed.
	 */
	FSimpleMulticastDelegate& OnModelChanged()
	{
		return ModelChangedEvent;
	}

	/** Whether the compiler's own program is current: set, with no compile in flight. What edits and saves need. */
	bool IsAvailable() const;

	/** Whether there is a program to read at all: the compiler's own, or the native packages' program in its stead. */
	bool HasProgram() const;

	EVerseCodeModelState GetState() const;

	bool HasVersePath(const UE::Core::FVersePath& VersePath) const;

	void GatherAllClassVersePaths(TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/** The number of slots GatherClassVersePathsAtSlots counts over. */
	int32 GetClassSlotNum() const;

	/** The classes at Num slots from FirstSlot on, appended: all slots together give what GatherAllClassVersePaths does. */
	void GatherClassVersePathsAtSlots(int32 FirstSlot, int32 Num, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	void GatherAllModuleVersePaths(TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/** The number of slots GatherModuleVersePathsAtSlots counts over: more than there are modules, a slot being empty or holding a class. */
	int32 GetModuleSlotNum() const;

	/** The modules at Num slots from FirstSlot on, appended: all slots together give what GatherAllModuleVersePaths does. */
	void GatherModuleVersePathsAtSlots(int32 FirstSlot, int32 Num, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/** Whether the definition at VersePath, a program path, comes from a digest, which a failed build leaves whole. */
	bool IsFromDigest(const UE::Core::FVersePath& VersePath) const;

	/** Every definition a declared type may name: the classes, enumerations and type aliases of the program. */
	void GatherAllNamedTypeVersePaths(TArray<UE::Core::FVersePath>& OutVersePaths) const;

	void GatherClassVersePaths(const UE::Core::FVersePath& RootVersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/** The classes the program declares with an `@attribute` of the class at AttributeClassVersePath, in any form. */
	void GatherClassVersePathsWithAttribute(const UE::Core::FVersePath& AttributeClassVersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	void GatherSupertypes(const UE::Core::FVersePath& VersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/** The supertypes VersePath names itself, its class and interfaces, without what they inherit. */
	void GatherDirectSupertypes(const UE::Core::FVersePath& VersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	void GatherImplementors(const UE::Core::FVersePath& VersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/** The classes of the project's source files, digests left out, whose file spells Name as an identifier. Text, not resolution: a class sharing a file with such text is listed too. */
	void GatherClassesSpellingName(const FString& Name, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/** The classes declared in the source file at FilePath, a full path as GetClassSourceFilePath gives it. */
	void GatherClassVersePathsInFile(const FString& FilePath, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	FString GetSourceText(const UE::Core::FVersePath& VersePath) const;

	bool IsSourceTextEditable(const UE::Core::FVersePath& VersePath) const;

	FString GetClassSourceFilePath(const UE::Core::FVersePath& VersePath) const;

	/** The span of the definition's syntax node in its snippet; false when the program has no node for VersePath. */
	bool FindDeclarationRange(const UE::Core::FVersePath& VersePath, FVerseCodeModelTextRange& OutRange) const;

	bool CanInstantiateClass(const UE::Core::FVersePath& VersePath) const;

	/**
	 * The type parameters of the parametric class at VersePath, in parameter order, as its own members' declared types
	 * spell them. Empty for a class that takes none or that the program does not hold.
	 */
	TArray<FVerseCodeModelType> ExtractTypeParameters(const UE::Core::FVersePath& VersePath) const;

	/** Whether a class macro may state Effects: none beyond <transacts>, and none the compiler refuses together. */
	FVerseCodeModelAccessCheck CheckClassEffects(const FVerseCodeModelEffectSet& Effects) const;

	/** The effects the program's class at VersePath, a program path, states on its macro; none for a path it declares no class at. */
	FVerseCodeModelEffectSet GetClassEffects(const UE::Core::FVersePath& VersePath) const;

	/**
	 * Whether constructing a class that states Effects may allocate, as the compiler reads them. True where the program
	 * cannot tell, which leaves the answer to the next build.
	 */
	bool DoClassEffectsAllocate(const FVerseCodeModelEffectSet& Effects) const;

	/**
	 * Whether what constructing a class that states Effects may do includes all that constructing one that states
	 * CoveredEffects may do, which the compiler requires of a class and each of its supertypes. True where the program
	 * cannot tell, which leaves the answer to the next build.
	 */
	bool DoClassEffectsCover(const FVerseCodeModelEffectSet& Effects, const FVerseCodeModelEffectSet& CoveredEffects) const;

	/**
	 * Whether the class at VersePath, a program path, is declared where <predicts> may be stated on a class or an
	 * interface: code with Epic-internal access. True for a path the program declares no class at, which leaves the
	 * answer to the next build.
	 */
	bool CanClassOrInterfaceStatePredicts(const UE::Core::FVersePath& VersePath) const;

	/** Whether the program declares a class, an interface or a struct at VersePath, a program path; unset when it declares none there. */
	TOptional<EVerseCodeModelClassKind> GetClassKind(const UE::Core::FVersePath& VersePath) const;

	EVersePathKind GetVersePathKind(const UE::Core::FVersePath& VersePath) const;

	/**
	 * The files that declare the module at VersePath, a program path, with `name := module:`, each once. True when every part
	 * of the module is declared so; false for a folder module, a part of which is its folder, and for no module.
	 */
	bool GatherModuleDeclarationFiles(const UE::Core::FVersePath& VersePath, TArray<FString>& OutFilePaths) const;

	/** Whether a dependency's digest declares the module at VersePath, a program path: one whose source is not this project's. */
	bool IsModuleFromDigest(const UE::Core::FVersePath& VersePath) const;

	/**
	 * What a module declares directly: its submodules and its classes, by path, and whether its source is this
	 * project's to edit. False for a path the program does not declare as a module.
	 */
	bool DescribeModule(const UE::Core::FVersePath& VersePath, TArray<UE::Core::FVersePath>& OutSubmoduleVersePaths, TArray<UE::Core::FVersePath>& OutClassVersePaths, bool& bOutEditable) const;

	/**
	 * Whether the class at VersePath, a program path, is one a subtype under Constraint may name: castable, concrete or
	 * both, as the compiler judges them. True for a path the program declares no class at, which leaves it to the next build.
	 */
	bool IsClassAdmittedBySubtype(const UE::Core::FVersePath& VersePath, EVerseCodeModelSubtypeConstraint Constraint) const;

	/**
	 * The constants of the program declared as Type: data definitions of a module, not var, whose declared type reads as
	 * Type, by program path. Access is not checked: see CanRead.
	 */
	void GatherConstantVersePaths(const FVerseCodeModelType& Type, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	/** The enumerators of the enumeration at EnumerationVersePath; nothing for a path that names no enumeration. */
	void GatherEnumerators(const UE::Core::FVersePath& EnumerationVersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const;

	FVerseCodeModelAccessCheck CanRead(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const;

	FVerseCodeModelAccessCheck CanWrite(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const;

	FVerseCodeModelAccessCheck CanConstruct(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const;

	FVerseCodeModelAccessCheck CanInherit(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const;

	FVerseCodeModelAccessCheck CanOverride(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const;

	/** The class every attribute class inherits from, `attribute`; invalid with no program. */
	UE::Core::FVersePath GetAttributeBaseVersePath() const;

	/**
	 * Whether the compiled attribute class at AttributeClassVersePath may be written as `@attribute` before a
	 * declaration of the Target kind, by the scope classes it carries (@attribscope_class and the rest), as the
	 * compiler's ErrSemantic_InvalidAttributeScope checks them. Access is not checked: see CanRead.
	 */
	FVerseCodeModelAccessCheck CheckAttributeScope(const UE::Core::FVersePath& AttributeClassVersePath, EVerseCodeModelAttributeTarget Target) const;

	TSharedPtr<FVerseCodeModelClass> ExtractClass(FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath) const;

	/**
	 * A class instance for a declaration the program does not have, written to a file of its own. Null, with the reason
	 * logged, when ResolveAddedClassSourceFilePath refuses the path. Validation only; the writer asks again when it saves.
	 */
	TSharedPtr<FVerseCodeModelClass> MakeAddedClass(FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath) const;

	/**
	 * The file a class added at VersePath is written to: class_name.verse in its module's folder. A module with no folder,
	 * declared inline or added and not built yet, has the folder of its name beside the file that declares it, made by the
	 * save. Empty when the package has no folder, or no package takes the path. Nothing is checked: that each step of the
	 * path is a module is the caller's to know.
	 */
	FString GetAddedClassSourceFilePath(const UE::Core::FVersePath& VersePath) const;

	/**
	 * GetAddedClassSourceFilePath, checked. False, with the reason logged, when the module is not in the source project
	 * or the file already exists.
	 */
	bool ResolveAddedClassSourceFilePath(const UE::Core::FVersePath& VersePath, FString& OutSourceFilePath) const;

	/**
	 * The module's own file, where a member added to it is declared: module_name.verse in its folder, whether or not it
	 * exists yet. A module declared inline has the folder of its name beside the file that declares it. False, with the
	 * reason logged, for a path the program declares no module at, and for a module no folder can be placed for.
	 */
	bool ResolveModuleOwnFilePath(const UE::Core::FVersePath& ModuleVersePath, FString& OutFilePath) const;

	bool RefreshClass(FVerseCodeModelClass& Class) const;

	/** See FExtractor::ExtractModuleMembers. */
	bool ExtractModuleMembers(FVerseCodeModelVerseModule& Module) const;

	bool RegenerateClassSourceText(
		const FVerseCodeModelClass& Class,
		FString& OutSourceText,
		TConstArrayView<const FVerseCodeModelClass*> Companions = TConstArrayView<const FVerseCodeModelClass*>(),
		TConstArrayView<const FVerseCodeModelVerseModule*> ModuleCompanions = TConstArrayView<const FVerseCodeModelVerseModule*>()) const;

	/** See FWriter::RegenerateFileSourceText. */
	bool RegenerateFileSourceText(
		const FString& FilePath,
		TConstArrayView<const FVerseCodeModelClass*> Classes,
		TConstArrayView<const FVerseCodeModelVerseModule*> Modules,
		FString& OutSourceText) const;

	/** See FWriter::RegenerateAddedModuleSourceText. */
	bool RegenerateAddedModuleSourceText(const FVerseCodeModelVerseModule& Module, FString& OutSourceText) const;

	/** See FWriter::SaveFile. */
	bool SaveFile(const FString& FilePath, TConstArrayView<const FVerseCodeModelClass*> Classes, TConstArrayView<const FVerseCodeModelVerseModule*> Modules) const;

	FString ExportClassText(const FVerseCodeModelClass& Class) const;

	TWeakPtr<FVerseCodeModelFunction> ImportFunctionVerseText(const FString& Text, FVerseCodeModelScope& Scope, UE::VerseCodeModel::Private::FRefusalReasons& OutReasons) const;

	bool CanImportFunctionVerseText(const FString& Text, const FVerseCodeModelScope& Scope, UE::VerseCodeModel::Private::FRefusalReasons& OutReasons) const;

	TWeakPtr<FVerseCodeModelField> ImportFieldVerseText(const FString& Text, FVerseCodeModelScope& Scope, UE::VerseCodeModel::Private::FRefusalReasons& OutReasons) const;

	bool CanImportFieldVerseText(const FString& Text, const FVerseCodeModelScope& Scope, UE::VerseCodeModel::Private::FRefusalReasons& OutReasons) const;

	bool ImportMembersVerseText(const FString& Text, FVerseCodeModelClass& Class, UE::VerseCodeModel::Private::FRefusalReasons& OutReasons) const;

	bool CanImportMembersVerseText(const FString& Text, const FVerseCodeModelClass& Class, UE::VerseCodeModel::Private::FRefusalReasons& OutReasons) const;

	/** See FVerseCodeModelText::ParseType. */
	TOptional<FVerseCodeModelType> ParseType(const FString& Text, const FVerseCodeModelScope& Scope, UE::VerseCodeModel::Private::FRefusalReasons& OutReasons) const;

	/** See FVerseCodeModelText::ParseValue. */
	TSharedPtr<FVerseCodeModelValue> ParseValue(const FString& Text, const FVerseCodeModelType& Type, const FVerseCodeModelScope& Scope, UE::VerseCodeModel::Private::FRefusalReasons& OutReasons) const;

	/** See FVerseCodeModelText::SpellReference. */
	TOptional<FString> SpellReference(const UE::Core::FVersePath& TargetVersePath, const FVerseCodeModelScope& Context) const;

	FString GetClassNameFromText(const FString& Text) const;

	bool ImportClassText(const FString& Text, FVerseCodeModelClass& Class, UE::VerseCodeModel::Private::FRefusalReasons& OutReasons) const;

	bool SaveClass(
		const FVerseCodeModelClass& Class,
		TConstArrayView<const FVerseCodeModelClass*> Companions = TConstArrayView<const FVerseCodeModelClass*>(),
		TConstArrayView<const FVerseCodeModelVerseModule*> ModuleCompanions = TConstArrayView<const FVerseCodeModelVerseModule*>()) const;

	FString PrintAst(const UE::Core::FVersePath& VersePath) const;

	FString PrintVst(const UE::Core::FVersePath& VersePath) const;

	/** Adds a row per cache and sets ReaderSize and the last cache build. Leaves the subsystem's rows and the total to the caller. */
	void AppendMemoryReport(FVerseCodeModelMemoryReport& OutReport) const;

	const uLang::CClass* ResolveClass(const UE::Core::FVersePath& VersePath) const;

	/** The data member at VersePath, a program path: of a class, or of a module. */
	const uLang::CDataDefinition* ResolveField(const UE::Core::FVersePath& VersePath) const;

	const uLang::CFunction* ResolveFunction(const UE::Core::FVersePath& VersePath, const FString& Signature) const;

	const uLang::CDefinition* ResolveDefinition(const UE::Core::FVersePath& VersePath) const;

	uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> GetSnippetVstRoot(const UE::Core::FVersePath& VersePath) const;

	const uLang::CSemanticProgram* GetSemanticProgram() const;

	/** The text kept for Root by KeepVerifiedSourceText since the program was last replaced; null when none was. */
	TSharedPtr<const UE::VerseCodeModel::FSourceText> FindVerifiedSourceText(const Verse::Vst::Snippet& Root) const;

	/** Why Root's text was found not to be the one it was parsed from, by KeepSourceTextMismatch since the program was last replaced; null when it was not. */
	const FString* FindSourceTextMismatch(const Verse::Vst::Snippet& Root) const;

	/**
	 * Keeps that Root's text was checked and found not to be the one it was parsed from, until the program is
	 * replaced: once the file is saved it can no longer tell, and may then pass a check it would have failed.
	 */
	void KeepSourceTextMismatch(const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Root, FString Mismatch) const;

	/**
	 * Keeps the text Root was parsed from, once the writer has checked that it is, until the program is replaced: the
	 * file itself stops being that text at the first save.
	 */
	void KeepVerifiedSourceText(const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Root, TSharedRef<const UE::VerseCodeModel::FSourceText> SourceText) const;

	/**
	 * The definitions of Root whose lines in the kept text the writer has parsed again and found to be them, for the
	 * writer to add to: they are not parsed again until the program is replaced. Null when no text is kept for Root.
	 */
	TSet<const Verse::Vst::Node*>* FindReparsedDefinitions(const Verse::Vst::Snippet& Root) const;

	/** The last text the writer made of a kept text with edits that add, remove or replace something, and whether it parsed to the syntax the file printed whole has. */
	struct FResultParse
	{
		FString Text;

		/** Unset until a text is parsed. */
		TOptional<bool> bIsSyntaxOfWholePrint;
	};

	/**
	 * What the writer last parsed of the texts it made from the one kept for Root, for the writer to set: the edits
	 * pending are made again at every regeneration until the program is replaced, and make the same text. Null when
	 * no text is kept for Root.
	 *
	 * @param bWithFunctionDifferences	Which of the two texts the writer makes: the one with its functions written by what they differ by, or the one with them written whole
	 */
	FResultParse* FindResultParse(const Verse::Vst::Snippet& Root, bool bWithFunctionDifferences) const;

	/** Not part of what this reads: the compiler is shared, and saving through it changes the next program, not this one. */
	FVerseCodeModelCompiler& GetCompiler() const
	{
		return *Compiler;
	}

private:
	friend class FVerseCodeModel;

	/**
	 * Compiles the native packages' program, which stands in before the compiler's first program, when the compiler has
	 * none and every module has loaded. True when it did, and the caches are to be rebuilt from it; false otherwise.
	 */
	bool CompileNativePackagesProgram() const;

	/** What every read goes through first: the native packages' program compiled and the caches rebuilt from it when it is due. */
	void EnsureProgramRead() const;

	void HandleCompileStarted();

	void HandleBuildComplete(bool bSucceeded, bool bCompiledAnything);

	/** Resolves both paths of an access query. When it returns false, OutReason says why the query cannot be answered. */
	bool ResolveAccessQuery(
		const UE::Core::FVersePath& ContextVersePath,
		const UE::Core::FVersePath& TargetVersePath,
		const uLang::CScope*& OutContext,
		const uLang::CDefinition*& OutTarget,
		FVerseCodeModelAccessCheck& OutCheck) const;

	const Verse::Vst::Node* ResolveVstNode(const UE::Core::FVersePath& VersePath) const;

	const uLang::ISourceSnippet* ResolveSnippet(const UE::Core::FVersePath& VersePath, bool& bOutFromDigest) const;

	/** The program read: the compiler's own when IsAvailable, else the native packages'; null when there is neither. */
	TSharedPtr<IVerseCodeModelProgram> GetProgramRead() const;

	/** GetProgramRead as the compiled program it is; null when there is none. */
	TSharedPtr<const UE::VerseCodeModel::FCompiledProgram> GetCompiledProgram() const;

	void BuildCaches() const;

	/** BuildCaches without telling the listeners: for a build starting, which is no program change of theirs. */
	void RebuildCaches() const;

	void FlushCaches() const;

	FSimpleMulticastDelegate ModelChangedEvent;

	TSharedRef<FVerseCodeModelCompiler> Compiler;

	FDelegateHandle CompileStartedHandle;

	FDelegateHandle CompileFinishedHandle;

	/** Whether VersePath, a class under it or a submodule under it has a source snippet; bOutEditable is set from the first one found. */
	bool FindModuleSourceEditable(const UE::Core::FVersePath& VersePath, bool& bOutEditable) const;

	using FModuleChildren = UE::VerseCodeModel::FProgramModuleChildren;

	/**
	 * What a read derives from the program read, filled by one sweep of it and emptied when that program goes: the
	 * sweep is the reader's own, or the one the thread that built the program made. Mutable as a whole: a read may
	 * fill the caches, and nothing else about the reader.
	 */
	struct FCaches : UE::VerseCodeModel::FProgramMaps
	{
		struct FVerifiedSourceText
		{
			/** Held so that the tree the text is keyed by cannot be freed and its address taken by another. */
			Verse::Vst::TNodeRef<Verse::Vst::Snippet> Root;

			/** Null when the text was found not to be the one Root was parsed from. */
			TSharedPtr<const UE::VerseCodeModel::FSourceText> SourceText;

			FString Mismatch;

			TSet<const Verse::Vst::Node*> ReparsedDefinitions;

			FResultParse ResultParses[2];
		};

		TMap<const Verse::Vst::Snippet*, FVerifiedSourceText> VerifiedSourceTexts;

		/** How long the sweep that filled the maps took, on whichever thread ran it. */
		double LastBuildSeconds = 0.0;

		/** Whether the program's build made the maps on its own thread, the reader only taking them. */
		bool bLastBuildOffGameThread = false;

		/** UTC. Zero ticks until the first build. */
		FDateTime LastBuildTime;

		/** Set while a rebuild runs, so that the read it makes to find the program does not start another. */
		bool bRebuilding = false;
	};

	mutable FCaches Caches;

	/**
	 * The program of the native packages alone, read until the compiler has a program of its own and released once a
	 * build has compiled something; compiled on first need, so mutable as the caches are. A failed compile is kept too,
	 * so that it is reported once rather than retried.
	 */
	mutable TSharedPtr<IVerseCodeModelProgram> NativePackagesProgram;

	bool bBuildInFlight = false;

	bool bLastBuildFailed = false;
};
