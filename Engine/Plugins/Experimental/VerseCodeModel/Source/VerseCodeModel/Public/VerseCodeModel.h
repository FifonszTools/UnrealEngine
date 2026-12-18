// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Api/VerseCodeModelDebug.h"
#include "Api/VerseCodeModelEvent.h"
#include "Api/VerseCodeModelHeld.h"
#include "Api/VerseCodeModelListing.h"
#include "Api/VerseCodeModelProgram.h"
#include "Api/VerseCodeModelQuery.h"
#include "Api/VerseCodeModelSource.h"
#include "Api/VerseCodeModelText.h"
#include "Api/VerseCodeModelValidation.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Delegates/Delegate.h"
#include "Misc/CoreMiscDefines.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"

#define UE_API VERSECODEMODEL_API

class FVerseCodeModelAdoptedFiles;
class FVerseCodeModelClass;
class FVerseCodeModelCompiler;
class FVerseCodeModelField;
class FVerseCodeModelFunction;
class FVerseCodeModelMember;
class FVerseCodeModelProgramReader;
class FVerseCodeModelRenames;
class FVerseCodeModelVerseModule;
class FVerseCodeModelValue;

namespace UE::VerseCodeModel
{
struct FModelBuilder;
struct FWriter;
}

namespace UE::VerseCodeModel::Tests
{
class FVerseCodeModelTestScope;
}

/** How far the code model can be trusted, which follows the Verse builds. */
enum class EVerseCodeModelState : uint8
{
	/** The last build succeeded: the model answers from it and can be edited and saved. */
	Available,

	/** A build is running: the previous program is gone, so nothing that needs one is answered until it completes. */
	Building,

	/**
	 * The last build that compiled anything failed; a build that compiles nothing leaves the program, and so this
	 * state, as it was. Answers come from what the failed build left behind, which may be wrong where it failed. Classes
	 * already open stay as they were, unsaved edits included; no class is extracted, added or saved.
	 */
	LastBuildFailed
};

UE_API const TCHAR* LexToString(EVerseCodeModelState State);

/**
 * The Verse code model: classes read from the compiled program, edited in memory and written back to source, and the
 * queries answered from that program. Owns the class instances it hands out and the caches keyed by Verse path.
 *
 * Holds no engine object: the editor's instance belongs to UVerseCodeModelSubsystem.
 */
class FVerseCodeModel
{
public:
	/**
	 * A model over the programs Compiler makes: FVerseCodeModelCompiler::MakeEditor() for the editor's Verse,
	 * FVerseCodeModelCompiler::MakeLocal() for a program of its own.
	 */
	UE_API explicit FVerseCodeModel(TSharedRef<FVerseCodeModelCompiler> InCompiler);

	UE_API ~FVerseCodeModel();

	UE_NONCOPYABLE(FVerseCodeModel);

	/** Queries on Verse paths. */
	UE_API const FVerseCodeModelQuery& Query() const;

	/** What the last build compiled, without the model's edits. */
	UE_API const FVerseCodeModelProgram& Program() const;

	/** The classes the model holds, nothing extracted. */
	UE_API const FVerseCodeModelHeld& Held() const;

	/** Whether edits are allowed. */
	UE_API const FVerseCodeModelValidation& Validation() const;

	/** Verse text for classes and members. */
	UE_API const FVerseCodeModelText& Text() const;

	UE_API FVerseCodeModelText& Text();

	/** The classes' source files. */
	UE_API const FVerseCodeModelSource& Source() const;

	UE_API FVerseCodeModelSource& Source();

	/** What the model broadcasts. */
	UE_API FVerseCodeModelEvent& Event();

	/** Diagnostics for tools and the console. */
	UE_API const FVerseCodeModelDebug& Debug() const;

	/**
	 * Lists of definitions for a UI to show, read over frames. Reached from a const model: a listing edits nothing of
	 * what the model holds.
	 */
	UE_API FVerseCodeModelListings& Listings() const;

	/**
	 * How many programs the model has taken in, failed builds included. What is recorded against the model, as an undo
	 * record is, no longer applies once this moves.
	 */
	UE_API uint32 GetProgramGeneration() const;

	UE_API bool IsProgramAvailable() const;

	UE_API EVerseCodeModelState GetState() const;	

	/**
	 * The module node at VersePath, made from the compiled program on first use and kept as a class is, until a build
	 * evicts it or no longer declares the module. Null for a path the program does not declare as a module. Its own data
	 * members and functions are read with it, and read again by each build; no class or submodule under it is extracted
	 * until asked for.
	 */
	UE_API TWeakPtr<FVerseCodeModelVerseModule> FindModule(const UE::Core::FVersePath& VersePath) const;

	/**
	 * The class, interface or struct at VersePath: the instance the model holds, or one extracted from the compiled
	 * program on first use and kept until a build evicts it. A class AddClass made is found before any build; one
	 * RemoveClass took out is not, unless RestoreRemovedClass brings it back. Null for a path that names no class, and
	 * for a class not held yet while the model is not Available. Held().FindClass answers without extracting.
	 */
	UE_API TWeakPtr<FVerseCodeModelClass> FindClass(const UE::Core::FVersePath& VersePath) const;

	/**
	 * The field declared at VersePath: a member of the class or the module the parent path names, matched by its own
	 * path, so a field that class only inherits is not found there. Finding a module's member extracts none of its
	 * classes. A field renamed since the last build is found at the path it was built under.
	 */
	UE_API TWeakPtr<FVerseCodeModelField> FindField(const UE::Core::FVersePath& VersePath) const;

	/**
	 * The function declared at VersePath, by a class or a module as FindField finds a field. Overloads share one path, so Signature, as FVerseCodeModelFunction::GetSignature
	 * spells it, picks one; without it, null when more than one function has the path.
	 */
	UE_API TWeakPtr<FVerseCodeModelFunction> FindFunction(const UE::Core::FVersePath& VersePath, const FString& Signature = FString()) const;

	/**
	 * Whatever VersePath declares, through the Find call for its kind: a module, a class, a field or a function. Null for
	 * an overloaded function, which needs FindFunction and a signature, and for a definition the model does not hold.
	 */
	UE_API TWeakPtr<FVerseCodeModelNode> FindDefinition(const UE::Core::FVersePath& VersePath) const;

	/**
	 * Declares a new empty <public> class at VersePath, in memory until Save, which writes it to a file of its own:
	 * class_name.verse in the module's folder. The name of the module itself is refused: the module's own members are
	 * written to the file of that name.
	 *
	 * @return The class added; refused, with the reason, when it cannot be.
	 */
	UE_API TVerseCodeModelNodeResult<FVerseCodeModelClass> AddClass(const UE::Core::FVersePath& VersePath);

	/**
	 * AddClass, for an `interface`. The kind is fixed from the start and never changes: the node's edits apply an
	 * interface's rules, as they do to one read from the program.
	 */
	UE_API TVerseCodeModelNodeResult<FVerseCodeModelClass> AddInterface(const UE::Core::FVersePath& VersePath);

	/** AddClass, for a `struct`, its kind fixed from the start as AddInterface fixes an interface's. */
	UE_API TVerseCodeModelNodeResult<FVerseCodeModelClass> AddStruct(const UE::Core::FVersePath& VersePath);

	/**
	 * Declares at VersePath, in memory only, a class a generator declares rather than the user: one the Verse asset
	 * manifest will declare on the next build, say, so that readers and editors have it before, and while, that build
	 * runs. Empty and <public> at first; built up with the class's own API, which reads its supertypes from the native
	 * packages' program when the editor has none and skips its checks against the program for it: the
	 * generator owns what it declares and the build judges it. Held through
	 * builds, never saved, forgotten by RemoveClass. Generating again replaces the class. Refused over a class the user
	 * added or edited, or one a source file declares; an unedited class read from the program is replaced, being the
	 * manifest's own declaration from the last build, and so is a class whose source file is gone, with whatever was
	 * edited against that file. Listeners hear OnModelEdited, as for any change to what FindClass
	 * answers; nothing is recorded for undo, a generation not being the user's edit.
	 *
	 * A generator that declares for a build to print declares on Event().OnBuildStarting(), not on a Solaris build hook:
	 * not every build passes through the editor's BuildScripts, and only that event comes while the model still reads a
	 * program to declare against.
	 *
	 * @return The class generated; refused, with the reason, when it cannot be.
	 */
	UE_API TVerseCodeModelNodeResult<FVerseCodeModelClass> AddGeneratedClass(const UE::Core::FVersePath& VersePath);

	/**
	 * Takes the class out: a class AddClass made is forgotten at once, one the source declares is left out of its
	 * file by every Save until a build no longer has it, which drops its instance; a build that still has it
	 * puts the class back, as it puts back an unsaved supertype. Until then the class is gone to FindClass and Query alike,
	 * and AddClass refuses its path; RestoreRemovedClass brings it back.
	 */
	UE_API FVerseCodeModelResult RemoveClass(const UE::Core::FVersePath& VersePath);

	/**
	 * Undoes RemoveClass for a class still held until its save: the class is back as it was, kept or still to be
	 * inserted. Refused, with the reason, when VersePath names no class being removed, such as one AddClass made
	 * alone, which RemoveClass forgets at once.
	 */
	UE_API TVerseCodeModelNodeResult<FVerseCodeModelClass> RestoreRemovedClass(const UE::Core::FVersePath& VersePath);

	/**
	 * Whether AddModule would declare a module at VersePath: refused, with the reason, for a name that is not an identifier,
	 * a path the model already declares something at, a parent that is no module as the model has it, one a dependency's
	 * digest declares or outside the project's source, the name of the parent itself, a file of the new module's name
	 * already there, and while the model is not Available.
	 */
	UE_API FVerseCodeModelResult CanAddModule(const UE::Core::FVersePath& VersePath) const;

	/**
	 * Declares a new empty <public> module at VersePath, `name<public> := module:`, in memory until Save: in a file of
	 * its own, module_name.verse, in the folder of the module that declares it under the project's source, as AddClass
	 * places a class's file. Its node takes AddField, imported functions and AddClass under its path before any build: a
	 * class added there goes to a file of its own in the new module's folder, and saving that class saves the module first.
	 *
	 * @return The module added; refused, with the reason, unless CanAddModule
	 */
	UE_API TVerseCodeModelNodeResult<FVerseCodeModelVerseModule> AddModule(const UE::Core::FVersePath& VersePath);

	/**
	 * Whether RemoveModule would take out the module at VersePath: refused, with the reason, for one that declares
	 * anything as the model has it (a class, a data member, a function, a submodule), and where RemoveModuleCascading is.
	 */
	UE_API FVerseCodeModelResult CanRemoveModule(const UE::Core::FVersePath& VersePath) const;

	/**
	 * Takes out an empty module, as RemoveClass takes out a class: one AddModule made is forgotten at once; one the source
	 * declares inline is left out of its file by the next Save, and a file left with nothing in it is deleted. Until
	 * then it is gone to FindModule and the queries, and RestoreRemovedModule brings it back. The `using` lines that name
	 * it elsewhere are left as they are: the next build reports them. Refused unless CanRemoveModule.
	 */
	UE_API FVerseCodeModelResult RemoveModule(const UE::Core::FVersePath& VersePath);

	/**
	 * RemoveModule with everything the module declares as the model has it: each class goes through RemoveClass, each
	 * submodule through RemoveModuleCascading, each member is taken out, then the module. Save writes it all. Refused,
	 * with the reason and nothing changed, for a module a digest declares or outside the project, a folder module, whose
	 * folder the model does not delete, a package's root, and while the model is not Available.
	 */
	UE_API FVerseCodeModelResult RemoveModuleCascading(const UE::Core::FVersePath& VersePath);

	/** Undoes RemoveModule for a module the source declares, until its save. Refused, with the reason, for one not being removed. */
	UE_API TVerseCodeModelNodeResult<FVerseCodeModelVerseModule> RestoreRemovedModule(const UE::Core::FVersePath& VersePath);
	/**
	 * Renames the class at VersePath to NewName, in memory until its save: the class and its members move to the new
	 * path, and every class the model holds or whose source spells the name is loaded and respelled where it names this
	 * one, in its supertypes, declared types, archetypes and function bodies, with the referents kept. Those classes are
	 * saved with this one, as the overrides a member rename reaches are. The compiled path stays the class's source path
	 * until a build has seen the save; a build that has not puts the class back under it, edits kept.
	 *
	 * Refused, with the reason logged, for a name that is not an identifier, that the module declares or that is the
	 * module's own, for a generated class, and while the model is not Available. A class no build has seen is in the file
	 * of its name: it is refused once a save has written that file, until a build has seen it, and for a name whose file
	 * exists. A name another class was renamed away from is free, so two
	 * classes may swap names before a build; the class now at a path is the one that path names, FindClass apart, which
	 * also answers a renamed class's compiled path. References from outside classes, module-level definitions say, are
	 * not respelled.
	 *
	 * @return The class's new path; invalid when refused
	 */
	UE_API UE::Core::FVersePath RenameClass(const UE::Core::FVersePath& VersePath, FName NewName);

	/**
	 * An archetype of the class at VersePath with its declared defaults, to initialize a declaration with. Declared as
	 * DeclaredTypeVersePath when that names a supertype of it, `x:base = derived{}`; as the class itself otherwise.
	 * For `message` it is an empty text, the string value FVerseCodeModelType::Message describes: a message is declared
	 * with its text, `Name<localizes>:message = "text"`, never as an archetype of the message class.
	 *
	 * @return Null for a class that cannot be instantiated, or one DeclaredTypeVersePath is not a supertype of
	 */
	UE_API TSharedPtr<FVerseCodeModelValue> MakeValueForClass(const UE::Core::FVersePath& VersePath, const UE::Core::FVersePath& DeclaredTypeVersePath = UE::Core::FVersePath()) const;

	/**
	 * The value an instance holds for a declaration of Type that gives it none: the kind's zero, an empty array, an
	 * unset option, a class's own defaults. Nothing is constructed, so a class that cannot be instantiated still has one; its archetype
	 * reports CanInstantiate false. Unsupported for a type the model has no value for.
	 *
	 * A parametric class given its type arguments, `rig_variable(logic)`, has an archetype that holds them, each own
	 * member declared with a type parameter being the value of what the arguments make of it: a logic for `Value:t`.
	 * Members a parametric superclass declares, and every member while no program is held, stay as the class declares them.
	 *
	 * @return Null for an invalid type
	 */
	UE_API TSharedPtr<FVerseCodeModelValue> MakeUnauthoredValue(const FVerseCodeModelType& Type) const;

	/**
	 * Writes the edits of the class or the module the model holds at VersePath.
	 *
	 * A class: its file. A module: every file that declares a modified member of it, since a module is spread over files
	 * and each member goes back to its own; a module with nothing modified writes nothing and answers true.
	 *
	 * Each file is regenerated whole from the last compiled tree, so every other modified class and module member it
	 * declares goes out with it (leaving one out would put its declaration back), and so do the classes a rename made
	 * from VersePath respelled. A class that names a module member no build has seen, as an attribute argument names a
	 * message, takes the file that declares the member with it: alone, the class would name what no file declares.
	 * Query().GatherSavedWith lists them. Listeners hear OnClassSaved for each class written and OnModuleSaved for each
	 * module.
	 *
	 * Refused, false with the reason logged, for a path where the model holds neither, a member's path included, while
	 * the model is not Available, and for a file that may not be written, a digest's say.
	 */
	UE_API bool Save(const UE::Core::FVersePath& VersePath) const;

	/**
	 * Drops every edit the model holds and puts each open class back as the last build compiled it, as a build of
	 * unchanged sources would: added classes are forgotten, removals and renames put back, members re-read, saved files
	 * left as they are. The undo records no longer apply. Listeners hear OnModelChanged, as after a build. Refused while
	 * the model is not Available.
	 */
	UE_API FVerseCodeModelResult DiscardEdits();

private:
	friend class FVerseCodeModelScope;

	friend class FVerseCodeModelClass;

	friend class FVerseCodeModelVerseModule;

	friend class FVerseCodeModelQuery;

	friend class FVerseCodeModelProgram;

	friend class FVerseCodeModelHeld;

	friend class FVerseCodeModelValidation;

	friend class FVerseCodeModelText;

	friend class FVerseCodeModelSource;

	friend class FVerseCodeModelEvent;

	friend class FVerseCodeModelDebug;

	friend class FVerseCodeModelRenames;

	friend struct UE::VerseCodeModel::FModelBuilder;

	friend struct UE::VerseCodeModel::FWriter;

	friend class UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

	/** Under that key first, else a renamed class whose source path it is. Null whatever the program declares there. */
	const TSharedRef<FVerseCodeModelClass>* FindClassInstance(const UE::Core::FVersePath& VersePath) const;

	/** With everything the model keys by the class's path. */
	void RekeyClassInstance(const UE::Core::FVersePath& OldVersePath, const UE::Core::FVersePath& NewVersePath);

	/** Whether an instance is held at VersePath that counts as a class: one RemoveClass took out does not. */
	bool HasClassInstance(const UE::Core::FVersePath& VersePath) const;

	/** Whether the class at VersePath is held but taken out by RemoveClass: absent to FindClass and every query until its save. */
	bool IsClassRemoved(const UE::Core::FVersePath& VersePath) const;

	/**
	 * The scope whose member MemberVersePath would be: the class or the module its parent path names. Null, without
	 * asking FindClass or FindModule, when the parent names neither.
	 */
	TWeakPtr<FVerseCodeModelScope> FindMemberScope(const UE::Core::FVersePath& MemberVersePath) const;

	/** The class or the module at ScopeVersePath, through FindClass or FindModule by its kind; null for anything else. */
	TWeakPtr<FVerseCodeModelScope> FindScope(const UE::Core::FVersePath& ScopeVersePath) const;

	/** The checks AddClass makes before asking the reader for an instance. */
	FVerseCodeModelResult CanAddClassAt(const UE::Core::FVersePath& VersePath) const;

	TVerseCodeModelNodeResult<FVerseCodeModelClass> AddClassOfKind(const UE::Core::FVersePath& VersePath, EVerseCodeModelClassKind Kind);

	/** The modules holding a modified member that the file at FilePath declares: a save of the file writes those members. */
	void GatherFileModuleCompanions(const FString& FilePath, TArray<const FVerseCodeModelVerseModule*>& OutModules) const;

	/** The checks RemoveModule and RemoveModuleCascading share: the module is held, the project's own and inline. */
	FVerseCodeModelResult CanRemoveModuleAt(const UE::Core::FVersePath& VersePath) const;

	/** The file AddModule declares a module at VersePath in; false, with the reason logged, when there is none. */
	bool ResolveAddedModuleFilePath(const UE::Core::FVersePath& VersePath, FString& OutFilePath) const;

	/** Whether VersePath's last name is that of the module it is in, whose own members are written to the file of that name. */
	static bool IsNamedAsItsModule(const UE::Core::FVersePath& VersePath);

	/** ResolveAddedModuleFilePath's file with nothing checked: empty when neither the package nor the parent module has a folder. */
	FString GetAddedModuleFilePath(const UE::Core::FVersePath& VersePath) const;

	/**
	 * The module's own file, where an added member goes. Worked out each time, nothing of it is kept on the module: the
	 * file that declares an inline module, or module_name.verse in a folder module's folder, made by the first save that
	 * writes to it; for a module AddModule made, the file it is declared in. Empty for a digest's module and one with no
	 * folder of its own.
	 */
	FString GetModuleNewMemberFilePath(const FVerseCodeModelVerseModule& Module) const;

	/**
	 * The file that declares Member, one of Module's own: a module is spread over files, and each member is written back
	 * to its own. Empty for a member the module does not hold.
	 */
	FString GetModuleMemberSourceFilePath(const FVerseCodeModelVerseModule& Module, const FVerseCodeModelMember& Member) const;

	/** The files that still declare a member taken out of Module since the last build: a save writes them without it. */
	TArray<FString> GatherModuleRemovedMemberFilePaths(const FVerseCodeModelVerseModule& Module) const;

	/** The files declaring a modified member of Module, each once. */
	void GatherModuleModifiedFiles(const FVerseCodeModelVerseModule& Module, TArray<FString>& OutFilePaths) const;

	/** The other modified instances declared in Class's source file, which a save of Class writes with it. */
	void GatherSharedFileCompanions(const FVerseCodeModelClass& Class, TArray<const FVerseCodeModelClass*>& OutCompanions) const;

	/**
	 * The files declaring a module member no build has seen that an expression of Class names, each once: a save of
	 * Class writes them, or the class would name what no file declares.
	 */
	void GatherNamedAddedMemberFiles(const FVerseCodeModelClass& Class, TArray<FString>& OutFilePaths) const;

	/**
	 * Writes one file that declares module members, with every modified class and module member it declares. Broadcasts
	 * nothing and records no rename as saved: the caller does both for what the write covered.
	 * @param ForVersePath	The class or module whose save asked for the file, for the log.
	 */
	bool SaveModuleMemberFile(const FString& FilePath, const UE::Core::FVersePath& ForVersePath, TArray<UE::Core::FVersePath>& OutWrittenClasses, TArray<UE::Core::FVersePath>& OutWrittenModules) const;

	/** Save for a class the model holds: its file, then the classes its renames reached. */
	bool SaveClass(const UE::Core::FVersePath& VersePath) const;

	/** Save for a module the model holds: every file a modified member of it is in, then the classes its renames reached. */
	bool SaveModule(const UE::Core::FVersePath& VersePath) const;

	/**
	 * Writes one class's file with its companions, broadcasting each and forgetting the instances it removed.
	 * @param OutWrittenVersePaths	Appended with every class the write covered.
	 */
	bool SaveClassWithCompanions(const UE::Core::FVersePath& VersePath, TArray<UE::Core::FVersePath>& OutWrittenVersePaths) const;

	void HandleReaderModelChanged();

	/**
	 * Reads the classes of the file at FilePath from Other's program into this model, as
	 * FVerseCodeModelSource::AdoptFileFrom documents, and records the file as adopted. Both models are Available.
	 */
	void AdoptFile(const FVerseCodeModel& Other, const FString& FilePath);

	/** Forgets that the file is adopted and reads its classes again from this model's program. */
	void ReleaseAdoptedFile(const FString& FilePath);

	/** Whether the class's file is adopted, the class being one a file's text declares: not generated, not added to a file of its own. */
	bool IsClassOfAdoptedFile(const FVerseCodeModelClass& Class) const;

	/**
	 * The file that declares the class, which a save writes it to. Worked out each time, nothing of it is kept on the
	 * class: the file the program declares it in, as compiled; for a class the next save adds, class_name.verse in its
	 * module's folder; for a class only the text of an adopted file declares, that file. Empty for a generated class,
	 * and for an added class of a package with no folder.
	 */
	FString GetClassSourceFilePath(const FVerseCodeModelClass& Class) const;

	/**
	 * Puts every open class back as the program declares it, and tells the listeners. A rename a save wrote is kept
	 * while bKeepSavedRenames, as a build does; discarding the edits puts it back too.
	 */
	void RefreshFromProgram(bool bKeepSavedRenames);

	FSimpleMulticastDelegate ModelChangedEvent;

	FSimpleMulticastDelegate ProgramChangedEvent;

	uint32 ProgramGeneration = 0;

	TMulticastDelegate<void(const UE::Core::FVersePath&)> ClassSavedEvent;

	TMulticastDelegate<void(const UE::Core::FVersePath&)> ModuleSavedEvent;

	TMulticastDelegate<void(const UE::Core::FVersePath&)> ModelEditedEvent;

	/** See FVerseCodeModelEvent::HoldModelEdited. */
	int32 ModelEditedHoldDepth = 0;

	TArray<UE::Core::FVersePath> HeldModelEdited;

	TMulticastDelegate<void(const UE::Core::FVersePath&)> ClassAboutToChangeEvent;

	TMulticastDelegate<void(const UE::Core::FVersePath&, const UE::Core::FVersePath&)> ClassRenamedEvent;

	TUniquePtr<FVerseCodeModelProgramReader> Reader;

	mutable TMap<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>> ClassInstances;

	/** The renames no build has seen yet, and the translation to the program's paths that follows from them. */
	TUniquePtr<FVerseCodeModelRenames> Renames;

	/** The files whose classes were last read from another model's program: see FVerseCodeModelSource::AdoptFileFrom. */
	TUniquePtr<FVerseCodeModelAdoptedFiles> AdoptedFiles;

	/** See FVerseCodeModelSource::OnSaveAdoptedClass. */
	FVerseCodeModelSource::FSaveAdoptedClass SaveAdoptedClassDelegate;

	/**
	 * The module nodes made so far, kept as the class instances are: a build evicts one that nobody else holds and that
	 * carries no unsaved edit, and drops one the program no longer declares as a module.
	 */
	mutable TMap<UE::Core::FVersePath, TSharedRef<FVerseCodeModelVerseModule>> ModuleInstances;

	/** Cache misses FindClass extracted since the last model change, for the memory report. */
	mutable int32 ExtractedSinceModelChangeNum = 0;

	FVerseCodeModelQuery QueryApi;

	FVerseCodeModelProgram ProgramApi;

	FVerseCodeModelHeld HeldApi;

	FVerseCodeModelValidation ValidationApi;

	FVerseCodeModelText TextApi;

	FVerseCodeModelSource SourceApi;

	FVerseCodeModelEvent EventApi;

	FVerseCodeModelDebug DebugApi;

	mutable FVerseCodeModelListings ListingsApi;
};

#undef UE_API
