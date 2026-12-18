// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Misc/Change.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "VerseCodeModelSerialization.h"

class FVerseCodeModel;
class FVerseCodeModelTransactionContext;
class UObject;

namespace UE::VerseCodeModel::Transactions::Private
{

/**
 * The state of the class at the path as a transaction sees it: its saved form, or unset when the code model has
 * no such class, which includes a class added since the last build and taken out again.
 */
TOptional<FVerseCodeModelSavedClass> CaptureClass(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath);

/**
 * The module's own members as a transaction sees them: its saved form, or unset for a path that names no module the
 * code model holds, which includes one RemoveModule took out.
 */
TOptional<FVerseCodeModelSavedModule> CaptureModule(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ModuleVersePath);

/** Puts the module's own members back as Restore has them. Announces nothing. False, with the reason logged, when it could not. */
bool RestoreModule(FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ModuleVersePath, const FVerseCodeModelSavedModule& Restore);

/**
 * What the records of one undo or redo share while they are applied, in whatever order the editor applies them.
 * Putting a class back under a name respells the classes that name it, and may need the name the class of another
 * record still has: once the first record is applied, neither whether a record still holds nor where its class is
 * can be read off the model alone.
 */
struct FHistoryPass
{
	/**
	 * Each class a record reached before the class's own record was applied, as it was just before, by the path it had:
	 * what that record is judged against. Unset for a class that was not there.
	 */
	TMap<UE::Core::FVersePath, TOptional<FVerseCodeModelSavedClass>> StatesBefore;

	/** The classes moved out of the way of another going back to its name, by the path each had, to the path it waits at. */
	TMap<UE::Core::FVersePath, UE::Core::FVersePath> MovedAside;
};

/**
 * Puts the class back as Restore has it, or takes it out when Restore is unset; Current is the state it is in now,
 * which says where to find it. Announces nothing. False, with the reason logged, when the class could not be put back.
 *
 * @param MovedAside	The classes earlier calls of one pass moved out of another's way, as FHistoryPass keeps them:
 *						this class is looked for there, and a class holding the path this one goes back to is added.
 */
bool RestoreClass(FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath, const TOptional<FVerseCodeModelSavedClass>& Current, const TOptional<FVerseCodeModelSavedClass>& Restore,
	TMap<UE::Core::FVersePath, UE::Core::FVersePath>& MovedAside);

class FClassChange : public FSwapChange
{
public:
	FClassChange(
		TWeakPtr<FVerseCodeModelTransactionContext> InTransactions,
		UE::Core::FVersePath InClassVersePath,
		TOptional<FVerseCodeModelSavedClass> InRestore,
		TOptional<FVerseCodeModelSavedClass> InExpected,
		uint32 InProgramGeneration);

	virtual TUniquePtr<FChange> Execute(UObject* Object) override;

	virtual bool HasExpired(UObject* Object) const override;

	virtual FString ToString() const override;

private:
	/** Weak, as the record can outlive it in the undo buffer: a test's, once the test is over. */
	TWeakPtr<FVerseCodeModelTransactionContext> Transactions;

	/** By path rather than by instance: the class may not exist on one side of the change. */
	UE::Core::FVersePath ClassVersePath;

	TOptional<FVerseCodeModelSavedClass> Restore;

	TOptional<FVerseCodeModelSavedClass> Expected;

	/** The model's program generation when the record was taken: a later program may disagree with what it restores. */
	uint32 ProgramGeneration = 0;
};

/**
 * An edit of a module's own members. Unlike FClassChange, both sides are a module the model holds: a record is only
 * taken of a module that was there before the action and is still there after it.
 */
class FModuleChange : public FSwapChange
{
public:
	FModuleChange(
		TWeakPtr<FVerseCodeModelTransactionContext> InTransactions,
		UE::Core::FVersePath InModuleVersePath,
		FVerseCodeModelSavedModule InRestore,
		FVerseCodeModelSavedModule InExpected,
		uint32 InProgramGeneration);

	virtual TUniquePtr<FChange> Execute(UObject* Object) override;

	virtual bool HasExpired(UObject* Object) const override;

	virtual FString ToString() const override;

private:
	TWeakPtr<FVerseCodeModelTransactionContext> Transactions;

	UE::Core::FVersePath ModuleVersePath;

	FVerseCodeModelSavedModule Restore;

	FVerseCodeModelSavedModule Expected;

	/** As FClassChange's. */
	uint32 ProgramGeneration = 0;
};

} // namespace UE::VerseCodeModel::Transactions::Private
