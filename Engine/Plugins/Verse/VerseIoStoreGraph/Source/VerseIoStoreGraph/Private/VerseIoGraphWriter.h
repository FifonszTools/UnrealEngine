// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_EDITOR

#include "Delegates/IDelegateInstance.h"
#include "Misc/CoreMiscDefines.h"
#include "Templates/RefCounting.h"
#include "Templates/SharedPointerFwd.h"

class FName;
enum class EModuleChangeReason;
struct FSolBuildResults;
namespace UE::Cook { class ICookInfo; }

namespace UE::Verse::IoStore
{

class FGraphCookArtifact;
class FVerseClassReferenceCookArtifact;

/**
 * When a GFP cooks, this stores the Verse reference graph in the cook's oplog - for a Zen cook, in Zen server alongside
 * the cooked packages - so that the IO Store container build can translate it into a token-package graph. Observes
 * the cook for as long as it lives.
 *
 * Built on the Verse build's OnBuildComplete, which is the only time the un-flattened per-definition graph exists, but
 * STORED by a cook artifact at the end of the cook (ICookArtifact::StoreDataInOplog). The two cannot be the same
 * moment: the Verse build runs before the cook session is configured, so there is no artifact registered and no
 * package writer to hand anything to yet.
 */
class FGraphWriter
{
public:
	FGraphWriter();
	~FGraphWriter();

	// Neither copyable nor movable: the delegates it binds hold `this`.
	UE_NONCOPYABLE(FGraphWriter);

private:
	void BindToCompiler();
	void OnModulesChanged(FName ModuleName, EModuleChangeReason Reason);
	void OnBuildComplete(const TSharedRef<FSolBuildResults>& BuildResults);
	void OnConfigureCookSession(UE::Cook::ICookInfo& CookInfo);

	/**
	 * Holds the graph between the Verse build and the end of the cook, and contributes it to each platform's oplog.
	 * Registered with every DLC cook session; the cooker shares ownership while one runs.
	 */
	TRefCountPtr<FGraphCookArtifact> Artifact;

	/**
	 * Records which other projects' Verse classes each cooked package references. Unlike Artifact it holds the session
	 * it was made for, so each DLC cook session gets its own and the previous one is unregistered.
	 */
	TRefCountPtr<FVerseClassReferenceCookArtifact> ClassReferenceArtifact;

	FDelegateHandle OnBuildCompleteHandle;
	FDelegateHandle OnConfigureCookSessionHandle;
	FDelegateHandle OnModulesChangedHandle;
};

} // namespace UE::Verse::IoStore

#endif // WITH_EDITOR
