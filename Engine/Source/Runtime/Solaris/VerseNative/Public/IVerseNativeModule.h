// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "AutoRTFM/Defines.h"
#include "Containers/Map.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "VerseFunctionReport.h"
#if !WITH_VERSE_BPVM || defined(__INTELLISENSE__)
#include "VerseVM/VVMContext.h"
#endif

class ISolarisRuntime;
class UFunction;
class UPackage;
struct FTopLevelAssetPath;
struct FVniPackageDesc;
struct FVniTypeDesc;
namespace uLang { class CSemanticProgram; class CFunction; }
namespace _Verse_Private___ 
{
struct FVniPackageAutoRegistrar;
struct FVniTypeAutoRegistrar;
struct FExtraIntrinsicAutoRegistrar;
}

#if !WITH_VERSE_BPVM
namespace Verse
{
struct VPackage;
}
#endif

/**
 * Registers native Verse packages and types, and supplies the extra BPVM intrinsics that other modules register.
 * Package and type registrations made before this module loads remain pending until startup.
 */
class IVerseNativeModule : public IModuleInterface
{
public:
	inline static const FName NAME_VerseNative = FName("VerseNative");

	VERSENATIVE_API static IVerseNativeModule* GetPtr();
	VERSENATIVE_API static IVerseNativeModule& Get();

	/**
	 * Virtual module interface
	 */

	virtual TArray<const FVniPackageDesc*> GetAllVniPackages() const = 0;
	virtual const FVniPackageDesc* FindVniPackage(FName ModuleName) const = 0;
	virtual bool DoesPluginContainVniPackages(FName Plugin) const = 0;

	enum class EVniJitTask { Build, ReLink };
	DECLARE_DELEGATE_TwoParams(FVniPackageJitDelegate, TArrayView<const FVniPackageDesc*>, EVniJitTask);
	virtual void RegisterVniPackageJitDelegate(FVniPackageJitDelegate Delegate) = 0;
	virtual void UnregisterVniPackageJitDelegate() = 0;

	DECLARE_DELEGATE_OneParam(FVniPackagePurgeDelegate, const FVniPackageDesc*);
	virtual void RegisterVniPackagePurgeDelegate(FVniPackagePurgeDelegate Delegate) = 0;
	virtual void UnregisterVniPackagePurgeDelegate() = 0;

	/**
	 * Holds back the build of the native Verse packages under a mount point until ReleaseVniPackageBuilds is called for it.
	 * For a plugin whose modules can load before the plugin is ready for its Verse to be built, such as a game feature
	 * plugin that has not registered yet.
	 */
	virtual void DeferVniPackageBuilds(FName MountPointName) = 0;

	/** Queues the builds that DeferVniPackageBuilds held back for a mount point, and stops holding its packages back. */
	virtual void ReleaseVniPackageBuilds(FName MountPointName) = 0;

#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM
	struct FExtraIntrinsic
	{
		UFunction* Function = nullptr;
		// Defaults to true; only set false when the C++ implementation is verified free of engine and STM writes.
		bool bMayWriteState = true;
	};
	using FExtraIntrinsicMap = TMap<const uLang::CFunction*, FExtraIntrinsic>;

	// Bindings belong to this semantic program. An absent entry leaves the Verse implementation in use.
	AUTORTFM_DISABLE virtual void AddExtraIntrinsics(const uLang::CSemanticProgram& Program, FExtraIntrinsicMap& OutBindings) const = 0;
#endif

#if WITH_VERSE_BPVM
	virtual bool TryBindVniType(const TSharedRef<ISolarisRuntime>& OwningRuntime, UField* Type) = 0;
#endif
#if !WITH_VERSE_BPVM || defined(__INTELLISENSE__)
	virtual bool TryBindVniType(Verse::VPackage& Package, UStruct* Type) = 0;
	virtual bool TryBindVniModule(Verse::VPackage& Package, const FTopLevelAssetPath& Path) = 0;
#endif	
private:
	friend _Verse_Private___::FVniPackageAutoRegistrar;
	friend _Verse_Private___::FVniTypeAutoRegistrar;

#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM
	friend _Verse_Private___::FExtraIntrinsicAutoRegistrar;
	VERSENATIVE_API static void RegisterExtraIntrinsics(_Verse_Private___::FExtraIntrinsicAutoRegistrar*);
	VERSENATIVE_API static void UnregisterExtraIntrinsics(_Verse_Private___::FExtraIntrinsicAutoRegistrar*);
#endif

	VERSENATIVE_API static void RegisterVniPackage(_Verse_Private___::FVniPackageAutoRegistrar*);
	VERSENATIVE_API static void UnregisterVniPackage(_Verse_Private___::FVniPackageAutoRegistrar*);

	VERSENATIVE_API static void RegisterVniType(_Verse_Private___::FVniTypeAutoRegistrar*);
	VERSENATIVE_API static void UnregisterVniType(_Verse_Private___::FVniTypeAutoRegistrar*);
};
