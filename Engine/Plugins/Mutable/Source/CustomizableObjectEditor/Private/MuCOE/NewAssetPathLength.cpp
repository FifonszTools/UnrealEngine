// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MuCOE/NewAssetPathLength.h"

#include "ContentBrowserDataSubsystem.h"
#include "IContentBrowserDataModule.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/PackageName.h"
#include "Misc/StringBuilder.h"
#include "Settings/ContentBrowserSettings.h"
#include "UObject/NameTypes.h"

namespace UE::Mutable::Private
{
	int32 GetLongestNewAssetPathLength(const FString& PackageName)
	{
		// The path filters of asset creation get its object path ("Package.Name"). The content browser lists the asset by its object
		// path and by its virtual path, e.g. "/All/Game/A/CO.CO" (CreateAssetFileItem). Without a content browser, nothing lists it.
		const FString AssetName = FPackageName::GetShortName(PackageName);
		TStringBuilder<FName::StringBufferSize> ObjectPath;
		ObjectPath << PackageName << TEXT('.') << AssetName;

		int32 LongestLength = ObjectPath.Len();
		if (UContentBrowserDataSubsystem* ContentBrowserData = IContentBrowserDataModule::Get().GetSubsystem())
		{
			TStringBuilder<FName::StringBufferSize> VirtualPath;
			ContentBrowserData->ConvertInternalPathToVirtual(ObjectPath.ToView(), VirtualPath);
			int32 VirtualPathLength = VirtualPath.Len();

			// The user can show the "All" folder later, which adds it to every virtual path of the listed assets
			if (!GetDefault<UContentBrowserSettings>()->bShowAllFolder)
			{
				const FStringView AllFolderPrefix = ContentBrowserData->GetAllFolderPrefix();
				VirtualPathLength += AllFolderPrefix.Len();
			}

			LongestLength = FMath::Max(LongestLength, VirtualPathLength);
		}

		return LongestLength;
	}
}
