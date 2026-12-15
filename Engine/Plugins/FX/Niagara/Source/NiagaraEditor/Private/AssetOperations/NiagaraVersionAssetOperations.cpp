// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetOperations/NiagaraVersionAssetOperations.h"

#include "Internationalization/Text.h"
#include "NiagaraVersionedObject.h"
#include "ScopedTransaction.h"
#include "UObject/Object.h"

#define LOCTEXT_NAMESPACE "NiagaraVersionAssetOperations"

namespace UE::Niagara::AssetOperations::VersionAssetOperationsPrivate
{

namespace
{
	FText DescribeVersion(int32 Major, int32 Minor)
	{
		return FText::FromString(FString::Printf(TEXT("%d.%d"), Major, Minor));
	}

	bool RequireVersioning(const UObject& Asset, const FNiagaraVersionedObject& Versioned, FText& OutReason)
	{
		if (!Versioned.IsVersioningEnabled())
		{
			OutReason = FText::Format(LOCTEXT("VersioningOff", "'{0}' does not have versioning enabled."), FText::FromString(Asset.GetName()));
			return false;
		}
		return true;
	}

	/** Version's number in the asset, or null with OutReason set when the asset has no such version. */
	const FNiagaraAssetVersion* FindVersion(const UObject& Asset, const FNiagaraVersionedObject& Versioned, const FGuid& Version, FText& OutReason)
	{
		const FNiagaraAssetVersion* Found = Versioned.FindVersionData(Version);
		if (Found == nullptr)
		{
			OutReason = FText::Format(LOCTEXT("UnknownVersion", "'{0}' has no version {1}."), FText::FromString(Asset.GetName()), FText::FromString(Version.ToString(EGuidFormats::DigitsWithHyphens)));
		}
		return Found;
	}

	/** Runs a Can* check for a mutation, passing its reason on when the caller wants it. */
	template<typename CheckType>
	bool Check(FText* OutReason, CheckType&& CanCheck)
	{
		FText Reason;
		if (!CanCheck(Reason))
		{
			if (OutReason != nullptr)
			{
				*OutReason = MoveTemp(Reason);
			}
			return false;
		}
		return true;
	}
}

bool CanEnableVersioning(const UObject& Asset, const FNiagaraVersionedObject& Versioned, FText& OutReason)
{
	if (Versioned.IsVersioningEnabled())
	{
		OutReason = FText::Format(LOCTEXT("VersioningOn", "'{0}' already has versioning enabled."), FText::FromString(Asset.GetName()));
		return false;
	}
	return true;
}

bool EnableVersioning(const UObject& Asset, FNiagaraVersionedObject& Versioned, FText* OutReason, bool bShouldTransact)
{
	if (!Check(OutReason, [&](FText& Reason) { return CanEnableVersioning(Asset, Versioned, Reason); }))
	{
		return false;
	}
	const FScopedTransaction Transaction(LOCTEXT("EnableVersioning", "Enable versioning"), bShouldTransact);
	Versioned.EnableVersioning();
	return true;
}

bool CanAddVersion(const UObject& Asset, const FNiagaraVersionedObject& Versioned, int32 Major, int32 Minor, const FGuid& VersionId, FText& OutReason)
{
	if (!RequireVersioning(Asset, Versioned, OutReason))
	{
		return false;
	}
	if (Major < 1 || Minor < 0 || (Major == 1 && Minor == 0))
	{
		OutReason = FText::Format(LOCTEXT("InvalidVersionNumber", "{0} is not a version to add; a version is above 1.0, with a major version of at least 1."), DescribeVersion(Major, Minor));
		return false;
	}
	if (Versioned.GetAllAvailableVersions().ContainsByPredicate([Major, Minor](const FNiagaraAssetVersion& Existing) { return Existing.MajorVersion == Major && Existing.MinorVersion == Minor; }))
	{
		OutReason = FText::Format(LOCTEXT("VersionExists", "'{0}' already has version {1}."), FText::FromString(Asset.GetName()), DescribeVersion(Major, Minor));
		return false;
	}
	if (VersionId.IsValid() && Versioned.FindVersionData(VersionId) != nullptr)
	{
		OutReason = FText::Format(LOCTEXT("VersionIdExists", "'{0}' already has a version with id {1}."), FText::FromString(Asset.GetName()), FText::FromString(VersionId.ToString(EGuidFormats::DigitsWithHyphens)));
		return false;
	}
	return true;
}

FGuid AddVersion(const UObject& Asset, FNiagaraVersionedObject& Versioned, int32 Major, int32 Minor, const FGuid& VersionId, FText* OutReason, bool bShouldTransact)
{
	if (!Check(OutReason, [&](FText& Reason) { return CanAddVersion(Asset, Versioned, Major, Minor, VersionId, Reason); }))
	{
		return FGuid();
	}
	const FScopedTransaction Transaction(Major > Versioned.GetAllAvailableVersions().Last().MajorVersion ? LOCTEXT("AddMajorVersion", "Add major version") : LOCTEXT("AddMinorVersion", "Add minor version"), bShouldTransact);
	return Versioned.AddNewVersion(Major, Minor, VersionId);
}

bool CanExposeVersion(const UObject& Asset, const FNiagaraVersionedObject& Versioned, const FGuid& Version, FText& OutReason)
{
	const FNiagaraAssetVersion* Found = RequireVersioning(Asset, Versioned, OutReason) ? FindVersion(Asset, Versioned, Version, OutReason) : nullptr;
	if (Found == nullptr)
	{
		return false;
	}
	if (Versioned.GetExposedVersion().VersionGuid == Version)
	{
		OutReason = FText::Format(LOCTEXT("AlreadyExposed", "Version {0} of '{1}' is already the exposed one."), DescribeVersion(Found->MajorVersion, Found->MinorVersion), FText::FromString(Asset.GetName()));
		return false;
	}
	return true;
}

bool ExposeVersion(const UObject& Asset, FNiagaraVersionedObject& Versioned, const FGuid& Version, FText* OutReason, bool bShouldTransact)
{
	if (!Check(OutReason, [&](FText& Reason) { return CanExposeVersion(Asset, Versioned, Version, Reason); }))
	{
		return false;
	}
	const FScopedTransaction Transaction(LOCTEXT("ExposeVersion", "Expose version"), bShouldTransact);
	Versioned.ExposeVersion(Version);
	return true;
}

bool CanDeleteVersion(const UObject& Asset, const FNiagaraVersionedObject& Versioned, const FGuid& Version, FText& OutReason)
{
	const FNiagaraAssetVersion* Found = RequireVersioning(Asset, Versioned, OutReason) ? FindVersion(Asset, Versioned, Version, OutReason) : nullptr;
	if (Found == nullptr)
	{
		return false;
	}
	if (Versioned.GetExposedVersion().VersionGuid == Version || (Found->MajorVersion == 1 && Found->MinorVersion == 0))
	{
		OutReason = FText::Format(LOCTEXT("CannotDeleteVersion", "Version {0} of '{1}' is the exposed one or 1.0, which cannot be deleted; expose another version first, or keep 1.0."), DescribeVersion(Found->MajorVersion, Found->MinorVersion), FText::FromString(Asset.GetName()));
		return false;
	}
	return true;
}

bool DeleteVersion(const UObject& Asset, FNiagaraVersionedObject& Versioned, const FGuid& Version, FText* OutReason, bool bShouldTransact)
{
	if (!Check(OutReason, [&](FText& Reason) { return CanDeleteVersion(Asset, Versioned, Version, Reason); }))
	{
		return false;
	}
	const FScopedTransaction Transaction(LOCTEXT("DeleteVersion", "Delete version"), bShouldTransact);
	Versioned.DeleteVersion(Version);
	return true;
}

}

#undef LOCTEXT_NAMESPACE
