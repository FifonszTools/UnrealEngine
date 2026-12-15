// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Ness/NessUObjectHooksInternal.h"

#ifndef UE_NESS_HOOKS_REPORT
	#define UE_NESS_HOOKS_REPORT (WITH_EDITOR && UE_WITH_NESS)
#endif

#if UE_NESS_HOOKS_REPORT
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "UObject/NameTypes.h"

class FLinkerLoad;
#endif

namespace Ness::UE
{

enum class EHookMode : uint8 { None, All, Bind, Load, Save };

bool IsNessCommandlineEnabled();

#if UE_WITH_NESS
NESSUOBJECT_API void SetEngineHooks(EHookMode Mode);
#endif

#if UE_NESS_HOOKS_REPORT
namespace Diagnostic
{

enum class EHookPackageLoad : uint8
{
	None,			// the load hooks never checked the package for a packet, e.g. all its exports are placeholders (Ignored)
	NoPacket,		// the file holds no Ness packet, the legacy serializer reads the package
	SchemaMismatch,	// the packet schemas do not match the loaded types, the legacy serializer reads the package
	Hooked,			// the packet matches and the load hooks handle the package, each export says if it was read from the packet
};

enum class EHookExportLoad : uint8
{
	None,			// not read from the packet
	Full,			// the whole object read from the packet
	Properties,		// the property block read from the packet
	Ignored,		// a property bag placeholder, skipped by the load hooks
};

struct FLoadingHooksReport
{
	struct FPackage
	{
		EHookPackageLoad		Package = EHookPackageLoad::None;
		TArray<EHookExportLoad>	Exports;
	};

	TMap<FName, FPackage>	Packages;
};

// Recorded while ness.UE.Diagnostic.EnableLoadingHooksReport is on, enable it before the loads.
// A package whose hooks were installed earlier has no EHookPackageLoad.
NESSUOBJECT_API FLoadingHooksReport SnapshotLoadingHooksReport();

void ReportPackageLoad(const FLinkerLoad* LinkerLoad, EHookPackageLoad Load);
void ReportExportLoad(const FLinkerLoad* LinkerLoad, int32 ExportIndex, EHookExportLoad Load);

} // namespace Diagnostic
#endif // UE_NESS_HOOKS_REPORT

} // namespace Ness::UE

#if UE_NESS_HOOKS_REPORT
#define UE_NESS_HOOKS_REPORT_PACKAGE(LinkerLoad, Load)				::Ness::UE::Diagnostic::ReportPackageLoad(LinkerLoad, Load)
#define UE_NESS_HOOKS_REPORT_EXPORT(LinkerLoad, ExportIndex, Load)	::Ness::UE::Diagnostic::ReportExportLoad(LinkerLoad, ExportIndex, Load)
#else
#define UE_NESS_HOOKS_REPORT_PACKAGE(LinkerLoad, Load)
#define UE_NESS_HOOKS_REPORT_EXPORT(LinkerLoad, ExportIndex, Load)
#endif
