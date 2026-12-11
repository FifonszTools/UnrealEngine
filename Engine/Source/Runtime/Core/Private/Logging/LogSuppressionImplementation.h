// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Array.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Logging/LogSuppressionInterface.h"
#include "Misc/CoreMisc.h"
#include "UObject/NameTypes.h"

class FOutputDevice;
class UWorld;
struct FLogCategoryBase;

namespace UE::Logging::Private
{

/** Log suppression system implementation **/
class FLogSuppressionImplementation: public FLogSuppressionInterface, private FSelfRegisteringExec
{
	enum { NumInlineCategories = 256 };

#if !UE_BUILD_SHIPPING && !NO_LOGGING
public:
	/**
	 * Warns about a category name that Log commands cannot address.
	 * A category constructed during static initialization can come before LogHAL and the output devices exist,
	 * so its warning waits for the first ProcessConfigAndCommandLine.
	 */
	static void ReportBadCategoryName(FName Name);

private:
	/** Bad names of directly constructed categories, held until the first ProcessConfigAndCommandLine. */
	TArray<FName> PendingBadCategoryNames;
#endif // !UE_BUILD_SHIPPING && !NO_LOGGING

	/** Categories waiting to be added to ReverseAssociations */
	TArray<FLogCategoryBase*, TInlineAllocator<NumInlineCategories>> PendingAssociations;

	/** Associates a category name with a set of category pointers  **/
	TMultiMap<FName, FLogCategoryBase*> ReverseAssociations;
	/** Set of verbosity and break values that were set at boot time. **/
	TMap<FName, uint8> BootAssociations;
	/** For a given category stores the last non-zero verbosity...to support toggling without losing the specific verbosity level **/
	TMap<FName, uint8> ToggleAssociations;

	bool bInitialized = false;

	/**
	 * Process a "[cat] only" string command to the logging suppression system
	 * @param CmdString, string to process
	 * @return true if CmdString was a "[cat] only" string command, false otherwise
	 */
	bool ProcessLogOnly(const FString& CmdString, FOutputDevice& Ar);

	/**
	 * Process a string command to the logging suppression system
	 * @param CmdString, string to process
	 * @param FromBoot, if true, this is a boot time command, and is handled differently
	 */
	void ProcessCmdString(const FString& CmdString, bool FromBoot = false);

	/** Called after a change is made to the global verbosity...Iterates over all logging categories and adjusts them accordingly **/
	void ApplyGlobalChanges();

	/**
	 * Called twice typically. Once when a log category is constructed, and then once after we have processed the command line.
	 * The second call is needed to make sure the default is set correctly when it is changed on the command line or config file.
	 **/
	void SetupSuppress(FLogCategoryBase* Destination, FName NameFName);

	virtual void AssociateSuppress(FLogCategoryBase* Destination) override;

	void AssociateSuppressImpl(FLogCategoryBase* Destination);

	virtual void DisassociateSuppress(FLogCategoryBase* Destination) override;

	void OnConfigSectionsChanged(const FString& IniFilename, const TSet<FString>& SectionNames);

	virtual void ProcessConfigAndCommandLine() override;

	virtual const FLogCategoryBase* FindCategory(const FName& Name) const override;

	/** Console commands, see embeded usage statement **/
	virtual bool Exec_Runtime( UWorld* Inworld, const TCHAR* Cmd, FOutputDevice& Ar ) override;
};

} // UE::Logging::Private
