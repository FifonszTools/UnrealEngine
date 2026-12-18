// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cooker/CookInfoStub.h"

#if WITH_EDITOR

#include "Cooker/CookArtifact.h"
#include "Cooker/MPCollector.h"
#include "Templates/RefCounting.h"

namespace UE::Cook
{

FInstigator FCookInfoStub::GetInstigator(FName PackageName) const
{
	return FInstigator(EInstigator::NotYetRequested);
}

TArray<FInstigator> FCookInfoStub::GetInstigatorChain(FName PackageName) const
{
	return TArray<FInstigator>{ FInstigator(EInstigator::NotYetRequested) };
}

ECookType FCookInfoStub::GetCookType() const
{
	return CookType;
}

ERequiredReachability FCookInfoStub::GetRequiredReachability() const
{
	return RequiredReachability;
}

ECookingDLC FCookInfoStub::GetCookingDLC() const
{
	return ECookingDLC::No;
}

FString FCookInfoStub::GetDLCName() const
{
	return FString();
}

FString FCookInfoStub::GetBasedOnReleaseVersion() const
{
	return FString();
}

FString FCookInfoStub::GetCreateReleaseVersion() const
{
	return FString();
}

EProcessType FCookInfoStub::GetProcessType() const
{
	return EProcessType::SingleProcess;
}

ECookValidationOptions FCookInfoStub::GetCookValidationOptions() const
{
	return ECookValidationOptions::None;
}

bool FCookInfoStub::IsIncremental() const
{
	return false;
}

TArray<const ITargetPlatform*> FCookInfoStub::GetSessionPlatforms() const
{
	return SessionPlatforms;
}

FString FCookInfoStub::GetCookOutputFolder(const ITargetPlatform* TargetPlatform) const
{
	return FString();
}

FString FCookInfoStub::GetCookMetadataOutputFolder(const ITargetPlatform* TargetPlatform) const
{
	return FString();
}

const TSet<IPlugin*>* FCookInfoStub::GetEnabledPlugins(const ITargetPlatform* TargetPlatform) const
{
	return nullptr;
}

ICookedPackageWriter::FCookCapabilities FCookInfoStub::GetCookCapabilities(const ITargetPlatform* TargetPlatform) const
{
	return ICookedPackageWriter::FCookCapabilities();
}

TOptional<bool> FCookInfoStub::IsCookedInBaseGame(FName PackageName, const ITargetPlatform* TargetPlatform) const
{
	// The stub reports a non-DLC cook, which has no base game.
	return false;
}

void FCookInfoStub::RegisterCollector(IMPCollector* Collector, EProcessType ProcessType)
{
	TRefCountPtr<IMPCollector> DeleteIfCallerHasNoReference(Collector);
}

void FCookInfoStub::UnregisterCollector(IMPCollector* Collector)
{
	TRefCountPtr<IMPCollector> DeleteIfCallerHasNoReference(Collector);
}

void FCookInfoStub::RegisterArtifact(ICookArtifact* Artifact)
{
	TRefCountPtr<ICookArtifact> DeleteIfCallerHasNoReference(Artifact);
}

void FCookInfoStub::UnregisterArtifact(ICookArtifact* Artifact)
{
	TRefCountPtr<ICookArtifact> DeleteIfCallerHasNoReference(Artifact);
}

void FCookInfoStub::GetCulturesToCook(TArray<FString>& OutCulturesToCook) const
{
}

} // namespace UE::Cook

#endif // WITH_EDITOR
