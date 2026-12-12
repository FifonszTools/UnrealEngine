// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DeviceProfiles/DeviceProfileManager.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/ConfigContext.h"
#include "Misc/ConfigUtilities.h"
#include "Misc/CoreDelegates.h"
#include "Modules/ModuleManager.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "Misc/DelayedAutoRegister.h"
#include "UObject/Package.h"
#include "DeviceProfiles/DeviceProfile.h"
#include "Misc/DataDrivenPlatformInfoRegistry.h"
#include "UObject/UnrealType.h"
#if WITH_EDITOR
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#endif
#include "IDeviceProfileSelectorModule.h"

#include "DeviceProfiles/DeviceProfileFragment.h"
#include "GenericPlatform/GenericPlatformCrashContext.h"
#include "Misc/ScopeExit.h"
#include "Misc/StringBuilder.h"
#include "Containers/Ticker.h"
#include "Templates/UnrealTemplate.h"
#include "TargetPlatformQueries.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(DeviceProfileManager)


DEFINE_LOG_CATEGORY_STATIC(LogDeviceProfileManager, Log, All);

static TAutoConsoleVariable<FString> CVarDeviceProfileOverride(
	TEXT("dp.Override"),
	TEXT(""),
	TEXT("DeviceProfile override - setting this will use the named DP as the active DP. In addition, it will restore any\n")
	TEXT(" previous overrides before setting (does a dp.OverridePop before setting after the first time).\n")
	TEXT(" The commandline -dp option will override this on startup, but not when setting this at runtime\n"),
	ECVF_Default);

void OnCVarDeviceProfileLogActiveDeviceProfile(IConsoleVariable*)
{
	UDeviceProfileManager& DPManager = UDeviceProfileManager::Get();
	UE_LOGF(LogDeviceProfileManager, Log, "ActiveDeviceProfileName= %ls", *DPManager.GetActiveDeviceProfileName());

	TArray<TTuple<FName, FString>> DPChain = DPManager.GetDPChain(DPManager.GetActiveDeviceProfileName(), GConfig);

	for (const auto& DP : DPChain)
	{
		const FName& DPName = DP.Get<0>();
		UE_LOGF(LogDeviceProfileManager, Log, "   %ls", *DPName.ToString());
	}
}

static TAutoConsoleVariable<bool> CVarDeviceProfileLogActiveDeviceProfile(
	TEXT("dp.LogActiveDeviceProfile"),
	false,
	TEXT("Logs the result of GetActiveDeviceProfileName and GetDPChain"),
	FConsoleVariableDelegate::CreateStatic(OnCVarDeviceProfileLogActiveDeviceProfile),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarAllowScalabilityGroupsToChangeAtRuntime(
	TEXT("dp.AllowScalabilityGroupsToChangeAtRuntime"),
	0,
	TEXT("If true, device profile scalability bucket cvars will be set with scalability")
	TEXT("priority which allows them to be changed at runtime. Off by default.\n")
	TEXT("NOTE: CANNOT be set via DeviceProfile or -dpcvars!"),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarDeviceProfileApplyMode(
	TEXT("dp.CVarApplyMode"),
	2,
	TEXT("0: Legacy mode for setting a DP: Legacy DP walking, then unset everything from old, set everything in new\n")
	TEXT("1: Uses new DPChain walking, when changing DP cvars in a plugin, unset everything, then set everything\n")
	TEXT("2: New DPChain walking, when setting DP cvars in a plugin, set cvars in place\n")
	TEXT("May be changed at runtime, but unsetting and resetting DP cvars -DPApplyMode= commandline overrides the cvar."),
	FConsoleVariableDelegate::CreateStatic(&UDeviceProfileManager::HandleApplyModeChanged),
	ECVF_Default);

TMap<FString, FString> UDeviceProfileManager::DeviceProfileScalabilityCVars;
TMap<FString, FString> UDeviceProfileManager::PreviewDeviceProfileScalabilityCVars;

FString UDeviceProfileManager::BackupSuffix = TEXT("_Backup");
TMap<FString, FPushedCVarSetting> UDeviceProfileManager::PushedSettings;
TArray<FSelectedFragmentProperties> UDeviceProfileManager::PlatformFragmentsSelected;
TArray<TTuple<FName, FString>> UDeviceProfileManager::ActiveDeviceProfileChain;

UDeviceProfileManager* UDeviceProfileManager::DeviceProfileManagerSingleton = nullptr;

// when objects are ready, we can create the singleton properly, this makes it as early as possible, just in case other Object creation
// didnt't create it along the way
FDelayedAutoRegisterHelper GDPManagerSingletonHelper(EDelayedRegisterRunPhase::ObjectSystemReady, [] { UDeviceProfileManager::Get(); });

#if WITH_EDITOR && !WITH_ENGINE
// Target platforms only hold their texture groups WITH_ENGINE, so LoadProfiles keeps them here
static TMap<const ITargetPlatformSettings*, const UTextureLODSettings*> GTargetPlatformLODSettings;

static const UTextureLODSettings* FindLODSettings(const ITargetPlatformSettings& Settings)
{
	UDeviceProfileManager::Get();
	return GTargetPlatformLODSettings.FindRef(&Settings);
}

static const bool GFindLODSettingsSet = (UE::TargetPlatformQueries::FindLODSettings = &FindLODSettings) != nullptr;
#endif

namespace UE::CVarApplyMode
{
	// The resolved dp.CVarApplyMode. -1 until first resolved from the cvar/commandline; thereafter updated only by
	// the safe-transition handler (UDeviceProfileManager::HandleApplyModeChanged), so a runtime change re-applies the
	// active profile rather than leaving the two modes' incompatible cvar bookkeeping mixed.
	static int32 ResolvedMode = -1;
	// True while a -DPApplyMode= commandline override is in effect; locks the mode for the session.
	static bool bForcedByCommandline = false;
	// True while an operation applies or tears down the active profile or a preview. Operations requested by cvar
	// callbacks while it is set are rejected.
	static bool bProfileOperationInProgress = false;
	// Dynamic config changes notified while an operation ran, reconciled against the current config once it finishes.
	static bool bDynamicConfigPending = false;
	static TMap<FName, TSet<FString>> PendingModifiedSections;
	// True while a dynamic config change is processed; a change notified then is reconciled by a later pass.
	static bool bProcessingDynamicConfig = false;
	static FTSTicker::FDelegateHandle DynamicConfigTicker;
	static FDelegateHandle DynamicConfigNotificationHandle;
	// True when a dynamic config change left the editor preview stale. Re-applying the whole preview device profile is
	// expensive and config changes come in bursts (e.g. every game feature plugin loaded or unloaded when PIE starts or
	// stops), so the core ticker re-applies it once for the whole burst.
	static bool bPreviewRefreshPending = false;
	// The dp.Override value of the last accepted request, restored to the cvar when a request is rejected.
	static FString AcceptedOverrideValue;
	// The cvars each entry of the active chain set in the last tagged-mode apply, parallel to the active chain, so a
	// dynamic config change can tell what an entry added, changed or removed.
	static TArray<TMap<FName, FString>> ActiveChainCVars;
	// Scalability groups whose chain values were unset; the next apply applies the levels they fall back to unless it
	// sets them itself.
	static TSet<FName> UnsetScalabilityGroups;
	// Cvars the chain set while they were placeholders. Registering one keeps only an untagged value, so the chain's
	// tags stay missing from its history until the chain is torn down.
	static TSet<FName> UntrackedChainCVars;
	// True once a selection is in place, matched or explicit, so a match with no fragments is not matched again.
	static bool bPlatformFragmentsSelected = false;
	// True while PlatformFragmentsSelected is a caller's explicit selection rather than the matching rules' result.
	static bool bPlatformFragmentsExplicit = false;
	// Advances whenever the selection or one of its toggles changes, so a reconcile can tell a listener changed it.
	static uint32 PlatformFragmentsRevision = 0;
	// True after a reapply asked for the selection to be matched again by the next apply, keeping its toggles.
	static bool bPlatformFragmentsRefreshPending = false;
	// The MatchingRules the selection was matched from; a dynamic config change re-matches only when they differ.
	static TArray<FString> MatchedRules;
	// True from a reapply's will-reapply broadcast to the end of its operation, in ReapplyDeviceProfile and in the
	// reconcile; a reapply nested there sends no pair of its own.
	static bool bReapplyListenersNotified = false;
#if WITH_DEV_AUTOMATION_TESTS
	// Test-only override so a single process can drive the apply mode through each value. Setting it through
	// UDeviceProfileManager::SetCVarApplyModeForTesting transitions the active profile. Takes precedence over ResolvedMode.
	static TOptional<int32> TestOverride;
#endif

	static void ResolveIfNeeded()
	{
		if (ResolvedMode == -1)
		{
			// use the cvar value by default
			ResolvedMode = CVarDeviceProfileApplyMode.GetValueOnAnyThread();
			// allow the cmdline to override it, and lock it for the session if so
			int32 CommandlineMode = 0;
			if (FParse::Value(FCommandLine::Get(), TEXT("DPApplyMode="), CommandlineMode))
			{
				ResolvedMode = CommandlineMode;
				bForcedByCommandline = true;
			}
		}
	}
}

static void ConditionalLoadCVars()
{
	static bool bHasRun = false;
	if (!bHasRun)
	{
		bHasRun = true;

		FString Value;
		static int StartVal = CVarAllowScalabilityGroupsToChangeAtRuntime.GetValueOnAnyThread();
		// Preload a cvar we rely on in the loop below
		if (GConfig->GetString(TEXT("ConsoleVariables"), TEXT("dp.AllowScalabilityGroupsToChangeAtRuntime"), Value, *GEngineIni))
		{
			CVarAllowScalabilityGroupsToChangeAtRuntime.AsVariable()->Set(*Value, ECVF_SetBySystemSettingsIni);
		}
		static int EndVal = CVarAllowScalabilityGroupsToChangeAtRuntime.GetValueOnAnyThread();
		if (GConfig->GetString(TEXT("ConsoleVariables"), TEXT("dp.CVarApplyMode"), Value, *GEngineIni))
		{
			CVarDeviceProfileApplyMode.AsVariable()->Set(*Value, ECVF_SetBySystemSettingsIni);
		}
	}
}

int32 CVarSetMode()
{
#if WITH_DEV_AUTOMATION_TESTS
	if (UE::CVarApplyMode::TestOverride.IsSet())
	{
		return UE::CVarApplyMode::TestOverride.GetValue();
	}
#endif

	UE::CVarApplyMode::ResolveIfNeeded();
	return UE::CVarApplyMode::ResolvedMode;
}

struct UDeviceProfileManager::FProfileOperationScope
{
	FProfileOperationScope()
	{
		UE::CVarApplyMode::bProfileOperationInProgress = true;
	}

	~FProfileOperationScope()
	{
		UE::CVarApplyMode::bProfileOperationInProgress = false;
		ReconcilePendingDynamicConfigChanges();
	}
};

static bool RejectNestedProfileOperation(const TCHAR* Operation)
{
	if (UE::CVarApplyMode::bProfileOperationInProgress)
	{
		UE_LOGF(LogDeviceProfileManager, Warning, "%ls ignored - requested while a device profile operation is in progress.", Operation);
		return true;
	}
	return false;
}

// Puts a request cvar back to its accepted value in the entry the rejected request wrote, keeping that entry's
// priority and tag. The entry is the one in effect, as its change ran the callback, so nothing below it moves.
static void RevertRejectedRequest(IConsoleVariable* CVar, const FString& AcceptedValue)
{
	IConsoleVariable::FSetContext Context;
	Context.Flags = (EConsoleVariableFlags)((CVar->GetFlags() & ECVF_SetByMask) | ECVF_Set_SetOnly_Unsafe);
	Context.TagMode = IConsoleVariable::FSetContext::ETagMode::ReplaceCurrent;
	Context.PriorityMode = IConsoleVariable::FSetContext::EPriorityMode::ReplaceCurrent;
	CVar->Set(*AcceptedValue, Context);
}

static void RestorePushedState(TMap<FString, FPushedCVarSetting>& PushedSettings);

#if WITH_DEV_AUTOMATION_TESTS
void UDeviceProfileManager::SetCVarApplyModeForTesting(TOptional<int32> Mode)
{
	if (RejectNestedProfileOperation(TEXT("SetCVarApplyModeForTesting")))
	{
		return;
	}
	FProfileOperationScope Scope;

	// Move the active profile across the switch as a runtime transition does, so the profile applied at boot does not
	// keep the outgoing mode's bookkeeping.
	if (DeviceProfileManagerSingleton != nullptr)
	{
		RestorePushedState(PushedSettings);
		PushedSettings.Reset();
	}
	UE::CVarApplyMode::TestOverride = Mode;
	if (DeviceProfileManagerSingleton != nullptr)
	{
		InitializeCVarsForActiveDeviceProfileInternal(false, false, false);
	}
}
#endif

static bool IsScalabilityGroup(FName CVarName)
{
	TStringBuilder<128> CVarNameString;
	CVarName.ToString(CVarNameString);
	return CVarNameString.ToView().StartsWith(TEXT("sg."));
}

static uint32 GetDeviceProfileCVarPriority(FName CVarName)
{
	return IsScalabilityGroup(CVarName) ? ECVF_SetByScalability : ECVF_SetByDeviceProfile;
}

// Ini-created placeholders (ECVF_CreatedFromIni) for cvars not registered yet are hidden from FindConsoleObject while
// their name stays registered. They keep no history, so the last value set wins. If no profile entry retains an
// unregistered CVar, its placeholder keeps the last value, matching a full apply.
static bool IsCVarPlaceholder(FName CVarName)
{
	const FString Name = CVarName.ToString();
	return IConsoleManager::Get().FindConsoleObject(*Name, false) == nullptr && IConsoleManager::Get().IsNameRegistered(*Name);
}

static void RecordIfPlaceholder(FName CVarName)
{
	if (IsCVarPlaceholder(CVarName))
	{
		UE::CVarApplyMode::UntrackedChainCVars.Add(CVarName);
	}
}

// Cvars whose history may lack the chain's tags, so their chain values cannot be anchored to one another.
static bool IsUntrackedChainCVar(FName CVarName)
{
	return UE::CVarApplyMode::UntrackedChainCVars.Contains(CVarName) || IsCVarPlaceholder(CVarName);
}

// Higher-priority overrides can prevent the requested value from taking effect.
static void LogChainEntryCVarSet(FName Tag, const FString& CVarKey, const IConsoleVariable* CVar, const FString& OldValue, const FString& RequestedValue)
{
	if (CVar != nullptr)
	{
		UE_LOGF(LogDeviceProfileManager, Log, "Setting Device Profile CVar: [[%ls:%ls -> %ls]] from %ls", *CVarKey, *OldValue, *CVar->GetString(), *Tag.ToString());
	}
	else
	{
		UE_LOGF(LogDeviceProfileManager, Log, "Creating unregistered Device Profile CVar: [[%ls:%ls]] from %ls", *CVarKey, *RequestedValue, *Tag.ToString());
	}
}

static void SetChainEntryCVar(FName Tag, FName CVarName, const FString& Value, uint32 SetFlags = 0)
{
	// an unregistered cvar's placeholder would keep set flags as its own flags
	const FString CVarKey = CVarName.ToString();
	const IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(*CVarKey, false);
	const bool bLogChange = UE_LOG_ACTIVE(LogDeviceProfileManager, Log);
	const FString OldValue = bLogChange && CVar != nullptr ? CVar->GetString() : FString();
	const uint32 RegisteredSetFlags = CVar != nullptr ? SetFlags : 0;
	UE::ConfigUtilities::OnSetCVarFromIniEntry(*GDeviceProfilesIni, *CVarKey, *Value, GetDeviceProfileCVarPriority(CVarName) | RegisteredSetFlags, false, true, Tag);
	if (bLogChange)
	{
		LogChainEntryCVarSet(Tag, CVarKey, CVar, OldValue, Value);
	}
	RecordIfPlaceholder(CVarName);
}

static void InsertChainEntryCVar(FName Tag, FName CVarName, const FString& Value, IConsoleVariable::FSetContext::ETagMode TagMode, FName AnchorTag, uint32 SetFlags)
{
	const FString CVarKey = CVarName.ToString();
	IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(*CVarKey, false);
	if (CVar == nullptr || CVar->TestFlags(ECVF_Cheat))
	{
		// unregistered and cheat cvars get the regular ini handling
		SetChainEntryCVar(Tag, CVarName, Value, SetFlags);
		return;
	}

	const bool bLogChange = UE_LOG_ACTIVE(LogDeviceProfileManager, Log);
	const FString OldValue = bLogChange ? CVar->GetString() : FString();
	IConsoleVariable::FSetContext Context((EConsoleVariableFlags)(GetDeviceProfileCVarPriority(CVarName) | SetFlags), Tag);
	Context.TagMode = TagMode;
	Context.AnchorTag = AnchorTag;
	CVar->Set(UE::ConfigUtilities::ConvertValueFromHumanFriendlyValue(*Value), Context);
	if (bLogChange)
	{
		LogChainEntryCVarSet(Tag, CVarKey, CVar, OldValue, Value);
	}
}

static void UnsetChainEntryCVar(FName Tag, FName CVarName)
{
	const FString CVarKey = CVarName.ToString();
	if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(*CVarKey, false))
	{
		const bool bLogChange = UE_LOG_ACTIVE(LogDeviceProfileManager, Log);
		const FString OldValue = bLogChange ? CVar->GetString() : FString();
		CVar->Unset((EConsoleVariableFlags)GetDeviceProfileCVarPriority(CVarName), Tag);
		if (bLogChange)
		{
			UE_LOGF(LogDeviceProfileManager, Log, "Unsetting Device Profile CVar: [[%ls:%ls -> %ls]] from %ls", *CVarKey, *OldValue, *CVar->GetString(), *Tag.ToString());
		}
	}
}

static void UnsetActiveDeviceProfileChainTags()
{
	IConsoleManager& ConsoleManager = IConsoleManager::Get();

	TMap<FName, FString> OldValues;
	if (UE_LOG_ACTIVE(LogDeviceProfileManager, Log))
	{
		for (const TMap<FName, FString>& EntryCVars : UE::CVarApplyMode::ActiveChainCVars)
		{
			for (const TPair<FName, FString>& Pair : EntryCVars)
			{
				if (!OldValues.Contains(Pair.Key))
				{
					if (const IConsoleVariable* CVar = ConsoleManager.FindConsoleVariable(*Pair.Key.ToString(), false))
					{
						OldValues.Add(Pair.Key, CVar->GetString());
					}
				}
			}
		}
	}

	for (const TTuple<FName, FString>& DP : UDeviceProfileManager::GetActiveDeviceProfileChain())
	{
		ConsoleManager.UnsetAllConsoleVariablesWithTag(DP.Get<0>());
	}

	for (const TPair<FName, FString>& OldValue : OldValues)
	{
		const FString CVarKey = OldValue.Key.ToString();
		if (const IConsoleVariable* CVar = ConsoleManager.FindConsoleVariable(*CVarKey, false))
		{
			const FString NewValue = CVar->GetString();
			if (NewValue != OldValue.Value)
			{
				UE_LOGF(LogDeviceProfileManager, Log, "Unsetting Device Profile CVar: [[%ls:%ls -> %ls]]", *CVarKey, *OldValue.Value, *NewValue);
			}
		}
	}

	// Unset does not run scalability callbacks. The next apply applies the revealed levels it does not replace.
	for (const TMap<FName, FString>& EntryCVars : UE::CVarApplyMode::ActiveChainCVars)
	{
		for (const TPair<FName, FString>& Pair : EntryCVars)
		{
			if (IsScalabilityGroup(Pair.Key))
			{
				UE::CVarApplyMode::UnsetScalabilityGroups.Add(Pair.Key);
			}
		}
	}
	UE::CVarApplyMode::ActiveChainCVars.Reset();
	UE::CVarApplyMode::UntrackedChainCVars.Reset();
}

// Records a scalability group an override set, when the override's value is the one in effect.
static void RecordAppliedScalabilityGroup(const FString& CVarKey, EConsoleVariableFlags SetBy, TSet<FName>& AppliedScalabilityGroups)
{
	const FName CVarName(*CVarKey);
	const IConsoleVariable* CVar = IsScalabilityGroup(CVarName) ? IConsoleManager::Get().FindConsoleVariable(*CVarKey, false) : nullptr;
	if (CVar != nullptr && (CVar->GetFlags() & ECVF_SetByMask) == SetBy)
	{
		AppliedScalabilityGroups.Add(CVarName);
	}
}

// Applies the revealed level of each unset scalability group that an apply did not set itself, so each group's
// section is applied once with its final level.
template <typename CVarMapType>
static void ApplyRevealedScalabilityLevels(const CVarMapType& AppliedCVars)
{
	for (const FName& GroupName : UE::CVarApplyMode::UnsetScalabilityGroups)
	{
		if (AppliedCVars.Contains(GroupName))
		{
			continue;
		}
		if (IConsoleVariable* GroupCVar = IConsoleManager::Get().FindConsoleVariable(*GroupName.ToString()))
		{
			GroupCVar->OnChangedDelegate().Broadcast(GroupCVar);
		}
	}
	UE::CVarApplyMode::UnsetScalabilityGroups.Reset();
}

void UDeviceProfileManager::RefreshDeviceProfileScalabilityCVars()
{
	if (CVarAllowScalabilityGroupsToChangeAtRuntime.GetValueOnGameThread() > 0)
	{
		DeviceProfileScalabilityCVars.Reset();
		for (const TMap<FName, FString>& EntryCVars : UE::CVarApplyMode::ActiveChainCVars)
		{
			for (const TPair<FName, FString>& Pair : EntryCVars)
			{
				if (IsScalabilityGroup(Pair.Key))
				{
					DeviceProfileScalabilityCVars.Add(Pair.Key.ToString(), Pair.Value);
				}
			}
		}
	}
}

// Updates the changed entries of an unchanged chain without rebuilding it. Later entries keep overriding earlier ones,
// and values set above the chain at the same priority (a user's scalability levels) stay in effect where a chain entry
// provides an insertion anchor and the cvar keeps a history.
void UDeviceProfileManager::UpdateChainEntriesInPlace(const TArray<TTuple<FName, FString>>& Chain, TArray<TPair<int32, TMap<FName, FString>>>& ModifiedEntries)
{
	TArray<TMap<FName, FString>>& ChainCVars = UE::CVarApplyMode::ActiveChainCVars;

	// Scalability callbacks wait until every entry is updated, so only the final levels are applied.
	TMap<FName, FString> GroupLevelsBefore;
	for (const TPair<int32, TMap<FName, FString>>& Entry : ModifiedEntries)
	{
		const TMap<FName, FString>* OldAndNewCVars[] = { &ChainCVars[Entry.Key], &Entry.Value };
		for (const TMap<FName, FString>* EntryCVars : OldAndNewCVars)
		{
			for (const TPair<FName, FString>& Pair : *EntryCVars)
			{
				if (IsScalabilityGroup(Pair.Key) && !GroupLevelsBefore.Contains(Pair.Key))
				{
					if (const IConsoleVariable* GroupCVar = IConsoleManager::Get().FindConsoleVariable(*Pair.Key.ToString(), false))
					{
						GroupLevelsBefore.Add(Pair.Key, GroupCVar->GetString());
					}
				}
			}
		}
	}

	// cvars without the chain's tags in their history are set once the chain is fully updated, from the last entry
	// that sets them; this keeps no user override above them
	TSet<FName> UntrackedCVars;

	for (TPair<int32, TMap<FName, FString>>& Entry : ModifiedEntries)
	{
		const int32 EntryIndex = Entry.Key;
		const FName Tag = Chain[EntryIndex].Get<0>();
		const TMap<FName, FString>& NewCVars = Entry.Value;
		const TMap<FName, FString>& OldCVars = ChainCVars[EntryIndex];

		for (const TPair<FName, FString>& Pair : OldCVars)
		{
			if (NewCVars.Contains(Pair.Key))
			{
				continue;
			}

			if (IsUntrackedChainCVar(Pair.Key))
			{
				UntrackedCVars.Add(Pair.Key);
			}
			if (!IsCVarPlaceholder(Pair.Key))
			{
				UnsetChainEntryCVar(Tag, Pair.Key);
			}
		}

		for (const TPair<FName, FString>& Pair : NewCVars)
		{
			const FString* OldValue = OldCVars.Find(Pair.Key);
			if (OldValue != nullptr && *OldValue == Pair.Value)
			{
				continue;
			}

			if (IsUntrackedChainCVar(Pair.Key))
			{
				UntrackedCVars.Add(Pair.Key);
				continue;
			}

			const uint32 DeferredFlags = IsScalabilityGroup(Pair.Key) ? ECVF_Set_SetOnly_Unsafe : 0;
			if (OldValue != nullptr)
			{
				SetChainEntryCVar(Tag, Pair.Key, Pair.Value, ECVF_Set_ReplaceExistingTag | DeferredFlags);
				continue;
			}

			// a gained value goes beneath the nearest later entry that sets it, else above the nearest earlier one, so the
			// chain's order and the values above the chain are kept
			FName AnchorTag;
			IConsoleVariable::FSetContext::ETagMode TagMode = IConsoleVariable::FSetContext::ETagMode::InsertBelow;
			for (int32 LaterIndex = EntryIndex + 1; LaterIndex < Chain.Num() && AnchorTag.IsNone(); LaterIndex++)
			{
				if (ChainCVars[LaterIndex].Contains(Pair.Key))
				{
					AnchorTag = Chain[LaterIndex].Get<0>();
				}
			}
			for (int32 EarlierIndex = EntryIndex - 1; EarlierIndex >= 0 && AnchorTag.IsNone(); EarlierIndex--)
			{
				if (ChainCVars[EarlierIndex].Contains(Pair.Key))
				{
					AnchorTag = Chain[EarlierIndex].Get<0>();
					TagMode = IConsoleVariable::FSetContext::ETagMode::InsertAbove;
				}
			}

			// with no chain value to anchor to, set it as an apply would
			if (AnchorTag.IsNone())
			{
				SetChainEntryCVar(Tag, Pair.Key, Pair.Value, DeferredFlags);
			}
			else
			{
				InsertChainEntryCVar(Tag, Pair.Key, Pair.Value, TagMode, AnchorTag, DeferredFlags);
			}
		}

		ChainCVars[EntryIndex] = MoveTemp(Entry.Value);
	}

	for (const FName& CVarName : UntrackedCVars)
	{
		for (int32 EntryIndex = Chain.Num() - 1; EntryIndex >= 0; EntryIndex--)
		{
			if (const FString* Value = ChainCVars[EntryIndex].Find(CVarName))
			{
				SetChainEntryCVar(Chain[EntryIndex].Get<0>(), CVarName, *Value, IsScalabilityGroup(CVarName) ? ECVF_Set_SetOnly_Unsafe : 0);
				break;
			}
		}
	}

	RefreshDeviceProfileScalabilityCVars();

	for (const TPair<FName, FString>& Group : GroupLevelsBefore)
	{
		IConsoleVariable* GroupCVar = IConsoleManager::Get().FindConsoleVariable(*Group.Key.ToString(), false);
		if (GroupCVar != nullptr && GroupCVar->GetString() != Group.Value)
		{
			GroupCVar->OnChangedDelegate().Broadcast(GroupCVar);
		}
	}
}

// A changed chain, or any change in mode 1, re-applies the profile; mode 2 updates the changed entries in place. With
// no ModifiedSections every entry is compared.
void UDeviceProfileManager::ReconcileActiveDeviceProfileChain(const TSet<FString>* ModifiedSections)
{
	UDeviceProfileManager& DPManager = UDeviceProfileManager::Get();
	FString ActiveProfileName = DPManager.GetActiveDeviceProfileName();
	// a changed selection is committed inside the operation, so listeners see it together with the cvars it produced
	const uint32 RevisionBefore = UE::CVarApplyMode::PlatformFragmentsRevision;
	TOptional<TArray<FSelectedFragmentProperties>> RematchedFragments = RematchPlatformFragments(ActiveProfileName);
	TArray<TTuple<FName, FString>> NewChain = GetDPChain(ActiveProfileName, GConfig, RematchedFragments.IsSet() ? RematchedFragments.GetValue() : PlatformFragmentsSelected);

	// if the chain has changed, for safety, we wipe all previous cvars and start over
	const bool bChainChanged = NewChain != DPManager.GetActiveDeviceProfileChain() || NewChain.Num() != UE::CVarApplyMode::ActiveChainCVars.Num();

	TArray<TPair<int32, TMap<FName, FString>>> ModifiedEntries;
	for (int32 ChainIndex = 0; ChainIndex < NewChain.Num() && !bChainChanged; ChainIndex++)
	{
		const FString& DPSectionName = NewChain[ChainIndex].Get<1>();
		if (ModifiedSections == nullptr || ModifiedSections->Contains(DPSectionName))
		{
			const bool bIsFragment = DPSectionName.EndsWith(UDeviceProfileFragment::StaticClass()->GetName());
			const EDeviceProfileMode DeviceProfileMode = bIsFragment ? EDeviceProfileMode::DPM_SetCVarsForSingleFragment : EDeviceProfileMode::DPM_SetCVarsForSingleDP;

			const FString DPNameString = NewChain[ChainIndex].Get<0>().ToString();
			TMap<FName, FString> EntryCVars = DPManager.GatherDeviceProfileCVars({ &DPNameString, DeviceProfileMode });
			if (ModifiedSections != nullptr || !EntryCVars.OrderIndependentCompareEqual(UE::CVarApplyMode::ActiveChainCVars[ChainIndex]))
			{
				ModifiedEntries.Emplace(ChainIndex, MoveTemp(EntryCVars));
			}
		}
	}

	// mode 1 unsets everything, then sets everything; mode 2 updates the modified entries in place
	if (bChainChanged || (CVarSetMode() == 1 && !ModifiedEntries.IsEmpty()))
	{
		// Let listeners preserve and restore user scalability around a full reapply, unless ReapplyDeviceProfile's
		// notification already covers this one.
		const bool bNotify = !UE::CVarApplyMode::bReapplyListenersNotified;
		{
			// the guard covers the listeners too, so a reapply one of them requests is nested in this notification;
			// one the sinks or the post-reapply listeners below request is not, unless an enclosing reapply's
			// notification covers this reconcile, and so them
			TGuardValue<bool> NotifiedGuard(UE::CVarApplyMode::bReapplyListenersNotified, true);
			if (bNotify)
			{
				DPManager.PreReapplyDeviceProfilesDelegate.Broadcast();
			}
			FProfileOperationScope Scope;
			if (bNotify)
			{
				// a listener may have changed the profile, its selection, or the config; then the selection is matched
				// for what is active now
				const FString ProfileNameNow = DPManager.GetActiveDeviceProfileName();
				if (ProfileNameNow != ActiveProfileName || UE::CVarApplyMode::PlatformFragmentsRevision != RevisionBefore
					|| UE::CVarApplyMode::bDynamicConfigPending)
				{
					ActiveProfileName = ProfileNameNow;
					RematchedFragments = RematchPlatformFragments(ActiveProfileName);
				}
			}
			if (RematchedFragments.IsSet())
			{
				SetMatchedPlatformFragments(ActiveProfileName, GConfig, MoveTemp(RematchedFragments.GetValue()));
			}
			// a listener may also have changed the apply mode, so the teardown follows the mode in effect now
			RestorePushedState(PushedSettings);
			InitializeCVarsForActiveDeviceProfileInternal(false, false, false);
		}
		IConsoleManager::Get().CallAllConsoleVariableSinks();
		if (bNotify)
		{
			DPManager.PostReapplyDeviceProfilesDelegate.Broadcast();
		}
	}
	else if (!ModifiedEntries.IsEmpty() || RematchedFragments.IsSet())
	{
		FProfileOperationScope Scope;
		if (RematchedFragments.IsSet())
		{
			SetMatchedPlatformFragments(ActiveProfileName, GConfig, MoveTemp(RematchedFragments.GetValue()));
		}
		if (!ModifiedEntries.IsEmpty())
		{
			UpdateChainEntriesInPlace(NewChain, ModifiedEntries);
		}
	}
}

void UDeviceProfileManager::ApplyDynamicConfigChange(const TMap<FName, TSet<FString>>& ModifiedSectionsPerBranch)
{
	// operations run here do not reconcile pending changes when they finish; the caller runs one pass afterwards
	TGuardValue<bool> ProcessingGuard(UE::CVarApplyMode::bProcessingDynamicConfig, true);

	const TSet<FString>* DeviceProfileSections = ModifiedSectionsPerBranch.Find(*GDeviceProfilesIni);
	if (DeviceProfileSections != nullptr)
	{
		if (CVarSetMode() > 0)
		{
			ReconcileActiveDeviceProfileChain(DeviceProfileSections);
		}
		else
		{
			TSet<FString> DeviceProfilesToQuery;
			int32 DeviceProfilePatternLength = UDeviceProfile::StaticClass()->GetName().Len() + 1;
			for (const FString& Section : *DeviceProfileSections)
			{
				DeviceProfilesToQuery.Add(Section.LeftChop(DeviceProfilePatternLength));
			}

			// an imported selector section is not a profile section, but its rules choose the active profile's fragments
			TArray<FString> ImportedSelectors;
			GConfig->GetArray(*(Get().GetActiveDeviceProfileName() + TEXT(" ") + UDeviceProfile::StaticClass()->GetName()),
				TEXT("ImportFragmentSelectors"), ImportedSelectors, GDeviceProfilesIni);
			const bool bImportedRulesChanged = ImportedSelectors.ContainsByPredicate([DeviceProfileSections](const FString& SelectorSection) { return DeviceProfileSections->Contains(SelectorSection); });

			if (bImportedRulesChanged || Get().DoActiveProfilesReference(DeviceProfilesToQuery))
			{
				Get().ReapplyDeviceProfile();
			}
		}
	}

	// if we modify a scalability group section (ie EffectsQuality@2) that matches current value, re-set the group to apply the modified group
	const TSet<FString>* ScalabilitySections = ModifiedSectionsPerBranch.Find(*GScalabilityIni);
	if (ScalabilitySections != nullptr)
	{
		for (const FString& SectionName : *ScalabilitySections)
		{
			FString Group, Level;
			if (SectionName.Split(TEXT("@"), &Group, &Level))
			{
				FString SGName = FString::Printf(TEXT("sg.%s"), *Group);
				IConsoleVariable* SGVar = IConsoleManager::Get().FindConsoleVariable(*SGName);
				if (SGVar != nullptr)
				{
					if (SGVar->GetString() == Level)
					{
						// keep the current entry's tag, so device profile ownership of the group is unchanged
						SGVar->ReplaceCurrentPriorityAndTag(*Level);
					}
				}
			}
		}
	}

#if ALLOW_OTHER_PLATFORM_CONFIG
	// Config changed, so cached platform values and any active preview are stale
	if (GIsEditor && !IsRunningCommandlet())
	{
		// clearing the cached other-platform values is cheap, so they follow the config right away
		IConsoleManager::Get().ClearAllPlatformCVars();
		// re-applying the preview is not, so the core ticker does it once for the whole burst of changes
		UE::CVarApplyMode::bPreviewRefreshPending = true;
	}
#endif
}

void UDeviceProfileManager::TickDynamicConfigChanges()
{
	ReconcilePendingDynamicConfigChanges();

#if ALLOW_OTHER_PLATFORM_CONFIG
	// after the reconciliation, so the preview follows the config it leaves; not at engine exit, as changing the preview
	// cvars calls their change callbacks into systems that may already be shut down
	if (UE::CVarApplyMode::bPreviewRefreshPending && !IsEngineExitRequested() && DeviceProfileManagerSingleton != nullptr)
	{
		UE::CVarApplyMode::bPreviewRefreshPending = false;
		// part of processing the dynamic config changes, so it runs no reconcile pass of its own when it finishes; changes
		// notified during the refresh wait for the next tick
		TGuardValue<bool> ProcessingGuard(UE::CVarApplyMode::bProcessingDynamicConfig, true);
		DeviceProfileManagerSingleton->RefreshPreviewAfterDynamicConfig();
	}
#endif
}

void UDeviceProfileManager::ReconcilePendingDynamicConfigChanges()
{
	// nothing is pending before the manager exists (the boot-time apply registers no notifications)
	if (!UE::CVarApplyMode::bDynamicConfigPending || UE::CVarApplyMode::bProfileOperationInProgress
		|| UE::CVarApplyMode::bProcessingDynamicConfig || DeviceProfileManagerSingleton == nullptr)
	{
		return;
	}

	// one pass; a change notified by it stays pending for the next one
	UE::CVarApplyMode::bDynamicConfigPending = false;
	const TMap<FName, TSet<FString>> ModifiedSectionsPerBranch = MoveTemp(UE::CVarApplyMode::PendingModifiedSections);
	UE::CVarApplyMode::PendingModifiedSections.Reset();
	ApplyDynamicConfigChange(ModifiedSectionsPerBranch);
}

UDeviceProfileManager& UDeviceProfileManager::Get(bool bFromPostCDOContruct)
{
	if (DeviceProfileManagerSingleton == nullptr)
	{
#if DO_CHECK
		checkf(UDeviceProfileManager::StaticClass() && UDeviceProfileManager::StaticClass()->DebugIsPropertyChainReady(),
			TEXT("UDeviceProfileManager::Get() was called before the Object system is ready, refactor the calling code!"));
#endif

		UE_SCOPED_ENGINE_ACTIVITY("Loading Device Profiles");
		static bool bEntered = false;
		if (bEntered && bFromPostCDOContruct)
		{
			return *(UDeviceProfileManager*)0x3; // we know that the return value is never used, linux hates null here, which would be less weird. 
		}
		bEntered = true;
		DeviceProfileManagerSingleton = NewObject<UDeviceProfileManager>();

		DeviceProfileManagerSingleton->AddToRoot();
		DeviceProfileManagerSingleton->LoadProfiles();

		// always start with an active profile, even if we create it on the spot
		UDeviceProfile* ActiveProfile = DeviceProfileManagerSingleton->FindProfile(GetPlatformDeviceProfileName());
		DeviceProfileManagerSingleton->SetActiveDeviceProfile(ActiveProfile);

		// now we allow the cvar changes to be acknowledged
		UE::CVarApplyMode::AcceptedOverrideValue = CVarDeviceProfileOverride.GetValueOnGameThread();
		CVarDeviceProfileOverride.AsVariable()->SetOnChangedCallback(FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* Variable)
		{
			UDeviceProfileManager::Get().HandleDeviceProfileOverrideChange();
		}));

		IConsoleManager::Get().RegisterConsoleCommand(
			TEXT("dp.Override.Restore"),
			TEXT("Restores any cvars set by dp.Override to their previous value"),
			FConsoleCommandDelegate::CreateLambda([]()
			{
				UDeviceProfileManager::Get().RestoreDefaultDeviceProfile();
			}),
			ECVF_Default
		);

#if ALLOW_OTHER_PLATFORM_CONFIG
		FCoreDelegates::GatherDeviceProfileCVars.BindLambda([](const FString& DeviceProfileName) { return UDeviceProfileManager::Get().GatherDeviceProfileCVars({ &DeviceProfileName, EDeviceProfileMode::DPM_CacheValues }); });
#endif

		// let any other code that needs the DPManager to run now
		FDelayedAutoRegisterHelper::RunAndClearDelayedAutoRegisterDelegates(EDelayedRegisterRunPhase::DeviceProfileManagerReady);
		
		// when we load/unload dynamic configs, we may need to propagate those changes to the active DP
		UE::CVarApplyMode::DynamicConfigNotificationHandle = UE::DynamicConfig::UpdateCVarsAndDeviceProfiles.AddStatic(&UDeviceProfileManager::UpdateCVarsAfterDynamicConfig);

		// changes notified while an operation ran are reconciled when it finishes, or here, one pass per tick, so a
		// change notified by a pass waits for the next tick; processes without an engine tick (commandlets) reconcile
		// them at the next operation or notification. The editor preview made stale by dynamic config changes is
		// also re-applied here, once per tick.
		UE::CVarApplyMode::DynamicConfigTicker = FTSTicker::GetCoreTicker().AddTicker(TEXT("DeviceProfileDynamicConfig"), 0.0f, [](float)
		{
			TickDynamicConfigChanges();
			return true;
		});
	}
	return *DeviceProfileManagerSingleton;
}

TArray<TTuple<FName, FString>> UDeviceProfileManager::GetDPChain(const FString& DeviceProfileName, FConfigCacheIni* ConfigSystem, const TArray<FSelectedFragmentProperties>& Fragments)
{
	static FString DPSectionSuffix = *FString::Printf(TEXT(" %s"), *UDeviceProfile::StaticClass()->GetName());
	static FString FragmentSectionSuffix = *FString::Printf(TEXT(" %s"), *UDeviceProfileFragment::StaticClass()->GetName());

	// @todo fragments, before and after

	// For each device profile, starting with the selected and working our way up the BaseProfileName tree,
	FString BaseDeviceProfileName = DeviceProfileName;
	bool bReachedEndOfTree = BaseDeviceProfileName.IsEmpty();
	TArray<FString> ParentChain;
	while (bReachedEndOfTree == false)
	{
		FString CurrentSectionName = BaseDeviceProfileName + DPSectionSuffix;

		ParentChain.Add(BaseDeviceProfileName);

		// check if there is a section named for the DeviceProfile
		const bool bSectionExists = ConfigSystem->DoesSectionExist(*CurrentSectionName, GDeviceProfilesIni);
		if (bSectionExists)
		{
			// Get the next device profile name, to look for CVars in, along the tree
			FString NextBaseDeviceProfileName;
			ConfigSystem->GetString(*CurrentSectionName, TEXT("BaseProfileName"), NextBaseDeviceProfileName, GDeviceProfilesIni);
			BaseDeviceProfileName = NextBaseDeviceProfileName;
		}

		// Check if we have inevitably reached the end of the device profile tree.
		bReachedEndOfTree = !bSectionExists || BaseDeviceProfileName.IsEmpty();
	}

	TArray<TTuple<FName, FString>> DPChain;

	// now walk up the chain, and insert fragments for each level
	for (int Index = ParentChain.Num() - 1; Index >= 0; Index--)
	{
		const FString& DPName = ParentChain[Index];
		FString CurrentSectionName = DPName + DPSectionSuffix;

		// includes of this DP
		TArray<FString> PreFragmentIncludes, PostFragmentIncludes;
		ConfigSystem->GetArray(*CurrentSectionName, TEXT("FragmentIncludes"), PreFragmentIncludes, GDeviceProfilesIni);
		ConfigSystem->GetArray(*CurrentSectionName, TEXT("OverrideFragmentIncludes"), PostFragmentIncludes, GDeviceProfilesIni);

		for (const FString& PreFragmentName : PreFragmentIncludes)
		{
			DPChain.Emplace(*PreFragmentName, PreFragmentName + FragmentSectionSuffix);
		}
		DPChain.Emplace(*DPName, CurrentSectionName);
		for (const FString& PostFragmentName : PostFragmentIncludes)
		{
			DPChain.Emplace(*PostFragmentName, PostFragmentName + FragmentSectionSuffix);
		}
	}

	// Match mode 0: the last selected fragment wins.
	for (const FSelectedFragmentProperties& Fragment : Fragments)
	{
		if (Fragment.bEnabled)
		{
			DPChain.Emplace(*Fragment.Fragment, Fragment.Fragment + FragmentSectionSuffix);
		}
	}

	return DPChain;
}

TArray<TTuple<FName, FString>> UDeviceProfileManager::GetDPChain(const FString& DeviceProfileName, FConfigCacheIni* ConfigSystem)
{
	// the device's selection belongs to its active profile; any other query matches afresh, and this entry keeps nothing
	const bool bActiveProfile = ConfigSystem == GConfig && UE::CVarApplyMode::bPlatformFragmentsSelected
		&& DeviceProfileManagerSingleton != nullptr && DeviceProfileName == DeviceProfileManagerSingleton->GetActiveDeviceProfileName();
	return GetDPChain(DeviceProfileName, ConfigSystem, bActiveProfile ? PlatformFragmentsSelected : FindMatchingFragments(DeviceProfileName, ConfigSystem));
}

// The matching rules, as GetMatchedRulesArray reads them: each imported selector section's rules, then the profile's own.
static TArray<FString> ReadMatchingRules(const FString& DeviceProfileName, FConfigCacheIni* ConfigSystem)
{
	const FString Section = FString::Printf(TEXT("%s %s"), *DeviceProfileName, *UDeviceProfile::StaticClass()->GetName());
	TArray<FString> ImportedSelectors;
	ConfigSystem->GetArray(*Section, TEXT("ImportFragmentSelectors"), ImportedSelectors, GDeviceProfilesIni);
	TArray<FString> Rules;
	for (const FString& SelectorSection : ImportedSelectors)
	{
		TArray<FString> ImportedRules;
		ConfigSystem->GetArray(*SelectorSection, TEXT("MatchingRules"), ImportedRules, GDeviceProfilesIni);
		Rules.Append(MoveTemp(ImportedRules));
	}
	TArray<FString> ProfileRules;
	ConfigSystem->GetArray(*Section, TEXT("MatchingRules"), ProfileRules, GDeviceProfilesIni);
	Rules.Append(MoveTemp(ProfileRules));
	return Rules;
}

// Rule text carries case-sensitive values.
static bool AreMatchingRulesEqual(const TArray<FString>& Rules, const TArray<FString>& OtherRules)
{
	if (Rules.Num() != OtherRules.Num())
	{
		return false;
	}
	for (int32 Index = 0; Index < Rules.Num(); Index++)
	{
		if (!Rules[Index].Equals(OtherRules[Index], ESearchCase::CaseSensitive))
		{
			return false;
		}
	}
	return true;
}

TArray<FSelectedFragmentProperties> UDeviceProfileManager::GetPlatformFragmentsSelected(const FString& DeviceProfileName, FConfigCacheIni* ConfigSystem)
{
	// the selection is the active profile's; a query for another profile matches without keeping the result
	if (DeviceProfileManagerSingleton != nullptr && DeviceProfileName != DeviceProfileManagerSingleton->GetActiveDeviceProfileName())
	{
		return FindMatchingFragments(DeviceProfileName, ConfigSystem);
	}
	if (!UE::CVarApplyMode::bPlatformFragmentsSelected || UE::CVarApplyMode::bPlatformFragmentsRefreshPending)
	{
		SetMatchedPlatformFragments(DeviceProfileName, ConfigSystem, MatchPlatformFragmentsKeepingToggles(DeviceProfileName, ConfigSystem));
	}
	return PlatformFragmentsSelected;
}

TArray<FSelectedFragmentProperties> UDeviceProfileManager::MatchPlatformFragmentsKeepingToggles(const FString& DeviceProfileName, FConfigCacheIni* ConfigSystem)
{
	TArray<FSelectedFragmentProperties> Fragments = FindMatchingFragments(DeviceProfileName, ConfigSystem);
	for (FSelectedFragmentProperties& Fragment : Fragments)
	{
		if (!Fragment.Tag.IsNone())
		{
			const FSelectedFragmentProperties* Current = PlatformFragmentsSelected.FindByPredicate([&Fragment](const FSelectedFragmentProperties& Selected) { return Selected.Tag == Fragment.Tag; });
			if (Current != nullptr)
			{
				Fragment.bEnabled = Current->bEnabled;
			}
		}
	}
	return Fragments;
}

TOptional<TArray<FSelectedFragmentProperties>> UDeviceProfileManager::RematchPlatformFragments(const FString& DeviceProfileName)
{
	TOptional<TArray<FSelectedFragmentProperties>> Rematched;
	// the tagged modes build the active chain from GConfig, so its selection is matched there too
	const bool bRulesChanged = !UE::CVarApplyMode::bPlatformFragmentsSelected || UE::CVarApplyMode::bPlatformFragmentsRefreshPending
		|| !AreMatchingRulesEqual(ReadMatchingRules(DeviceProfileName, GConfig), UE::CVarApplyMode::MatchedRules);
	if (!UE::CVarApplyMode::bPlatformFragmentsExplicit && bRulesChanged)
	{
		Rematched.Emplace(MatchPlatformFragmentsKeepingToggles(DeviceProfileName, GConfig));
	}
	return Rematched;
}

void UDeviceProfileManager::RefreshPlatformFragmentsSelected()
{
	// the selection stays in place, as the toggles' source, until the next apply matches again after any config reload
	if (!UE::CVarApplyMode::bPlatformFragmentsExplicit)
	{
		UE::CVarApplyMode::bPlatformFragmentsRefreshPending = true;
	}
}

void UDeviceProfileManager::SetMatchedPlatformFragments(const FString& DeviceProfileName, FConfigCacheIni* ConfigSystem, TArray<FSelectedFragmentProperties>&& Fragments)
{
	UE::CVarApplyMode::MatchedRules = ReadMatchingRules(DeviceProfileName, ConfigSystem);
	SetPlatformFragmentsSelected(MoveTemp(Fragments), false);
}

void UDeviceProfileManager::SetPlatformFragmentsSelected(TArray<FSelectedFragmentProperties> Fragments, bool bExplicit)
{
	PlatformFragmentsSelected = MoveTemp(Fragments);
	UE::CVarApplyMode::bPlatformFragmentsSelected = true;
	UE::CVarApplyMode::bPlatformFragmentsRefreshPending = false;
	UE::CVarApplyMode::bPlatformFragmentsExplicit = bExplicit;
	UE::CVarApplyMode::PlatformFragmentsRevision++;
	FGenericCrashContext::SetEngineData(TEXT("DeviceProfile.MatchedFragmentsSorted"), FragmentPropertyArrayToFragmentString(PlatformFragmentsSelected, false, false, true));
}

void UDeviceProfileManager::ResetPlatformFragmentsSelected()
{
	SetPlatformFragmentsSelected({}, false);
	UE::CVarApplyMode::bPlatformFragmentsSelected = false;
	UE::CVarApplyMode::MatchedRules.Reset();
}

void UDeviceProfileManager::UpdateCVarsAfterDynamicConfig(const FConfigModificationTracker* ChangeTracker)
{
	// reload objects that had their configs changed
	for (const auto& SectionPair : ChangeTracker->CVars)
	{
		const FConfigModificationTracker::FCVarTracker& CVars = SectionPair.Value;
		EConsoleVariableFlags Priority = (EConsoleVariableFlags)CVars.CVarPriority;

		// now walk over the updated cvars and set them based on the priority
		for (const auto& TagPair : CVars.CVarEntriesPerBranchPerTag)
		{
			for (const auto& BranchPair : TagPair.Value)
			{
				const FConfigSection& Section = BranchPair.Value;

				for (const auto& CVarPair : Section)
				{
					FString KeyString = CVarPair.Key.ToString();

					if (KeyString.StartsWith(TEXT("sg.")))
					{
						UE::ConfigUtilities::ApplyCVarSettingsFromIni(*FString::Printf(TEXT("%s@%s"), *KeyString.Mid(3), *CVarPair.Value.GetValue()), *GScalabilityIni, Priority, false, TagPair.Key);
					}
					else
					{
						UE::ConfigUtilities::OnSetCVarFromIniEntry(TEXT("DynamicLayer"), *CVarPair.Key.ToString(), *CVarPair.Value.GetValue(), Priority, false, false, TagPair.Key);
					}
				}
			}
		}
	}

	// the config has already changed and its cvar layers are applied above; the profile reconciliation for a change
	// notified during an operation, or while another change is processed, is deferred
	if (UE::CVarApplyMode::bProfileOperationInProgress || UE::CVarApplyMode::bProcessingDynamicConfig)
	{
		for (const TPair<FName, TSet<FString>>& Branch : ChangeTracker->ModifiedSectionsPerBranch)
		{
			UE::CVarApplyMode::PendingModifiedSections.FindOrAdd(Branch.Key).Append(Branch.Value);
		}
		UE::CVarApplyMode::bDynamicConfigPending = true;
		return;
	}

	ApplyDynamicConfigChange(ChangeTracker->ModifiedSectionsPerBranch);
	ReconcilePendingDynamicConfigChanges();
}

#if WITH_DEV_AUTOMATION_TESTS
void UDeviceProfileManager::ReconcilePendingDynamicConfigChangesForTesting()
{
	TickDynamicConfigChanges();
}
#endif

void UDeviceProfileManager::BeginDestroy()
{
	// only the singleton registered for dynamic config changes; the class default object and any other instance did not
	if (this == DeviceProfileManagerSingleton)
	{
		FTSTicker::RemoveTicker(UE::CVarApplyMode::DynamicConfigTicker);
		UE::DynamicConfig::UpdateCVarsAndDeviceProfiles.Remove(UE::CVarApplyMode::DynamicConfigNotificationHandle);
		UE::CVarApplyMode::bDynamicConfigPending = false;
		UE::CVarApplyMode::PendingModifiedSections.Reset();
		UE::CVarApplyMode::bPreviewRefreshPending = false;
	}
	Super::BeginDestroy();
}

// Read the cvars from a [DeviceProfileFragment] section.
static bool GetFragmentCVars(const FString& FragmentName, const FString& CVarArrayName, TArray<FString>& FragmentCVarsINOUT, FConfigCacheIni* ConfigSystem)
{
	FString FragmentSectionName = FString::Printf(TEXT("%s %s"), *FragmentName, *UDeviceProfileFragment::StaticClass()->GetName());
	if (ConfigSystem->DoesSectionExist(*FragmentSectionName, GDeviceProfilesIni))
	{
		TArray<FString> FragmentCVars;
		ConfigSystem->GetArray(*FragmentSectionName, *CVarArrayName, FragmentCVars, GDeviceProfilesIni);
		UE_CLOGF(FragmentCVars.Num() > 0, LogInit, Log, "Including %ls from fragment: %ls", *CVarArrayName, *FragmentName);
		FragmentCVarsINOUT += FragmentCVars;
	}
	else
	{
		UE_LOGF(LogInit, Error, "Could not find device profile fragment %ls.", *FragmentName);
		return false;
	}
	return true;
}

static void AppendConfigRuleFragmentCVars(const FString& FragmentName, TArray<FString>& FragmentCVarsINOUT)
{
	static const TCHAR FragmentModePrefix[] = TEXT("DPFragment");
	static const TCHAR AppendMode[] = TEXT("DPFragmentAppendCvars");

	for (const TPair<FString, FString>& Pair : FPlatformMisc::GetConfigRuleVars())
	{
		FString Mode;
		FString Operand;
		if (!Pair.Key.StartsWith(FragmentModePrefix) || !Pair.Key.Split(TEXT(":"), &Mode, &Operand) || Operand != FragmentName)
		{
			continue;
		}

		if (Mode != AppendMode)
		{
			UE_LOGF(LogDeviceProfileManager, Warning, "ConfigRules fragment variable '%ls' has an unknown mode, ignored.", *Pair.Key);
			continue;
		}

		TArray<FString> AllowedFragments;
		GConfig->GetArray(TEXT("ConfigRulesDPFragmentAllowList"), TEXT("Allow"), AllowedFragments, GEngineIni);
		if (!AllowedFragments.Contains(FragmentName))
		{
			UE_LOGF(LogDeviceProfileManager, Warning, "ConfigRules fragment '%ls' is not in [ConfigRulesDPFragmentAllowList], ignored.", *FragmentName);
			continue;
		}

		// Shares the platform's compat cvar allow list, e.g. [AndroidCompatCVars].
		const FString CompatSection = FString(FPlatformProperties::IniPlatformName()) + TEXT("CompatCVars");
		TArray<FString> AllowedCVars;
		GConfig->GetArray(*CompatSection, TEXT("CVars"), AllowedCVars, GEngineIni);

		// Pairs are delimited with ';' so values may contain commas.
		TArray<FString> Entries;
		Pair.Value.ParseIntoArray(Entries, TEXT(";"), true);
		for (FString& Entry : Entries)
		{
			FString CVarKey;
			FString CVarValue;
			if (!Entry.Split(TEXT("="), &CVarKey, &CVarValue))
			{
				UE_LOGF(LogDeviceProfileManager, Warning, "ConfigRules fragment '%ls' entry '%ls' is not CVar=Value, ignored.", *FragmentName, *Entry);
				continue;
			}

			CVarKey.TrimStartAndEndInline();
			CVarValue.TrimStartAndEndInline();
			if (!AllowedCVars.Contains(CVarKey))
			{
				UE_LOGF(LogDeviceProfileManager, Warning, "ConfigRules fragment '%ls' cvar '%ls' is not in [%ls], ignored.", *FragmentName, *CVarKey, *CompatSection);
				continue;
			}

			UE_LOGF(LogDeviceProfileManager, Log, "Appending ConfigRules cvar to fragment %ls: [[%ls:%ls]]", *FragmentName, *CVarKey, *CVarValue);
			FragmentCVarsINOUT.Add(FString::Printf(TEXT("%s=%s"), *CVarKey, *CVarValue));
		}
	}
}

// Read the requested fragment from within the +FragmentIncludes= array of a DP. When bForAppending is set to true, we'll use OverrideFragmentIncludes instead.
static void GetCVarsFromDPFragmentIncludes(const FString& CurrentSectionName, const FString& CVarArrayName, TArray<FString>& FragmentCVarsINOUT, FConfigCacheIni* ConfigSystem, bool bForAppending, bool bAppendConfigRules)
{
	const FString FragmentIncludes = bForAppending ? TEXT("OverrideFragmentIncludes") : TEXT("FragmentIncludes");
	TArray<FString> FragmentIncludeArray;
	ConfigSystem->GetArray(*CurrentSectionName, *FragmentIncludes, FragmentIncludeArray, GDeviceProfilesIni);

	for(const FString& FragmentInclude : FragmentIncludeArray)
	{
		// Config rules may only extend a fragment that exists; appended entries win duplicate removal.
		if (GetFragmentCVars(FragmentInclude, CVarArrayName, FragmentCVarsINOUT, ConfigSystem) && bAppendConfigRules)
		{
			AppendConfigRuleFragmentCVars(FragmentInclude, FragmentCVarsINOUT);
		}
	}
}

static void ExpandScalabilityCVar(FConfigCacheIni* ConfigSystem, const FString& CVarKey, const FString CVarValue, TMap<FString, FString>& ExpandedCVars, bool bOverwriteExistingValue)
{
	// load scalability settings directly from ini instead of using scalability system, so as not to inadvertantly mess anything up
	// if the DP had sg.ViewDistanceQuality=3, we would read [ViewDistanceQuality@3]
	FString SectionName = FString::Printf(TEXT("%s@%s"), *CVarKey.Mid(3), *CVarValue);
	// walk over the scalability section and add them in, unless already done
	ConfigSystem->ForEachValueInSection(*SectionName, GScalabilityIni,
		[&ExpandedCVars, bOverwriteExistingValue](FName Key, const FString& Value)
		{
			const FString ScalabilityKey = Key.ToString();
			if (bOverwriteExistingValue || !ExpandedCVars.Contains(ScalabilityKey))
			{
				ExpandedCVars.Add(ScalabilityKey, Value);
			}
		});
}

#if ALLOW_OTHER_PLATFORM_CONFIG

// Find a DP that may be in another platform's config system - we can't call UDeviceProfileManager::Get().FindProfile() here because it may be
// too early (GIsEditor may not be set, and it will break texture LOD groups)
static FConfigCacheIni* FindDeviceProfileConfigSystem(const FString& DeviceProfileName, const TCHAR* SectionSuffix)
{
	FString SectionName = DeviceProfileName + SectionSuffix;
	if (GConfig->DoesSectionExist(*SectionName, GDeviceProfilesIni))
	{
		return GConfig;
	}

	// if GConfig didn't have it, look in other platform config systems for it. this may hitch blocking on the 
	// config systems to be loaded, but it should only happen when using another platform's DeviceProfile, which is rare
	for (auto Pair : FDataDrivenPlatformInfoRegistry::GetAllPlatformInfos())
	{
		FConfigCacheIni* PlatformSystem = FConfigCacheIni::ForPlatform(Pair.Key);
		if (PlatformSystem->DoesSectionExist(*SectionName, GDeviceProfilesIni))
		{
			return PlatformSystem;
		}
	}

	return nullptr;
}
#endif

TMap<FName, FString> UDeviceProfileManager::GatherDeviceProfileCVars(const FGatherCVarsContext& Context)
{
	const FString& DeviceProfileName = Context.GetDeviceProfileName();
	FConfigCacheIni* ConfigSystem = GConfig;
	// build up cvars into a map
	TMap<FName, FString> DeviceProfileCVars;
	TArray<FSelectedFragmentProperties> FragmentsSelected;
	TSet<FString> FragmentCVarKeys;
	TArray<FString> SelectedFragmentCVars;
	bool bSingleSectionMode = Context.Mode == EDeviceProfileMode::DPM_SetCVarsForSingleDP || Context.Mode == EDeviceProfileMode::DPM_SetCVarsForSingleFragment;
	const TCHAR* SectionSuffix = Context.Mode == EDeviceProfileMode::DPM_SetCVarsForSingleFragment ? TEXT(" DeviceProfileFragment") : TEXT(" DeviceProfile");
	// Config rules apply only to the running platform.
	const bool bApplyConfigRules = Context.Mode != EDeviceProfileMode::DPM_CacheValues && Context.Mode != EDeviceProfileMode::DPM_CacheValuesIgnoreMatchingRules;

	if (Context.ConfigSystem != nullptr)
	{
		ConfigSystem = Context.ConfigSystem;
	}
#if ALLOW_OTHER_PLATFORM_CONFIG
	else
	{
		// allow for a DP to be in another platform's config system - we can't call UDeviceProfileManager::Get().FindProfile() here because it is
		// too early (GIsEditor may not be set, and it will break texture LOD groups
		ConfigSystem = FindDeviceProfileConfigSystem(DeviceProfileName, SectionSuffix);
		if (ConfigSystem == nullptr)
		{
			return DeviceProfileCVars;
		}
	}
#endif

	EPlatformMemorySizeBucket MemBucket = FPlatformMemory::GetMemorySizeBucket();
	// if caching (for another platform), then we use the DP's PreviewMemoryBucket, instead of querying for it
	if (Context.Mode == EDeviceProfileMode::DPM_CacheValues || Context.Mode == EDeviceProfileMode::DPM_CacheValuesIgnoreMatchingRules )
	{
#if ALLOW_OTHER_PLATFORM_CONFIG
		// @todo: if GetPreviewMemorySizeBucket is not important, we can clean this up a lot
		UDeviceProfile* Profile = UDeviceProfileManager::Get().FindProfile(DeviceProfileName, true);
		MemBucket = Profile->GetPreviewMemorySizeBucket();
		if(Context.Mode == EDeviceProfileMode::DPM_CacheValues)
		{
			FragmentsSelected = FindMatchingFragments(DeviceProfileName, ConfigSystem);
		}
#else
		checkNoEntry();
#endif
	}
	// no fragments when doing single at a time
	else if (!bSingleSectionMode)
	{
		FragmentsSelected = GetPlatformFragmentsSelected(DeviceProfileName, ConfigSystem);
	}

	// Hand the matched fragments back when requested (e.g. the editor preview overlay) so the caller need not re-run the match.
	if (Context.OutSelectedFragments != nullptr)
	{
		*Context.OutSelectedFragments = FragmentsSelected;
	}


	// directly look in the .ini instead of using FindDeviceProfile - not all of the parent DPs may be in existence, but we still need to go up the chain
	// this will cache the DP names we know about
	TArray<FString> AvailableProfiles;
	ConfigSystem->GetSectionNames(GDeviceProfilesIni, AvailableProfiles);
	AvailableProfiles.Remove(TEXT("DeviceProfiles"));


	if (!bSingleSectionMode)
	{
		// Here we gather the cvars from selected fragments in reverse order
		for (int i = FragmentsSelected.Num() - 1; i >= 0; i--)
		{
			const FSelectedFragmentProperties& SelectedFragment = FragmentsSelected[i];
			if (SelectedFragment.bEnabled)
			{
				TArray<FString> FragmentCVars;
				// Config rules may only extend a fragment that exists; reverse evaluation gives appended entries precedence.
				if (GetFragmentCVars(*SelectedFragment.Fragment, TEXT("CVars"), FragmentCVars, ConfigSystem) && bApplyConfigRules)
				{
					AppendConfigRuleFragmentCVars(SelectedFragment.Fragment, FragmentCVars);
				}
				for (int j = FragmentCVars.Num() - 1; j >= 0; j--)
				{
					const FString& FragCVar = FragmentCVars[j];

					FString CVarKey, CVarValue;
					if (FragCVar.Split(TEXT("="), &CVarKey, &CVarValue))
					{
						if (!FragmentCVarKeys.Find(CVarKey))
						{
							FragmentCVarKeys.Add(CVarKey);
							SelectedFragmentCVars.Add(FragCVar);
						}
					}
				}
			}
		}
	}


	// For each device profile, starting with the selected and working our way up the BaseProfileName tree,
	FString BaseDeviceProfileName = DeviceProfileName;
	bool bReachedEndOfTree = BaseDeviceProfileName.IsEmpty();
	while (bReachedEndOfTree == false)
	{
		FString CurrentSectionName = BaseDeviceProfileName + SectionSuffix;

		// check if there is a section named for the DeviceProfile
		const bool bSectionExists = ConfigSystem->DoesSectionExist(*CurrentSectionName, GDeviceProfilesIni);
		if (bSectionExists)
		{
			// put this up in some shared code somewhere in FGenericPlatformMemory
			const TCHAR* BucketNames[] = {
				TEXT("_Largest"),
				TEXT("_Larger"),
				TEXT("_Default"),
				TEXT("_Smaller"),
				TEXT("_Smallest"),
				TEXT("_Tiniest"),
			};

			for (int Pass = 0; Pass < 2; Pass++)
			{
				// apply the current memory bucket CVars in Pass 0, regular CVars in pass 1 (anything set in Pass 0 won't be set in pass 1)
				FString ArrayName = "CVars";
				if (Pass == 0)
				{
					ArrayName += BucketNames[(int32)MemBucket];
				}

				TArray< FString > CurrentProfilesCVars, FragmentCVars, OverrideFragmentCVars;
				if (!bSingleSectionMode)
				{
					const bool bAppendConfigRules = bApplyConfigRules && Pass == 1;
					GetCVarsFromDPFragmentIncludes(*CurrentSectionName, *ArrayName, FragmentCVars, ConfigSystem, false, bAppendConfigRules);
					GetCVarsFromDPFragmentIncludes(*CurrentSectionName, *ArrayName, OverrideFragmentCVars, ConfigSystem, true, bAppendConfigRules);
				}
				ConfigSystem->GetArray(*CurrentSectionName, *ArrayName, CurrentProfilesCVars, GDeviceProfilesIni);

				if (bApplyConfigRules && Pass == 1 && Context.Mode == EDeviceProfileMode::DPM_SetCVarsForSingleFragment)
				{
					// Appended entries win duplicate removal. They take no part in the memory bucket arrays: a
					// CVars_<Bucket> entry for the same key, applied in Pass 0, keeps its value.
					AppendConfigRuleFragmentCVars(BaseDeviceProfileName, CurrentProfilesCVars);
				}

				if (FragmentCVars.Num())
				{
					// Prepend fragments to CurrentProfilesCVars, fragment cvars should be first so the DP's cvars take priority.
					Swap(CurrentProfilesCVars, FragmentCVars);
					CurrentProfilesCVars += FragmentCVars;
				}

				CurrentProfilesCVars += OverrideFragmentCVars;

				// now add the selected fragments at the end so these override the DP.
				CurrentProfilesCVars += SelectedFragmentCVars;
				SelectedFragmentCVars.Empty();

				// Iterate over the profile and make sure we do not have duplicate CVars
				{
					TMap< FString, FString > ValidCVars;
					for (TArray< FString >::TConstIterator CVarIt(CurrentProfilesCVars); CVarIt; ++CVarIt)
					{
						FString CVarKey, CVarValue;
						if ((*CVarIt).Split(TEXT("="), &CVarKey, &CVarValue))
						{
							UE_LOGF(LogDeviceProfileManager, VeryVerbose, "ValidCVars: %ls=%ls", *CVarKey, *CVarValue);
							ValidCVars.Add(CVarKey, CVarValue);
						}
					}

					// Empty the current list, and replace with the processed CVars. This removes duplicates
					CurrentProfilesCVars.Empty();

					for (TMap< FString, FString >::TConstIterator ProcessedCVarIt(ValidCVars); ProcessedCVarIt; ++ProcessedCVarIt)
					{
						UE_LOGF(LogDeviceProfileManager, VeryVerbose, "CurrentProfilesCVars: %ls=%ls", *ProcessedCVarIt.Key(), *ProcessedCVarIt.Value());
						CurrentProfilesCVars.Add(FString::Printf(TEXT("%s=%s"), *ProcessedCVarIt.Key(), *ProcessedCVarIt.Value()));
					}

				}

				// Iterate over this profiles cvars and set them if they haven't been already.
				for (TArray< FString >::TConstIterator CVarIt(CurrentProfilesCVars); CVarIt; ++CVarIt)
				{
					FString CVarKey, CVarValue;
					if ((*CVarIt).Split(TEXT("="), &CVarKey, &CVarValue))
					{
						FName CVarKeyName(*CVarKey);
						if (!DeviceProfileCVars.Find(CVarKeyName))
						{
							UE_LOGF(LogDeviceProfileManager, VeryVerbose, "DeviceProfileCVars: %ls=%ls", *CVarKey, *CVarValue);
							DeviceProfileCVars.Add(CVarKeyName, CVarValue);
						}
					}
				}
			}

			// Get the next device profile name, to look for CVars in, along the tree
			FString NextBaseDeviceProfileName;
			if (!bSingleSectionMode && ConfigSystem->GetString(*CurrentSectionName, TEXT("BaseProfileName"), NextBaseDeviceProfileName, GDeviceProfilesIni))
			{
				BaseDeviceProfileName = NextBaseDeviceProfileName;
				UE_LOGF(LogDeviceProfileManager, Verbose, "Going up to parent DeviceProfile [%ls]", *BaseDeviceProfileName);
			}
			else
			{
				BaseDeviceProfileName.Empty();
			}
		}

		// Check if we have inevitably reached the end of the device profile tree.
		bReachedEndOfTree = bSingleSectionMode || !bSectionExists || BaseDeviceProfileName.IsEmpty();
	}

	return DeviceProfileCVars;
}

TMap<FName, TSet<FString>> UDeviceProfileManager::GetAllReferencedDeviceProfileCVars(UDeviceProfile* DeviceProfile)
{
	FConfigCacheIni* ConfigSystem = GConfig;

#if ALLOW_OTHER_PLATFORM_CONFIG
	// use the DP's platform's configs, NOT the running platform
	ConfigSystem = FConfigCacheIni::ForPlatform(*DeviceProfile->DeviceType);
#endif

	const FString DeviceProfileName = DeviceProfile->GetName();
	TMap<FName, FString> DeviceProfileCVars = GatherDeviceProfileCVars({ &DeviceProfileName, EDeviceProfileMode::DPM_CacheValuesIgnoreMatchingRules, ConfigSystem });

	// gather all referenced fragments, note that this just a dumb traverse of the the matched rules so it may contain
	// fragments that a device cannot ultimately select.
	TArray<FString> AllReferencedMatchedFragments = FindAllReferencedFragmentsFromMatchedRules(DeviceProfile->GetName(), ConfigSystem);

	TMap<FName, TSet<FString>> AllCVarsAndValues;

	for (const auto& Pair : DeviceProfileCVars)
	{
		AllCVarsAndValues.FindOrAdd(Pair.Key).Add(Pair.Value);
	}

	for (const FString& Fragment : AllReferencedMatchedFragments)
	{
		TArray<FString> FragmentCVars;
		GetFragmentCVars(Fragment, TEXT("CVars"), FragmentCVars, ConfigSystem);
		for (const FString& FragCVar : FragmentCVars)
		{
			FString CVarKey, CVarValue;
			if (FragCVar.Split(TEXT("="), &CVarKey, &CVarValue))
			{
				if (CVarKey.StartsWith(TEXT("sg.")))
				{
					TMap<FString, FString> ScalabilityCVars;
					ExpandScalabilityCVar(ConfigSystem, CVarKey, CVarValue, ScalabilityCVars, true);
					for (const auto& ScalabilityPair : ScalabilityCVars)
					{
						AllCVarsAndValues.FindOrAdd(*ScalabilityPair.Key).Add(ScalabilityPair.Value);
					}
				}
				else
				{
					AllCVarsAndValues.FindOrAdd(FName(CVarKey)).Add(CVarValue);
				}
			}
		}
	}

	return AllCVarsAndValues;
}

///////////////////////////////////////////////////////////////////////////////////////
// IMPORTANT: This static func is called _very_ early, before UObjects are ready -
// do not call UDeviceProfileManager::Get() from this function, it will throw a check
///////////////////////////////////////////////////////////////////////////////////////
void UDeviceProfileManager::SetDeviceProfileCVars(const FString& DeviceProfileName)
{
	// reset some global state
	DeviceProfileScalabilityCVars.Empty();
	ConditionalLoadCVars();

	// scalability groups this apply sets, whose revealed levels it must not apply
	TSet<FName> AppliedScalabilityGroups;
	// the chain's scalability groups; their sections are applied once at the end
	TSet<FName> DeferredScalabilityGroups;

	if (CVarSetMode() > 0)
	{
		FConfigCacheIni* ConfigSystem = GConfig;
		TArray<TTuple<FName, FString>> DPChain = GetDPChain(DeviceProfileName, ConfigSystem, GetPlatformFragmentsSelected(DeviceProfileName, ConfigSystem));

		// get the cvars for every DP and Fragment in the chain up front, so the chain's scalability groups are known
		TArray<TMap<FName, FString>> ChainCVars;
		ChainCVars.Reserve(DPChain.Num());
		for (int32 ChainIndex = 0; ChainIndex < DPChain.Num(); ChainIndex++)
		{
			const FName DPName = DPChain[ChainIndex].Get<0>();
			const FString& SectionName = DPChain[ChainIndex].Get<1>();
			const bool bIsFragment = SectionName.EndsWith(UDeviceProfileFragment::StaticClass()->GetName());
			const EDeviceProfileMode GatherMode = bIsFragment ? EDeviceProfileMode::DPM_SetCVarsForSingleFragment : EDeviceProfileMode::DPM_SetCVarsForSingleDP;

			const FString DPNameString = DPName.ToString();
			const TMap<FName, FString>& DeviceProfileCVars = ChainCVars.Add_GetRef(GatherDeviceProfileCVars({ &DPNameString, GatherMode }));
			for (const TPair<FName, FString>& Pair : DeviceProfileCVars)
			{
				if (IsScalabilityGroup(Pair.Key))
				{
					DeferredScalabilityGroups.Add(Pair.Key);
				}
			}
		}

		// Apply order; the last entry to set a cvar holds the value in effect.
		UE_LOGF(LogDeviceProfileManager, Log, "Device Profile chain: %ls", *FString::JoinBy(DPChain, TEXT(", "), [](const TTuple<FName, FString>& Entry) { return Entry.Get<0>().ToString(); }));

		// now that we have the ordered chain, walk it and set cvars
		const bool bLogChanges = UE_LOG_ACTIVE(LogDeviceProfileManager, Log);
		for (int32 ChainIndex = 0; ChainIndex < DPChain.Num(); ChainIndex++)
		{
			const FName DPName = DPChain[ChainIndex].Get<0>();
			for (const TPair<FName, FString>& Pair : ChainCVars[ChainIndex])
			{
				const FString CVarKey = Pair.Key.ToString();
				const FString& CVarValue = Pair.Value;

				UE_LOGF(LogDeviceProfileManager, Log, "Setting Device Profile CVar: [[%ls:%ls]] from %ls", *CVarKey, *CVarValue, *DPName.ToString());

				// Cache any scalability related cvars so we can conveniently reapply them later as a way to reset the device defaults
				bool bIsScalabilityBucket = CVarKey.StartsWith(TEXT("sg."));
				if (bIsScalabilityBucket && CVarAllowScalabilityGroupsToChangeAtRuntime.GetValueOnGameThread() > 0)
				{
					DeviceProfileScalabilityCVars.Add(*CVarKey, *CVarValue);
				}

				// Set by scalability or DP, depending
				uint32 CVarPriority = bIsScalabilityBucket ? ECVF_SetByScalability : ECVF_SetByDeviceProfile;

				// a placeholder for a cvar not registered yet keeps set flags as its own flags, so it gets none
				const IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(*CVarKey, false);
				const bool bIsRegistered = CVar != nullptr;
				const FString OldValue = bLogChanges && bIsRegistered ? CVar->GetString() : FString();

				// Record the levels without applying their scalability sections; the final level is applied once at the end,
				// after the overrides below.
				if (bIsScalabilityBucket && bIsRegistered)
				{
					CVarPriority |= ECVF_Set_SetOnly_Unsafe;
				}

				UE::ConfigUtilities::OnSetCVarFromIniEntry(*GDeviceProfilesIni, *CVarKey, *CVarValue, CVarPriority, false, true, DPName);
				if (bLogChanges)
				{
					LogChainEntryCVarSet(DPName, CVarKey, CVar, OldValue, CVarValue);
				}
				if (!bIsRegistered)
				{
					RecordIfPlaceholder(Pair.Key);
				}
			}
		}

		// remember the chain we applied so a later dynamic config change can tell whether the chain itself changed
		ActiveDeviceProfileChain = DPChain;
		UE::CVarApplyMode::ActiveChainCVars = MoveTemp(ChainCVars);
	}
	else
	{
		// Legacy mode does not use the tagged chain; clear it so GetActiveDeviceProfileChain() stays empty in mode 0,
		// including after a runtime transition down from a tagged mode.
		ActiveDeviceProfileChain.Reset();
		UE::CVarApplyMode::ActiveChainCVars.Reset();
		UE::CVarApplyMode::UntrackedChainCVars.Reset();

		// walk over the parent chain, gathering the cvars this DP inherits and contains
		TMap<FName, FString> DeviceProfileCVars = GatherDeviceProfileCVars({ &DeviceProfileName, EDeviceProfileMode::DPM_SetCVars });

		// we should have always popped away old values by the time we get here
		check(PushedSettings.Num() == 0);

		// for each DP cvar - push the old value to restore, cache ScalabiliutyGroups, and then set the values
		for (TPair<FName, FString>& Pair : DeviceProfileCVars)
		{
			const FString CVarKey = Pair.Key.ToString();
			const FString& CVarValue = Pair.Value;

			// get the actual cvar object
			IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(*CVarKey);
			if (CVar)
			{
				// remember the previous value and priority
				FPushedCVarSetting OldSetting = FPushedCVarSetting(CVar->GetString(), CVar->GetFlags());
				PushedSettings.Add(CVarKey, OldSetting);

				// indicate we are pushing, not setting
				UE_LOGF(LogDeviceProfileManager, Log, "Pushing Device Profile CVar: [[%ls:%ls -> %ls]]", *CVarKey, *OldSetting.Value, *CVarValue);
			}
			else
			{
				UE_LOGF(LogDeviceProfileManager, Log, "Creating unregistered Device Profile CVar: [[%ls:%ls]]", *CVarKey, *Pair.Value);
			}

			// Cache any scalability related cvars so we can conveniently reapply them later as a way to reset the device defaults
			bool bIsScalabilityBucket = CVarKey.StartsWith(TEXT("sg."));
			if (bIsScalabilityBucket && CVarAllowScalabilityGroupsToChangeAtRuntime.GetValueOnGameThread() > 0)
			{
				DeviceProfileScalabilityCVars.Add(*CVarKey, *CVarValue);
			}

			// Set by scalability or DP, depending
			uint32 CVarPriority = bIsScalabilityBucket ? ECVF_SetByScalability : ECVF_SetByDeviceProfile;
			UE::ConfigUtilities::OnSetCVarFromIniEntry(*GDeviceProfilesIni, *CVarKey, *CVarValue, CVarPriority, false, true);
		}

		DeviceProfileCVars.GetKeys(AppliedScalabilityGroups);
	}

	// now allow for ovverrides in !SHIPPING
#if !UE_BUILD_SHIPPING || ENABLE_PGO_PROFILE
	// allow ConfigRules to override cvars first
	const TMap<FString, FString>& ConfigRules = FPlatformMisc::GetConfigRuleVars();
	for (const TPair<FString, FString>& Pair : ConfigRules)
	{
		FString Key = Pair.Key;
		if (Key.StartsWith("cvar_"))
		{
			FString CVarKey = Key.RightChop(5);
			FString CVarValue = Pair.Value;

			UE_LOGF(LogDeviceProfileManager, Log, "Setting ConfigRules Device Profile CVar: [[%ls:%ls]]", *CVarKey, *CVarValue);

			// set it and remember it
			UE::ConfigUtilities::OnSetCVarFromIniEntry(*GDeviceProfilesIni, *CVarKey, *CVarValue, ECVF_SetByDeviceProfile);
			RecordAppliedScalabilityGroup(CVarKey, ECVF_SetByDeviceProfile, AppliedScalabilityGroups);
		}
	}

	// pre-apply any -dpcvars= items, so that they override anything in the DPs
	// Search for all occurrences of dpcvars and dpcvar on the command line.
	static const TCHAR* DPCVarTags[]{ TEXT("DPCVars="), TEXT("DPCVar="), TEXT("ForceDPCVars=") };
	static const EConsoleVariableFlags DPCVarPri[] = { ECVF_SetByDeviceProfile, ECVF_SetByDeviceProfile, ECVF_SetByCommandline };
	static_assert(UE_ARRAY_COUNT(DPCVarTags) == UE_ARRAY_COUNT(DPCVarPri));

	for (int i = 0; i<UE_ARRAY_COUNT(DPCVarTags) ; i++)
	{
		const EConsoleVariableFlags RequestedPri = DPCVarPri[i];
		const TCHAR* Tag = DPCVarTags[i];
		const TCHAR* RequestedPriDesc = GetConsoleVariableSetByName(RequestedPri);
		FString DPCVarString;
		for (const TCHAR* Cursor = FCommandLine::Get(); (Cursor != nullptr) && FParse::Value(Cursor, Tag, DPCVarString, false, &Cursor);)
		{
			// look over a list of cvars
			TArray<FString> DPCVars;
			DPCVarString.ParseIntoArray(DPCVars, TEXT(","), true);
			for (const FString& DPCVar : DPCVars)
			{
				// split up each Key=Value pair
				FString CVarKey, CVarValue;
				if (DPCVar.Split(TEXT("="), &CVarKey, &CVarValue))
				{
					UE_LOGF(LogDeviceProfileManager, Log, "Setting CommandLine Device Profile CVar: [[%ls:%ls]]", *CVarKey, *CVarValue);

					// set it and remember it (no thanks, Ron Popeil)
					UE::ConfigUtilities::OnSetCVarFromIniEntry(*GDeviceProfilesIni, *CVarKey, *CVarValue, RequestedPri);
					RecordAppliedScalabilityGroup(CVarKey, RequestedPri, AppliedScalabilityGroups);

					// Log if the change would not applied.
					if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(*CVarKey))
					{
						const EConsoleVariableFlags ExistingPri = (EConsoleVariableFlags)(CVar->GetFlags() & ECVF_SetByMask);
						UE_CLOGF(RequestedPri < ExistingPri, LogDeviceProfileManager, Warning, "-%ls%ls=%ls requested priority is too low (%ls < %ls), value remains %ls", Tag, *CVarKey, *CVarValue, GetConsoleVariableSetByName(RequestedPri), GetConsoleVariableSetByName(ExistingPri), *CVar->GetString() );
					}
				}
			}
		}
	}
#endif // !UE_BUILD_SHIPPING || ENABLE_PGO_PROFILE

	// each group's section once, at its final level: the chain's groups, unless an override replaced the level and
	// applied its own (a set at an unchanged level applied its section too, so these apply regardless of the level
	// before); then the revealed levels of groups nothing set, including groups a tagged mode unset before a runtime
	// transition to legacy mode
	for (const FName& GroupName : DeferredScalabilityGroups)
	{
		IConsoleVariable* GroupCVar = IConsoleManager::Get().FindConsoleVariable(*GroupName.ToString(), false);
		if (GroupCVar != nullptr && !AppliedScalabilityGroups.Contains(GroupName))
		{
			GroupCVar->OnChangedDelegate().Broadcast(GroupCVar);
		}
	}
	AppliedScalabilityGroups.Append(DeferredScalabilityGroups);
	ApplyRevealedScalabilityLevels(AppliedScalabilityGroups);
}

/**
* Set the cvar state to PushedSettings.
*/
static void RestorePushedState(TMap<FString, FPushedCVarSetting>& PushedSettings)
{
	if (CVarSetMode() > 0)
	{
		UnsetActiveDeviceProfileChainTags();
	}
	else
	{
		// restore pushed settings
		for (TMap<FString, FPushedCVarSetting>::TIterator It(PushedSettings); It; ++It)
		{
			IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(*It.Key());
			if (CVar)
			{
				const FPushedCVarSetting& Setting = It.Value();

				// Check if the priority has increased since we pushed it and is now higher than SetByDeviceProfile
				EConsoleVariableFlags CurrentPriority = EConsoleVariableFlags(int32(CVar->GetFlags()) & (int32)ECVF_SetByMask);
				if (CurrentPriority > ECVF_SetByDeviceProfile && CurrentPriority > Setting.SetBy )
				{
					UE_LOGF(LogDeviceProfileManager, Warning, "Popping Device Profile CVar skipped because priority has been overridden to higher than ECVF_SetByDeviceProfile since the last push [[%ls:%ls]]", *It.Key(), *Setting.Value);
				}
				else
				{
					// restore it!
					CVar->SetWithCurrentPriority(*Setting.Value);
					UE_LOGF(LogDeviceProfileManager, Log, "Popping Device Profile CVar: [[%ls:%ls]]", *It.Key(), *Setting.Value);
				}

			}
		}

		PushedSettings.Reset();
	}
}

void UDeviceProfileManager::HandleApplyModeChanged(IConsoleVariable* Variable)
{
	// Device profile cvar application must run on the game thread.
	if (!IsInGameThread())
	{
		UE_LOGF(LogDeviceProfileManager, Warning, "dp.CVarApplyMode change ignored - only supported on the game thread.");
		return;
	}

	// Resolve the initial mode if this is the first time we've seen it - there is nothing applied yet to transition.
	UE::CVarApplyMode::ResolveIfNeeded();

	const int32 NewMode = Variable->GetInt();
	if (NewMode == UE::CVarApplyMode::ResolvedMode)
	{
		return;
	}

	// A -DPApplyMode= commandline override locks the mode for the session.
	if (UE::CVarApplyMode::bForcedByCommandline)
	{
		UE_LOGF(LogDeviceProfileManager, Warning, "dp.CVarApplyMode change to %d ignored - overridden by -DPApplyMode on the commandline.", NewMode);
		return;
	}

	// Never transition mid-apply (a DeviceProfile or -dpcvars setting this), which would reentrantly tear down and
	// rebuild the cvar state.
	if (UE::CVarApplyMode::bProfileOperationInProgress)
	{
		UE_LOGF(LogDeviceProfileManager, Warning, "dp.CVarApplyMode change to %d ignored - cannot change during device profile application.", NewMode);
		RevertRejectedRequest(Variable, FString::FromInt(UE::CVarApplyMode::ResolvedMode));
		return;
	}

	// Before any profile has been applied there is nothing to transition; just record the new mode.
	if (DeviceProfileManagerSingleton == nullptr)
	{
		UE::CVarApplyMode::ResolvedMode = NewMode;
		return;
	}

	// Safe transition: tear the active profile's cvars down under the OUTGOING mode, switch, then re-apply under the
	// INCOMING mode. RestorePushedState returns the cvars to their pre-profile state (using the still-current mode),
	// so the re-apply starts clean and the two modes' bookkeeping never mixes.
	UE_LOGF(LogDeviceProfileManager, Log, "dp.CVarApplyMode transitioning %d -> %d; re-applying active device profile.", UE::CVarApplyMode::ResolvedMode, NewMode);
	FProfileOperationScope Scope;
	RestorePushedState(PushedSettings);
	// RestorePushedState under the outgoing mode returns cvars to their pre-profile state: for mode 0 it also empties
	// PushedSettings; for the tagged modes (>0) PushedSettings holds no live state. Either way, clear it so the
	// incoming apply starts from a clean slate (mode 0's SetDeviceProfileCVars asserts PushedSettings is empty).
	PushedSettings.Reset();
	UE::CVarApplyMode::ResolvedMode = NewMode;
	InitializeCVarsForActiveDeviceProfileInternal(false, false, false);
}

const FSelectedFragmentProperties* UDeviceProfileManager::GetActiveDeviceProfileFragmentByTag(FName& FragmentTag) const
{
	for (const FSelectedFragmentProperties& SelectedFragment : PlatformFragmentsSelected)
	{
		if (SelectedFragment.Tag == FragmentTag)
		{
			return &SelectedFragment;
		}
	}
	return nullptr;
}

// enable/disable a tagged fragment.
void UDeviceProfileManager::ChangeTaggedFragmentState(FName FragmentTag, bool bNewState)
{
	if (RejectNestedProfileOperation(TEXT("ChangeTaggedFragmentState")))
	{
		return;
	}
	FProfileOperationScope Scope;

	for (FSelectedFragmentProperties& Fragment : PlatformFragmentsSelected)
	{
		if (Fragment.Tag == FragmentTag)
		{
			if (bNewState != Fragment.bEnabled)
			{
				UE_LOGF(LogInit, Log, "ChangeTaggedFragmentState: %ls=%d", *FragmentTag.ToString(), bNewState);
				// unset entire DP's cvar state.
				RestorePushedState(PushedSettings);
				// set the new state and reapply all fragments.
				Fragment.bEnabled = bNewState;
				UE::CVarApplyMode::PlatformFragmentsRevision++;
				SetDeviceProfileCVars(GetActiveDeviceProfileName());
			}
			break;
		}
	}
}

void UDeviceProfileManager::InitializeCVarsForActiveDeviceProfile(bool bPushSettings, bool bIsDeviceProfilePreview, bool bForceReload)
{
	if (RejectNestedProfileOperation(TEXT("InitializeCVarsForActiveDeviceProfile")))
	{
		return;
	}
	FProfileOperationScope Scope;
	InitializeCVarsForActiveDeviceProfileInternal(bPushSettings, bIsDeviceProfilePreview, bForceReload);
}

void UDeviceProfileManager::InitializeCVarsForActiveDeviceProfileInternal(bool bPushSettings, bool bIsDeviceProfilePreview, bool bForceReload)
{
	FString ActiveProfileName;

	if (DeviceProfileManagerSingleton)
	{
		ActiveProfileName = DeviceProfileManagerSingleton->ActiveDeviceProfile->GetName();
		//Ensure we've loaded the device profiles for the active platform.
		//This can be needed when overriding the device profile.
		FConfigContext Context = FConfigContext::ReadIntoGConfig();
		Context.bForceReload = bForceReload;
		Context.Load(TEXT("DeviceProfiles"), GDeviceProfilesIni);
	}
	else
	{
		ActiveProfileName = GetPlatformDeviceProfileName();
	}

	UE_LOGF(LogInit, Log, "Selected Device Profile: [%ls]", *ActiveProfileName);

	SetDeviceProfileCVars(ActiveProfileName);
}


bool UDeviceProfileManager::DoActiveProfilesReference(const TSet<FString>& DeviceProfilesToQuery)
{
	TArray< FString > AvailableProfiles;
	GConfig->GetSectionNames(GDeviceProfilesIni, AvailableProfiles);

	auto DoesProfileReference = [&AvailableProfiles, GDeviceProfilesIni = GDeviceProfilesIni](const FString& SearchProfile, const TSet<FString>& InDeviceProfilesToQuery)
	{
		// For each device profile, starting with the selected and working our way up the BaseProfileName tree,
		FString BaseDeviceProfileName = SearchProfile;
		bool bReachedEndOfTree = BaseDeviceProfileName.IsEmpty();
		while (bReachedEndOfTree == false)
		{
			FString CurrentSectionName = FString::Printf(TEXT("%s %s"), *BaseDeviceProfileName, *UDeviceProfile::StaticClass()->GetName());
			bool bProfileExists = AvailableProfiles.Contains(CurrentSectionName);
			if (bProfileExists)
			{
				if (InDeviceProfilesToQuery.Contains(BaseDeviceProfileName))
				{
					return true;
				}

				// Get the next device profile name
				FString NextBaseDeviceProfileName;
				if (GConfig->GetString(*CurrentSectionName, TEXT("BaseProfileName"), NextBaseDeviceProfileName, GDeviceProfilesIni))
				{
					BaseDeviceProfileName = NextBaseDeviceProfileName;
				}
				else
				{
					BaseDeviceProfileName.Empty();
				}
			}
			bReachedEndOfTree = !bProfileExists || BaseDeviceProfileName.IsEmpty();
		}
		return false;
	};

	bool bDoActiveProfilesReferenceQuerySet = DoesProfileReference(DeviceProfileManagerSingleton->GetActiveProfile()->GetName(), DeviceProfilesToQuery);
	if (!bDoActiveProfilesReferenceQuerySet && DeviceProfileManagerSingleton->BaseDeviceProfile != nullptr)
	{
		bDoActiveProfilesReferenceQuerySet = DoesProfileReference(DeviceProfileManagerSingleton->BaseDeviceProfile->GetName(), DeviceProfilesToQuery);
	}
	return bDoActiveProfilesReferenceQuerySet;
}

void UDeviceProfileManager::ReapplyDeviceProfile(bool bForceReload, TSet<FString>* ModifiedCVars)
{
	if (RejectNestedProfileOperation(TEXT("ReapplyDeviceProfile")))
	{
		return;
	}

	// listeners may change the override or base profile, so the apply reads them afterwards; a reapply they request,
	// or one nested in the operation (including any the sinks of a nested reconcile request), is covered by this
	// notification; one the sinks or the post-reapply listeners below request is not
	const bool bNotify = !UE::CVarApplyMode::bReapplyListenersNotified;
	bool bCallSinks = false;
	{
		TGuardValue<bool> NotifiedGuard(UE::CVarApplyMode::bReapplyListenersNotified, true);
		if (bNotify)
		{
			PreReapplyDeviceProfilesDelegate.Broadcast();
		}
		FProfileOperationScope Scope;
		UDeviceProfile* OverrideProfile = DeviceProfileManagerSingleton->BaseDeviceProfile ? DeviceProfileManagerSingleton->GetActiveProfile() : nullptr;
		UDeviceProfile* BaseProfile = DeviceProfileManagerSingleton->BaseDeviceProfile ? DeviceProfileManagerSingleton->BaseDeviceProfile : DeviceProfileManagerSingleton->GetActiveProfile();

		UE_LOGF(LogDeviceProfileManager, Log, "ReapplyDeviceProfile applying profile: [%ls]", *BaseProfile->GetName());

		if (ModifiedCVars != nullptr)
		{
			// make sure any modified cvar is in the pushed state because we are going to set cvars without Popping first
			if (OverrideProfile)
			{
				for (const FString& CVarName : *ModifiedCVars)
				{
					if (!PushedSettings.Contains(CVarName))
					{
						IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(*CVarName);
						if (CVar)
						{
							FPushedCVarSetting OldSetting = FPushedCVarSetting(CVar->GetString(), CVar->GetFlags());
							PushedSettings.Add(CVarName, OldSetting);
						}
					}
				}

				SetDeviceProfileCVars(DeviceProfileManagerSingleton->GetActiveProfile()->GetName());
			}
		}
		else if (OverrideProfile)
		{
			UE_LOGF(LogDeviceProfileManager, Log, "ReapplyDeviceProfile applying override profile: [%ls]", *OverrideProfile->GetName());

			// reapply the override, keeping its fragment selection
			SetOverrideDeviceProfileInternal(OverrideProfile, {}, true);
			bCallSinks = true;
		}
		else
		{
			// the apply matches the fragments again, after the reload, keeping the tagged ones' toggles
			RefreshPlatformFragmentsSelected();

			// restore to the pre-DP cvar state:
			RestorePushedState(PushedSettings);

			// Apply the active DP.
			InitializeCVarsForActiveDeviceProfileInternal(false, false, bForceReload);
			bCallSinks = true;
		}
	}
	if (bCallSinks)
	{
		IConsoleManager::Get().CallAllConsoleVariableSinks();
	}
	if (bNotify)
	{
		PostReapplyDeviceProfilesDelegate.Broadcast();
	}
}


static void TestProfileForCircularReferences(const FString& ProfileName, const FString& ParentName, const FConfigFile &PlatformConfigFile)
{
	TArray<FString> ProfileDependencies;
	ProfileDependencies.Add(ProfileName);
	FString CurrentParent = ParentName;
	while (!CurrentParent.IsEmpty())
	{
		if (ProfileDependencies.FindByPredicate([CurrentParent](const FString& InName) { return InName.Equals(CurrentParent); }))
		{
			UE_LOGF(LogDeviceProfileManager, Fatal, "Device Profile %ls has a circular dependency on %ls", *ProfileName, *CurrentParent);
		}
		else
		{
			ProfileDependencies.Add(CurrentParent);
			const FString SectionName = FString::Printf(TEXT("%s %s"), *CurrentParent, *UDeviceProfile::StaticClass()->GetName());
			CurrentParent.Reset();
			PlatformConfigFile.GetString(*SectionName, TEXT("BaseProfileName"), CurrentParent);
		}
	}
}

UDeviceProfile* UDeviceProfileManager::CreateProfile(const FString& ProfileName, const FString& ProfileType, const FString& InSpecifyParentName, const TCHAR* ConfigPlatform)
{
	UDeviceProfile* DeviceProfile = FindObject<UDeviceProfile>( GetTransientPackage(), *ProfileName );
	if (DeviceProfile == NULL)
	{
		// set the config platform if it's confidential - so that we will save to platform specific DP.ini, instead of DefaultDP.ini
		bool bNeedSaveToPlatformConfig = ConfigPlatform != nullptr && FDataDrivenPlatformInfoRegistry::GetPlatformInfo(FName(ConfigPlatform)).bIsConfidential;

		// use ConfigPlatform ini hierarchy to look in for the parent profile
		// @todo config: we could likely cache local ini files to speed this up,
		// along with the ones we load in LoadConfig
		// NOTE: This happens at runtime, so maybe only do this if !RequiresCookedData()?
		const FConfigFile* PlatformConfigFile = nullptr;
		FConfigFile LocalConfigFile;
		if (FPlatformProperties::RequiresCookedData())
		{
			PlatformConfigFile = GConfig->Find(GDeviceProfilesIni);
		}
		else
		{
			PlatformConfigFile = FConfigCacheIni::FindOrLoadPlatformConfig(LocalConfigFile, TEXT("DeviceProfiles"), ConfigPlatform);
		}
#if !UE_BUILD_SHIPPING
		if (!PlatformConfigFile->Contains(ProfileName) && !PlatformConfigFile->Contains(ProfileName + " DeviceProfile"))
		{
			// Display and not Error to allow tests to create profiles without failing
			UE_LOGF(LogDeviceProfileManager, Display, "Deviceprofile %ls not found.", *ProfileName);
		}
#endif

		// Build Parent objects first. Important for setup
		FString ParentName = InSpecifyParentName;
		if (ParentName.Len() == 0)
		{
			const FString SectionName = FString::Printf(TEXT("%s %s"), *ProfileName, *UDeviceProfile::StaticClass()->GetName());
			PlatformConfigFile->GetString(*SectionName, TEXT("BaseProfileName"), ParentName);
		}

		UDeviceProfile* ParentObject = nullptr;
		// Recursively build the parent tree
		if (ParentName.Len() > 0 && ParentName != ProfileName)
		{
			ParentObject = FindObject<UDeviceProfile>(GetTransientPackage(), *ParentName);
			if (ParentObject == nullptr)
			{
				TestProfileForCircularReferences(ProfileName, ParentName, *PlatformConfigFile);
				ParentObject = CreateProfile(ParentName, ProfileType, TEXT(""), ConfigPlatform);
			}
		}

		// Create the profile after it's parents have been created.
		DeviceProfile = NewObject<UDeviceProfile>(GetTransientPackage(), *ProfileName);
		if (ConfigPlatform != nullptr)
		{
			// if the config needs to come from a platform, set it now, then reload the config
			DeviceProfile->ConfigPlatform = ConfigPlatform;
			DeviceProfile->LoadConfig();
			
			// when we don't need to save to PlatformDP.ini, we want to save to Project/Config/DefaultDP.ini, otherwise
			// we want to save to Project/Platforms/Plat/Config/PlatDP.ini, so we keep the COnfigPlatform
			// around for saving, so it will route to the correct .ini file to save (once it's loaded, the function
			// UDeviceProfile::GetConfigOverridePlatform() is only needed when saving)
			if (!bNeedSaveToPlatformConfig)
			{
				DeviceProfile->ConfigPlatform = TEXT("");
			}
		}

		// make sure the DP has all the LODGroups it needs
		DeviceProfile->ValidateProfile();

		// if the config didn't specify a DeviceType, use the passed in one
		if (DeviceProfile->DeviceType.IsEmpty())
		{
			DeviceProfile->DeviceType = ProfileType;
		}

		// final fixups
		DeviceProfile->BaseProfileName = DeviceProfile->BaseProfileName.Len() > 0 ? DeviceProfile->BaseProfileName : ParentName;
		DeviceProfile->Parent = ParentObject;
		// the DP manager can be marked as Disregard for GC, so what it points to needs to be in the Root set
		DeviceProfile->AddToRoot();

		// Add the new profile to the accessible device profile list
		Profiles.Add( DeviceProfile );

		// Inform any listeners that the device list has changed
		ManagerUpdatedDelegate.Broadcast(); 
	}

	return DeviceProfile;
}

bool UDeviceProfileManager::HasLoadableProfileName(const FString& ProfileName, FName OptionalPlatformName)
{
	UDeviceProfile* DeviceProfile = FindObject<UDeviceProfile>(GetTransientPackage(), *ProfileName);
	if (DeviceProfile != nullptr)
	{
		return true;
	}

	FConfigCacheIni* ConfigSystem = GConfig;

	if (OptionalPlatformName != NAME_None)
	{
#if ALLOW_OTHER_PLATFORM_CONFIG
		ConfigSystem = FConfigCacheIni::ForPlatform(OptionalPlatformName);
#else

		checkf(OptionalPlatformName == FName(FPlatformProperties::IniPlatformName()), 
			TEXT("UDeviceProfileManager::HasLoadableProfileName - This platform cannot load configurations for other platforms."));
#endif
	}

	// use ConfigPlatform ini hierarchy to look in for the parent profile
	// @todo config: we could likely cache local ini files to speed this up,
	// along with the ones we load in LoadConfig
	// NOTE: This happens at runtime, so maybe only do this if !RequiresCookedData()?
	FConfigFile* PlatformConfigFile = GConfig->Find(GDeviceProfilesIni);
	const FString SectionName = FString::Printf(TEXT("%s %s"), *ProfileName, *UDeviceProfile::StaticClass()->GetName());
	return PlatformConfigFile->Contains(SectionName);
}

TArray<FString> UDeviceProfileManager::GetLoadableProfileNames(FName OptionalPlatformName) const
{
	FConfigCacheIni* ConfigSystem = GConfig;

	if (OptionalPlatformName != NAME_None)
	{
#if ALLOW_OTHER_PLATFORM_CONFIG
		ConfigSystem = FConfigCacheIni::ForPlatform(OptionalPlatformName);
#else

		checkf(OptionalPlatformName == FName(FPlatformProperties::IniPlatformName()), 
			TEXT("UDeviceProfileManager::GetLoadableProfileNames - This platform cannot load configurations for other platforms."));
#endif
	}

	TArray<FString> Results;
	FConfigFile* PlatformConfigFile = GConfig->Find(GDeviceProfilesIni);
	for (const TTuple<FString, FConfigSection>& Entry : AsConst(*PlatformConfigFile))
	{
		FString ProfileName;
		FString ProfileClass;

		if (Entry.Key.Split(" ", &ProfileName, &ProfileClass) && ProfileClass == *UDeviceProfile::StaticClass()->GetName())
		{
			Results.Add(ProfileName);
		}
	}

	return Results;
}


void UDeviceProfileManager::DeleteProfile( UDeviceProfile* Profile )
{
	Profiles.Remove( Profile );
}


UDeviceProfile* UDeviceProfileManager::FindProfile(const FString& ProfileName, bool bCreateProfileOnFail, FName OptionalPlatformName)
{
	UDeviceProfile* FoundProfile = nullptr;

	for( int32 Idx = 0; Idx < Profiles.Num(); Idx++ )
	{
		UDeviceProfile* CurrentDevice = CastChecked<UDeviceProfile>( Profiles[Idx] );
		if( CurrentDevice->GetFName() == *ProfileName )
		{
			FoundProfile = CurrentDevice;
			break;
		}
	}

	if ( bCreateProfileOnFail && FoundProfile == nullptr )
	{
		FString PlatformName = (OptionalPlatformName != NAME_None) ? OptionalPlatformName.ToString() : FString(FPlatformProperties::IniPlatformName());
		FoundProfile = CreateProfile(ProfileName, PlatformName);
	}
	return FoundProfile;
}


FOnDeviceProfileManagerUpdated& UDeviceProfileManager::OnManagerUpdated()
{
	return ManagerUpdatedDelegate;
}


FOnActiveDeviceProfileChanged& UDeviceProfileManager::OnActiveDeviceProfileChanged()
{
	return ActiveDeviceProfileChangedDelegate;
}

FWillReapplyDeviceProfiles& UDeviceProfileManager::WillReapplyDeviceProfiles()
{
	return PreReapplyDeviceProfilesDelegate;
}

FOnReapplyDeviceProfiles& UDeviceProfileManager::OnReapplyDeviceProfiles()
{
	return PostReapplyDeviceProfilesDelegate;
}

void UDeviceProfileManager::GetProfileConfigFiles(OUT TArray<FString>& OutConfigFiles)
{
	TSet<FString> SetOfPaths;

	// Make sure generic platform is first
	const FString RelativeConfigFilePath = FString::Printf(TEXT("%sDefault%ss.ini"), *FPaths::SourceConfigDir(), *UDeviceProfile::StaticClass()->GetName());
	SetOfPaths.Add(RelativeConfigFilePath);

	for (int32 DeviceProfileIndex = 0; DeviceProfileIndex < Profiles.Num(); ++DeviceProfileIndex)
	{
		UDeviceProfile* CurrentProfile = CastChecked<UDeviceProfile>(Profiles[DeviceProfileIndex]);
		SetOfPaths.Add(CurrentProfile->GetDefaultConfigFilename());
	}
	
	OutConfigFiles = SetOfPaths.Array();
}

void UDeviceProfileManager::LoadProfiles()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UDeviceProfileManager::LoadProfiles);

	if( !HasAnyFlags( RF_ClassDefaultObject ) )
	{
		UE::ConfigAccessTracking::FIgnoreScope IgnoreConfigAccessTracking = UE::ConfigAccessTracking::FIgnoreScope();

		TMap<FString, FString> DeviceProfileToPlatformConfigMap;
		DeviceProfileToPlatformConfigMap.Add(TEXT("GlobalDefaults,None"), FPlatformProperties::IniPlatformName());
		
#if ALLOW_OTHER_PLATFORM_CONFIG
		TArray<FName> PlatformsToLoad = FDataDrivenPlatformInfoRegistry::GetSortedPlatformNames(EPlatformInfoType::TruePlatformsOnly);

		// go over all the platforms we find, starting with the current platform
		for (int32 PlatformIndex = 0; PlatformIndex <= PlatformsToLoad.Num(); PlatformIndex++)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(UDeviceProfileManager::FindOrLoadPlatformConfig);

			// which platform's set of ini files should we load from?
			FString ConfigLoadPlatform = PlatformIndex == 0 ? FString(FPlatformProperties::IniPlatformName()) : PlatformsToLoad[PlatformIndex - 1].ToString();

			// load the DP.ini files (from current platform and then by the extra confidential platforms)
			FConfigFile LocalPlatformConfigFile;
			const FConfigFile* PlatformConfigFile = FConfigCacheIni::FindOrLoadPlatformConfig(LocalPlatformConfigFile, TEXT("DeviceProfiles"), *ConfigLoadPlatform);

			// load all of the DeviceProfiles
			TArray<FString> ProfileDescriptions;
			PlatformConfigFile->GetArray(TEXT("DeviceProfiles"), TEXT("DeviceProfileNameAndTypes"), ProfileDescriptions);

			// add them to our collection of profiles by platform
			for (const FString& Desc : ProfileDescriptions)
			{
				if (!DeviceProfileToPlatformConfigMap.Contains(Desc))
				{
					DeviceProfileToPlatformConfigMap.Add(Desc, ConfigLoadPlatform);
				}
			}
		}
#endif
		
		// now that we have gathered all the unique DPs, load them from the proper platform hierarchy
		for (auto It = DeviceProfileToPlatformConfigMap.CreateIterator(); It; ++It)
		{
			// the value of the map is in the format Name,DeviceType (DeviceType is usually platform)
			FString Name, DeviceType;
			It.Key().Split(TEXT(","), &Name, &DeviceType);

			if (FindObject<UDeviceProfile>(GetTransientPackage(), *Name) == NULL)
			{
				CreateProfile(Name, DeviceType, TEXT(""), *It.Value());
			}
		}

#if WITH_EDITOR
		if (!FPlatformProperties::RequiresCookedData())
		{
			// Register Texture LOD settings with each Target Platform
#if WITH_ENGINE
			const TArray<ITargetPlatform*>& TargetPlatforms = GetTargetPlatformManagerRef().GetTargetPlatforms();
#else // A program may have no target platforms
			ITargetPlatformManagerModule* TargetPlatformManager = GetTargetPlatformManager();
			const TArray<ITargetPlatform*> TargetPlatforms = TargetPlatformManager ? TargetPlatformManager->GetTargetPlatforms() : TArray<ITargetPlatform*>();
#endif
			for (int32 PlatformIndex = 0; PlatformIndex < TargetPlatforms.Num(); ++PlatformIndex)
			{
				ITargetPlatform* Platform = TargetPlatforms[PlatformIndex];

				// Set TextureLODSettings
				UDeviceProfile * DP = FindProfile(Platform->CookingDeviceProfileName(), false);
				checkf(DP, TEXT("No Device Profile found for %s"), *Platform->CookingDeviceProfileName());

#if ALLOW_OTHER_PLATFORM_CONFIG
				// disable redirect if we are using this for cooking.
				DP->SetPreviewTextureGroupRedirect(nullptr);
#endif

				const UTextureLODSettings* TextureLODSettingsObj = DP->GetTextureLODSettings();

#if WITH_ENGINE
				Platform->RegisterTextureLODSettings(TextureLODSettingsObj);
#else
				GTargetPlatformLODSettings.Add(Platform, TextureLODSettingsObj);
#endif
			}
#if !WITH_ENGINE // A target platform wraps a settings object that is also asked directly
			if (TargetPlatformManager)
			{
				for (ITargetPlatformControls* Controls : TargetPlatformManager->GetTargetPlatformControls())
				{
					if (const UDeviceProfile* DP = FindProfile(Controls->CookingDeviceProfileName(), false))
					{
						GTargetPlatformLODSettings.Add(Controls->GetTargetPlatformSettings(), DP->GetTextureLODSettings());
					}
				}
			}
#endif

			// Make backup copies to allow proper saving from the the interactive profile editor
			if (GIsEditor && !IsRunningCommandlet())
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(CreateBackupProfiles);
				BackupProfiles.Reset();
				for (UDeviceProfile* DeviceProfile : Profiles)
				{
					FString DuplicateName = DeviceProfile->GetName() + BackupSuffix;
					UDeviceProfile* BackupProfile = DuplicateObject<UDeviceProfile>(DeviceProfile, DeviceProfile->GetOuter(), FName(*DuplicateName));
					BackupProfiles.Add(BackupProfile);
				}
			}
		}
#endif

		ManagerUpdatedDelegate.Broadcast();
	}
}


void UDeviceProfileManager::SaveProfiles(bool bSaveToDefaults)
{
	if( !HasAnyFlags( RF_ClassDefaultObject ) )
	{
		if(bSaveToDefaults)
		{
			for (int32 DeviceProfileIndex = 0; DeviceProfileIndex < Profiles.Num(); ++DeviceProfileIndex)
			{
				UDeviceProfile* CurrentProfile = CastChecked<UDeviceProfile>(Profiles[DeviceProfileIndex]);
				FString BackupName = CurrentProfile->GetName() + BackupSuffix;
				UDeviceProfile* BackupProfile = FindObject<UDeviceProfile>(GetTransientPackage(), *BackupName);

				// Don't save if it hasn't changed
				if (!AreProfilesTheSame(CurrentProfile, BackupProfile))
				{
					// Strip out runtime inherited texture groups before save
					UDeviceProfile* ParentProfile = CurrentProfile->GetParentProfile(true);
					if (ParentProfile && CurrentProfile->TextureLODGroups.Num() == ParentProfile->TextureLODGroups.Num())
					{
						// Remove any that are the same, these are saved as a keyed array so the rest will inherit
						for (int32 i = CurrentProfile->TextureLODGroups.Num() - 1; i >= 0; i--)
						{
							if (CurrentProfile->TextureLODGroups[i] == ParentProfile->TextureLODGroups[i])
							{
								CurrentProfile->TextureLODGroups.RemoveAt(i);
							}
						}
					}
					
					CurrentProfile->TryUpdateDefaultConfigFile();

					// Recreate texture groups
					CurrentProfile->ValidateProfile();
				}
			}
		}
		else
		{
			// We do not want to save local changes to profiles as this is not how any other editor works and it confuses the user
			// For changes to save you need to hit the save to defaults button in the device profile editor
		}

		ManagerUpdatedDelegate.Broadcast();
	}
}

#if ALLOW_OTHER_PLATFORM_CONFIG
void UDeviceProfileManager::SetPreviewDeviceProfile(UDeviceProfile* DeviceProfile, FName PreviewModeTag, TArray<FSelectedFragmentProperties>* OutSelectedFragments)
{
	if (RejectNestedProfileOperation(TEXT("SetPreviewDeviceProfile")))
	{
		return;
	}
	{
		FProfileOperationScope Scope;
		SetPreviewDeviceProfileInternal(DeviceProfile, PreviewModeTag, OutSelectedFragments);
	}
	NotifyPreviewDeviceProfileChanged();
}

void UDeviceProfileManager::SetPreviewDeviceProfileInternal(UDeviceProfile* DeviceProfile, FName PreviewModeTag, TArray<FSelectedFragmentProperties>* OutSelectedFragments)
{
	if (PreviewModeTag == NAME_None)
	{
		PreviewModeTag = "UnknownPreviewMode";
	}

	UE_LOGF(LogDeviceProfileManager, Log, "SetPreviewDeviceProfile Start : %ls %ls", *(DeviceProfile->GetName()), *(PreviewModeTag.ToString()) );

	RestorePreviewDeviceProfileInternal(PreviewModeTag);

	PreviewDeviceProfile = DeviceProfile;
	ActivePreviewModeTag = PreviewModeTag;

	ActiveDeviceProfile->SetPreviewTextureGroupRedirect(PreviewDeviceProfile);

#if WITH_EDITOR
	{
		ITargetPlatformManagerModule* TPM = GetTargetPlatformManager();
		ITargetPlatform* TargetPlatform = TPM->GetRunningTargetPlatform();

		UDeviceProfile * CDP = UDeviceProfileManager::Get().FindProfile(
			TargetPlatform->CookingDeviceProfileName());

		// usually Active == CDP
		// but if not then they must be kept in sync
		if ( CDP != ActiveDeviceProfile )
		{
			CDP->SetPreviewTextureGroupRedirect(PreviewDeviceProfile);
		}
	}
#endif

	// walk over all cvars and apply them
	IConsoleManager::Get().PreviewPlatformCVars(*DeviceProfile->DeviceType, DeviceProfile->GetName(), PreviewModeTag);

	// Gathering the cvars the device profile inherits and contains. Use the previewed platform's config
	const FString DeviceProfileName = DeviceProfile->GetName();
	TMap<FName, FString> DeviceProfileCVars = GatherDeviceProfileCVars({ &DeviceProfileName, EDeviceProfileMode::DPM_CacheValues, FConfigCacheIni::ForPlatform(FName(*DeviceProfile->DeviceType)), OutSelectedFragments });
	for (TPair<FName, FString>& Pair : DeviceProfileCVars)
	{
		FString CVarKey = Pair.Key.ToString();
		const FString& CVarValue = Pair.Value;
		// Cache any scalability related cvars so that the active profile scalability group can be overriden
		const bool bIsScalabilityBucket = CVarKey.StartsWith(TEXT("sg."));
		if (bIsScalabilityBucket && CVarAllowScalabilityGroupsToChangeAtRuntime.GetValueOnGameThread() > 0)
		{
			PreviewDeviceProfileScalabilityCVars.Add(*CVarKey, *CVarValue);
		}
	}

	UE_LOGF(LogDeviceProfileManager, Log, "SetPreviewDeviceProfile End : %ls %ls", *(DeviceProfile->GetName()), *(PreviewModeTag.ToString()) );
}

void UDeviceProfileManager::RestorePreviewDeviceProfile(FName PreviewModeTag)
{
	if (RejectNestedProfileOperation(TEXT("RestorePreviewDeviceProfile")))
	{
		return;
	}
	{
		FProfileOperationScope Scope;
		RestorePreviewDeviceProfileInternal(PreviewModeTag);
	}
	NotifyPreviewDeviceProfileChanged();
}

void UDeviceProfileManager::RestorePreviewDeviceProfileInternal(FName PreviewModeTag)
{
	if (PreviewModeTag == NAME_None)
	{
		PreviewModeTag = "UnknownPreviewMode";
	}

	PreviewDeviceProfile = nullptr;
	ActivePreviewModeTag = NAME_None;

	ActiveDeviceProfile->SetPreviewTextureGroupRedirect(nullptr);

#if WITH_EDITOR
	{
		ITargetPlatformManagerModule* TPM = GetTargetPlatformManager();
		ITargetPlatform* TargetPlatform = TPM->GetRunningTargetPlatform();

		UDeviceProfile * CDP = UDeviceProfileManager::Get().FindProfile(
			TargetPlatform->CookingDeviceProfileName());

		// usually Active == CDP
		// but if not then they must be kept in sync
		if ( CDP != ActiveDeviceProfile )
		{
			CDP->SetPreviewTextureGroupRedirect(nullptr);
		}
	}
#endif

	PreviewDeviceProfileScalabilityCVars.Empty();

	IConsoleManager::Get().UnsetAllConsoleVariablesWithTag(PreviewModeTag, ECVF_SetByPreview);
}

void UDeviceProfileManager::NotifyPreviewDeviceProfileChanged()
{
	// broadcast cvar sinks now that we are done
	IConsoleManager::Get().CallAllConsoleVariableSinks();

	PreviewDeviceProfileChangedDelegate.Broadcast();
}

void UDeviceProfileManager::RefreshPreviewAfterDynamicConfig()
{
	if (!GIsEditor || IsRunningCommandlet())
	{
		return;
	}
	if (RejectNestedProfileOperation(TEXT("RefreshPreviewAfterDynamicConfig")))
	{
		return;
	}

	const bool bPreviewActive = PreviewDeviceProfile != nullptr;
	{
		FProfileOperationScope Scope;

		// cached other-platform values were read before the config change, so they no longer match the branches
		IConsoleManager::Get().ClearAllPlatformCVars();

		if (bPreviewActive)
		{
			SetPreviewDeviceProfileInternal(PreviewDeviceProfile, ActivePreviewModeTag, nullptr);
		}
	}
	if (bPreviewActive)
	{
		NotifyPreviewDeviceProfileChanged();
	}
}
#endif

/**
* Overrides the device profile. The original profile can be restored with RestoreDefaultDeviceProfile
*/
void UDeviceProfileManager::SetOverrideDeviceProfile(UDeviceProfile* DeviceProfile)
{
	// Empty fragments PlatformFragmentsSelected is cleared, so InitializeCVarsForActiveDeviceProfile will re-match.
	SetOverrideDeviceProfile(DeviceProfile, {});
}

void UDeviceProfileManager::SetOverrideDeviceProfile(UDeviceProfile* DeviceProfile, const TArray<FSelectedFragmentProperties>& Fragments)
{
	if (RejectNestedProfileOperation(TEXT("SetOverrideDeviceProfile")))
	{
		return;
	}
	{
		FProfileOperationScope Scope;
		SetOverrideDeviceProfileInternal(DeviceProfile, Fragments);
	}

	// broadcast cvar sinks now that we are done
	IConsoleManager::Get().CallAllConsoleVariableSinks();
}

void UDeviceProfileManager::SetOverrideDeviceProfileInternal(UDeviceProfile* DeviceProfile, const TArray<FSelectedFragmentProperties>& Fragments, bool bKeepSelection)
{
	if (!ensure(DeviceProfile))
	{
		return;
	}

	// If we're not already overriding record the BaseDeviceProfile
	if (!BaseDeviceProfile)
	{
		BaseDeviceProfile = DeviceProfileManagerSingleton->GetActiveProfile();
	}
	UE_LOGF(LogDeviceProfileManager, Log, "Overriding DeviceProfile to %ls with %d explicit fragment(s), base device profile %ls", *DeviceProfile->GetName(), Fragments.Num(), *BaseDeviceProfile->GetName());
	// restore to the pre-DP cvar state:
	RestorePushedState(PushedSettings);
	// the selection the apply reads: the current one for a reapply, the explicit list, or a fresh match of the rules
	if (bKeepSelection)
	{
		RefreshPlatformFragmentsSelected();
	}
	else if (!Fragments.IsEmpty())
	{
		SetPlatformFragmentsSelected(Fragments, true);
	}
	else
	{
		ResetPlatformFragmentsSelected();
	}

	// activate new one!
	DeviceProfileManagerSingleton->SetActiveDeviceProfile(DeviceProfile);
	InitializeCVarsForActiveDeviceProfileInternal(false, false, false);
}

/**
* Restore the device profile to the default for this device
*/
void UDeviceProfileManager::RestoreDefaultDeviceProfile()
{
	if (RejectNestedProfileOperation(TEXT("RestoreDefaultDeviceProfile")))
	{
		return;
	}
	FProfileOperationScope Scope;

	// have we been overridden?
	if (BaseDeviceProfile)
	{
		UE_LOGF(LogDeviceProfileManager, Log, "Restoring overridden DP back to %ls", *BaseDeviceProfile->GetName());
		// this differs from previous behavior, we used to push only the cvar state that was modified by the override.
		// But now we restore the entire CVar state to 'pre-DP' stage and reapply the currently active DP.
		// reset the base profile as we are no longer overriding
		RestorePushedState(PushedSettings);
		// reset any fragments, this will cause them to be rematched.
		ResetPlatformFragmentsSelected();
		SetActiveDeviceProfile(BaseDeviceProfile);
		BaseDeviceProfile = nullptr;
		//set the DP cvar state
		InitializeCVarsForActiveDeviceProfileInternal(false, false, false);
	}
}

void UDeviceProfileManager::HandleDeviceProfileOverrideChange()
{
	FString CVarValue = CVarDeviceProfileOverride.GetValueOnGameThread();
	if (UE::CVarApplyMode::bProfileOperationInProgress)
	{
		UE_LOGF(LogDeviceProfileManager, Warning, "dp.Override change to '%ls' ignored - requested while a device profile operation is in progress.", *CVarValue);
		RevertRejectedRequest(CVarDeviceProfileOverride.AsVariable(), UE::CVarApplyMode::AcceptedOverrideValue);
		return;
	}
	UE::CVarApplyMode::AcceptedOverrideValue = CVarValue;

	// only handle when the value is different
	if (CVarValue.Len() > 0 && CVarValue != GetActiveProfile()->GetName())
	{
		FString PlatformName = ANSI_TO_TCHAR(FPlatformProperties::IniPlatformName());
		
		TArray<FString> DeviceProfileNameAndTypes;
		FConfigFile LocalConfigFile;
		const FConfigFile* PlatformConfigFile = FConfigCacheIni::FindOrLoadPlatformConfig(LocalConfigFile, TEXT("DeviceProfiles"), *PlatformName);
		PlatformConfigFile->GetArray(TEXT("DeviceProfiles"), TEXT("DeviceProfileNameAndTypes"), DeviceProfileNameAndTypes);
			
		bool bCreateIfMissing = false;
		for (const FString& Desc: DeviceProfileNameAndTypes)
		{
			FString Name, DeviceType;
			Desc.Split(TEXT(","), &Name, &DeviceType);
			if ((DeviceType == PlatformName) && (Name == CVarValue))
			{
				bCreateIfMissing = true;
				break;
			}

		}

		UDeviceProfile* NewActiveProfile = FindProfile(CVarValue, bCreateIfMissing);
		if (NewActiveProfile)
		{
			SetOverrideDeviceProfile(NewActiveProfile);
		}
	}
}

bool UDeviceProfileManager::AreProfilesTheSame(UDeviceProfile* Profile1, UDeviceProfile* Profile2) const
{
	if (!AreTextureGroupsTheSame(Profile1, Profile2))
	{
		// This does null check
		return false;
	}

	if (!Profile1->DeviceType.Equals(Profile2->DeviceType, ESearchCase::CaseSensitive))
	{
		return false;
	}

	if (!Profile1->BaseProfileName.Equals(Profile2->BaseProfileName, ESearchCase::CaseSensitive))
	{
		return false;
	}


	if (Profile1->CVars != Profile2->CVars)
	{
		return false;
	}

	if (Profile1->MatchingRules != Profile2->MatchingRules)
	{
		return false;
	}

	if (Profile1->ImportFragmentSelectors != Profile2->ImportFragmentSelectors)
	{
		return false;
	}

	return true;
}

bool UDeviceProfileManager::AreTextureGroupsTheSame(UDeviceProfile* Profile1, UDeviceProfile* Profile2) const
{
	if (!Profile1 || !Profile2)
	{
		return false;
	}

	// If our groups are identical say yes
	if (Profile1->TextureLODGroups == Profile2->TextureLODGroups)
	{
		return true;
	}

	UDeviceProfile* Parent1 = Profile1->GetParentProfile(true);
	UDeviceProfile* Parent2 = Profile2->GetParentProfile(true);

	// Also if both profiles inherit groups with no changes, count them as the same
	if (Parent1 && Parent2 &&
		Profile1->TextureLODGroups == Parent1->TextureLODGroups &&
		Profile2->TextureLODGroups == Parent2->TextureLODGroups)
	{
		return true;
	}

	return false;
}

#if ALLOW_OTHER_PLATFORM_CONFIG && WITH_EDITOR
IDeviceProfileSelectorModule* UDeviceProfileManager::GetPreviewDeviceProfileSelectorModule(FConfigCacheIni* PreviewConfigSystemIn)
{
	// If we're getting the selector for previewing the PreviewDeviceProfileSelectionModule, this can be separately configured to preview a target device.
	FString PreviewDeviceProfileSelectionModuleName;
	if (PreviewConfigSystemIn->GetString(TEXT("DeviceProfileManager"), TEXT("PreviewDeviceProfileSelectionModule"), PreviewDeviceProfileSelectionModuleName, GEngineIni))
	{
		// this should only be specified when previewing.
		if (IDeviceProfileSelectorModule* DPSelectorModule = FModuleManager::LoadModulePtr<IDeviceProfileSelectorModule>(*PreviewDeviceProfileSelectionModuleName))
		{
			return DPSelectorModule;
		}
	}
	return nullptr;
}
#endif

IDeviceProfileSelectorModule* UDeviceProfileManager::GetDeviceProfileSelectorModule()
{
	static FString DeviceProfileSelectionModule;
	static bool bReadModuleNameFromConfig = GConfig->GetString(TEXT("DeviceProfileManager"), TEXT("DeviceProfileSelectionModule"), DeviceProfileSelectionModule, GEngineIni);

	if (bReadModuleNameFromConfig)
	{
		if (IDeviceProfileSelectorModule* DPSelectorModule = FModuleManager::LoadModulePtr<IDeviceProfileSelectorModule>(*DeviceProfileSelectionModule))
		{
			return DPSelectorModule;
		}
	}
	return nullptr;
}

const FString UDeviceProfileManager::GetPlatformDeviceProfileName()
{
	FString ActiveProfileName = FPlatformProperties::PlatformName();

	// look for a commandline override (never even calls into the selector plugin)
	FString OverrideProfileName;
	if (FParse::Value(FCommandLine::Get(), TEXT("DeviceProfile="), OverrideProfileName) || FParse::Value(FCommandLine::Get(), TEXT("DP="), OverrideProfileName))
	{
		return OverrideProfileName;
	}

	// look for cvar override
	OverrideProfileName = CVarDeviceProfileOverride.GetValueOnGameThread();
	if (OverrideProfileName.Len() > 0)
	{
		return OverrideProfileName;
	}

	if (IDeviceProfileSelectorModule* DPSelectorModule = GetDeviceProfileSelectorModule())
	{
		ActiveProfileName = DPSelectorModule->GetRuntimeDeviceProfileName();
	}

	return ActiveProfileName;
}


const FString UDeviceProfileManager::GetActiveDeviceProfileName()
{
	if(ActiveDeviceProfile != nullptr)
	{
		return ActiveDeviceProfile->GetName();
	}
	else
	{
		return GetPlatformDeviceProfileName();
	}
}

const FString UDeviceProfileManager::GetActiveProfileName()
{
	return GetPlatformDeviceProfileName();
}

bool UDeviceProfileManager::GetScalabilityCVar(const FString& CVarName, int32& OutValue)
{
	if (const FString* CVarValue = PreviewDeviceProfileScalabilityCVars.Find(CVarName))
	{
		TTypeFromString<int32>::FromString(OutValue, **CVarValue);
		return true;
	}
	if (const FString* CVarValue = DeviceProfileScalabilityCVars.Find(CVarName))
	{
		TTypeFromString<int32>::FromString(OutValue, **CVarValue);
		return true;
	}

	return false;
}

bool UDeviceProfileManager::GetScalabilityCVar(const FString& CVarName, float& OutValue)
{
	if (const FString* CVarValue = PreviewDeviceProfileScalabilityCVars.Find(CVarName))
	{
		TTypeFromString<float>::FromString(OutValue, **CVarValue);
		return true;
	}
	if (const FString* CVarValue = DeviceProfileScalabilityCVars.Find(CVarName))
	{
		TTypeFromString<float>::FromString(OutValue, **CVarValue);
		return true;
	}

	return false;
}

void UDeviceProfileManager::SetActiveDeviceProfile( UDeviceProfile* DeviceProfile )
{
	ActiveDeviceProfile = DeviceProfile;

	UE_LOGF(LogDeviceProfileManager, Verbose, "Available device profiles:");
	for (int32 Idx = 0; Idx < Profiles.Num(); ++Idx)
	{
		UDeviceProfile* Profile = Cast<UDeviceProfile>(Profiles[Idx]);
		const void* TextureLODGroupsAddr = Profile ? Profile->TextureLODGroups.GetData() : nullptr;
		const int32 NumTextureLODGroups = Profile ? Profile->TextureLODGroups.Num() : 0;
		UE_LOGF(LogDeviceProfileManager, Verbose, "\t[%p][%p %d] %ls, ", Profile, TextureLODGroupsAddr, NumTextureLODGroups, Profile ? *Profile->GetName() : TEXT("None"));
	}

	const void* TextureLODGroupsAddr = ActiveDeviceProfile ? ActiveDeviceProfile->TextureLODGroups.GetData() : nullptr;
	const int32 NumTextureLODGroups = ActiveDeviceProfile ? ActiveDeviceProfile->TextureLODGroups.Num() : 0;
	UE_LOGF(LogDeviceProfileManager, Log, "Active device profile: [%p][%p %d] %ls", ActiveDeviceProfile, TextureLODGroupsAddr, NumTextureLODGroups, ActiveDeviceProfile ? *ActiveDeviceProfile->GetName() : TEXT("None"));

	CSV_METADATA(TEXT("DeviceProfile"), *GetActiveDeviceProfileName());

	ActiveDeviceProfileChangedDelegate.Broadcast();

	// Update the crash context 
	FGenericCrashContext::SetEngineData(TEXT("DeviceProfile.Name"), GetActiveDeviceProfileName());
}


UDeviceProfile* UDeviceProfileManager::GetActiveProfile() const
{
	return ActiveDeviceProfile;
}

UDeviceProfile* UDeviceProfileManager::GetPreviewDeviceProfile() const
{
	return PreviewDeviceProfile;
}

void UDeviceProfileManager::GetAllPossibleParentProfiles(const UDeviceProfile* ChildProfile, OUT TArray<UDeviceProfile*>& PossibleParentProfiles) const
{
	for(auto& NextProfile : Profiles)
	{
		UDeviceProfile* ParentProfile = CastChecked<UDeviceProfile>(NextProfile);
		if (ParentProfile->DeviceType == ChildProfile->DeviceType && ParentProfile != ChildProfile)
		{
			bool bIsValidPossibleParent = true;

			UDeviceProfile* CurrentAncestor = ParentProfile;
			do
			{
				if(CurrentAncestor->BaseProfileName == ChildProfile->GetName())
				{
					bIsValidPossibleParent = false;
					break;
				}
				else
				{
					CurrentAncestor = CurrentAncestor->Parent != nullptr ? CastChecked<UDeviceProfile>(CurrentAncestor->Parent) : NULL;
				}
			} while(CurrentAncestor && bIsValidPossibleParent);

			if(bIsValidPossibleParent)
			{
				PossibleParentProfiles.Add(ParentProfile);
			}
		}
	}
}

const FString UDeviceProfileManager::GetActiveDeviceProfileMatchedFragmentsString(bool bEnabledOnly, bool bIncludeTags, bool bAlphaSort)
{
	return FragmentPropertyArrayToFragmentString(PlatformFragmentsSelected, bEnabledOnly, bIncludeTags, bAlphaSort);
}

#if ALLOW_OTHER_PLATFORM_CONFIG
static bool GetCVarForDeviceProfile( FOutputDevice& Ar, FString DPName, FString CVarName)
{
	UDeviceProfile* DeviceProfile = UDeviceProfileManager::Get().FindProfile(DPName, false);
	if (DeviceProfile == nullptr)
	{
		Ar.Logf(TEXT("Unable to find device profile %s"), *DPName);
		return false;
	}

	FString Value;
	const FString* DPValue = DeviceProfile->GetAllExpandedCVars().Find(CVarName);
	if (DPValue != nullptr)
	{
		Value = *DPValue;
	}
	else
	{
		IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(*CVarName);
		if (!CVar)
		{
			Ar.Logf(TEXT("Unable to find cvar %s"), *CVarName);
			return false;
		}

		Value = CVar->GetDefaultValue();
	}

	Ar.Logf(TEXT("%s@%s = \"%s\""), *DPName, *CVarName, *Value);

	return true;
}

#endif

class FPlatformCVarExec : public FSelfRegisteringExec
{
protected:

	// FSelfRegisteringExec interface
	virtual bool Exec_Runtime(UWorld* InWorld, const TCHAR* Cmd, FOutputDevice& Ar) override
	{
#if ALLOW_OTHER_PLATFORM_CONFIG
		if (FParse::Command(&Cmd, TEXT("dpcvar")))
		{
			FString DPName, CVarName;
			if (FString(Cmd).Split(TEXT("@"), &DPName, &CVarName) == false)
			{
				return false;
			}

			return GetCVarForDeviceProfile(Ar, DPName, CVarName);
		}
		else if (FParse::Command(&Cmd, TEXT("dpdump")))
		{
			UDeviceProfile* DeviceProfile = UDeviceProfileManager::Get().FindProfile(Cmd, false);
			if (DeviceProfile)
			{
				Ar.Logf(TEXT("All cvars found for deviceprofile %s"), Cmd);
				for (const auto& Pair : DeviceProfile->GetAllExpandedCVars())
				{
					Ar.Logf(TEXT("%s = %s"), *Pair.Key, *Pair.Value);
				}

				// log out the LODGroups fully
				FArrayProperty* LODGroupsProperty = FindFProperty<FArrayProperty>(UDeviceProfile::StaticClass(), GET_MEMBER_NAME_CHECKED(UTextureLODSettings, TextureLODGroups));
				FScriptArrayHelper_InContainer ArrayHelper(LODGroupsProperty, DeviceProfile);
				for (int32 Index = 0; Index < ArrayHelper.Num(); Index++)
				{
					FString	Buffer;
					LODGroupsProperty->Inner->ExportTextItem_Direct(Buffer, ArrayHelper.GetRawPtr(Index), ArrayHelper.GetRawPtr(Index), DeviceProfile, 0);
					Ar.Logf(TEXT("LODGroup[%d]=%s"), Index, *Buffer);
				}
			}
		}
		else if (FParse::Command(&Cmd, TEXT("dpdumppreview")))
		{
			UDeviceProfile* DeviceProfile = UDeviceProfileManager::Get().FindProfile(Cmd, false);
			if (DeviceProfile)
			{
				Ar.Logf(TEXT("All preview cvars found for deviceprofile %s"), Cmd);
				for (const auto& Pair : DeviceProfile->GetAllPreviewCVars())
				{
					Ar.Logf(TEXT("%s = %s"), *Pair.Key, *Pair.Value);
				}
			}
		}
		else if (FParse::Command(&Cmd, TEXT("dppreview")))
		{
			UDeviceProfile* DeviceProfile = UDeviceProfileManager::Get().FindProfile(Cmd, false);
			if (DeviceProfile)
			{
				UDeviceProfileManager::Get().SetPreviewDeviceProfile(DeviceProfile);
			}
		}
		else if (FParse::Command(&Cmd, TEXT("dprestore")))
		{
			UDeviceProfileManager::Get().RestorePreviewDeviceProfile();
		}
		else if (FParse::Command(&Cmd, TEXT("dpreload")))
		{
			// clear cached other-platform CVars
			IConsoleManager::Get().ForEachConsoleObjectThatStartsWith(FConsoleObjectVisitor::CreateLambda(
				[](const TCHAR* Key, IConsoleObject* ConsoleObject)
				{
					if (IConsoleVariable* AsVariable = ConsoleObject->AsVariable())
					{
						AsVariable->ClearPlatformVariables();
					}

				}));

			// clear some cached cvars in other-platform expansions
			for (const TObjectPtr<UDeviceProfile>& DeviceProfile : UDeviceProfileManager::Get().Profiles)
			{
				DeviceProfile->ClearAllExpandedCVars();
			}

			FConfigCacheIni::ClearOtherPlatformConfigs();
		}
#else
		if (FParse::Command(&Cmd, TEXT("dpdump")))
		{
			UDeviceProfile* DeviceProfile = UDeviceProfileManager::Get().FindProfile(Cmd, false);
			if (DeviceProfile)
			{
				Ar.Logf(TEXT("All cvars found for deviceprofile %s"), Cmd);
				Ar.Logf(TEXT("  CVARS CURRENTLY DISABLED DUE TO ALLOW_OTHER_PLATFORM_CONFIG"), Cmd);

				// log out the LODGroups fully
				FArrayProperty* LODGroupsProperty = FindFProperty<FArrayProperty>(UDeviceProfile::StaticClass(), GET_MEMBER_NAME_CHECKED(UTextureLODSettings, TextureLODGroups));
				FScriptArrayHelper_InContainer ArrayHelper(LODGroupsProperty, DeviceProfile);
				for (int32 Index = 0; Index < ArrayHelper.Num(); Index++)
				{
					FString	Buffer;
					LODGroupsProperty->Inner->ExportTextItem_Direct(Buffer, ArrayHelper.GetRawPtr(Index), ArrayHelper.GetRawPtr(Index), DeviceProfile, 0);
					Ar.Logf(TEXT("LODGroup[%d]=%s"), Index, *Buffer);
				}
			}
		}
#endif
		else if (FParse::Command(&Cmd, TEXT("dpreapply")))
		{
			UDeviceProfileManager::Get().ReapplyDeviceProfile();
		}


		return false;
	}

} GPlatformCVarExec;

