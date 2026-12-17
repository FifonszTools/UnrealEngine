// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Logging/LogMacros.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"

DECLARE_LOG_CATEGORY_EXTERN(LogDatasmithDirectLinkExporterAPI, Log, All);


class IDatasmithScene;

namespace DirectLink
{
class FEndpoint;
}

class FDatasmithDirectLink
{
public:
	static DATASMITHEXPORTER_API int32 ValidateCommunicationSetup();
	static DATASMITHEXPORTER_API bool Shutdown();

public:
	DATASMITHEXPORTER_API FDatasmithDirectLink();

	DATASMITHEXPORTER_API bool InitializeForScene(const TSharedRef<IDatasmithScene>& Scene);
	DATASMITHEXPORTER_API bool UpdateScene(const TSharedRef<IDatasmithScene>& Scene);

	/**
	 * Close the initialized DirectLink source if any.
	 */
	DATASMITHEXPORTER_API void CloseCurrentSource();

	static DATASMITHEXPORTER_API TSharedRef<DirectLink::FEndpoint> GetEnpoint();
};
