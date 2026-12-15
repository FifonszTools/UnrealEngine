// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/TextureLODSettings.h"
#include "DeviceProfiles/DeviceProfile.h"
#include "DeviceProfiles/DeviceProfileManager.h"
#include "HAL/IConsoleManager.h"
#include "ImageCoreUtils.h"
#include "Misc/DelayedAutoRegister.h"
#include "Misc/ScopeRWLock.h"
#include "RenderAssetsLogs.h"
#include "VirtualTextureEnum.h"
#include <atomic>

#if ALLOW_OTHER_PLATFORM_CONFIG
#include "UObject/UObjectIterator.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(TextureLODSettings)

int32 GUITextureLODBias = 0;
FAutoConsoleVariableRef CVarUITextureLODBias(
	TEXT("r.UITextureLODBias"),
	GUITextureLODBias,
	TEXT("Extra LOD bias to apply to UI textures. (default=0)"),
	ECVF_Scalability
);

// GlobalTextureLODBias similar to UI Texture LODBias but affects all textures types
// Intended for marketing/cinematics/screencaps, not normal cook usage
//	(eg. set to "-15" to get all possible mip levels in built textures)
// !Note that changing this in an interactive editor may not affect already loaded textures!
//	it is best to set this at startup, via command line or ini config
// (?? could use ECVF_ReadOnly)
int32 GlobalTextureLODBias = 0;
FAutoConsoleVariableRef CVarGlobalTextureLODBias(
	TEXT("r.GlobalTextureLODBias"),
	GlobalTextureLODBias,
	TEXT("Extra LOD bias to apply to all textures.  Can be negative. (default=0)"),
	ECVF_Scalability
);

int32 TextureGroupMaxQualityLevel = -1;
FAutoConsoleVariableRef CVarTextureGroupMaxQualityLevel(
	TEXT("r.TextureGroup.MaxQualityLevel"),
	TextureGroupMaxQualityLevel,
	TEXT("Used to apply texture quality bias to all textures and to limit TextureGroupQualityLevel. (default=-1)"),
	ECVF_Default
);

int32 TextureGroupQualityLevel = -1;
FAutoConsoleVariableRef CVarTextureGroupQualityLevel(
	TEXT("r.TextureGroup.QualityLevel"),
	TextureGroupQualityLevel,
	TEXT("Used to apply texture quality bias to streamable textures at runtime. Clamped by r.TextureGroup.MaxQualityLevel. (default=-1)"),
	ECVF_Default
);

bool TextureQualitySettingsAffectEditor = false;
FAutoConsoleVariableRef CVarTextureQualitySettingsAffectEditor(
	TEXT("r.TextureQualitySettingsAffectEditor"),
	TextureQualitySettingsAffectEditor,
	TEXT("Enable the Texture Quality settings from the game menus to affect texture quality in PIE/Editor. (default=false)"),
	ECVF_Default
);

void FTextureLODGroup::SetupGroup()
{
	// editor would never want to use smaller mips based on memory (could affect cooking, etc!)
	if (!GIsEditor)
	{
		// setup 
		switch (FPlatformMemory::GetMemorySizeBucket())
		{
			case EPlatformMemorySizeBucket::Smallest:
				// use Smallest values, if they exist, or Smaller, if not
				if (LODBias_Smallest > 0)
				{
					LODBias = LODBias_Smallest;
				}
				else if (LODBias_Smaller > 0)
				{
					LODBias = LODBias_Smaller;
				}
				if (MaxLODSize_Smallest > 0)
				{
					MaxLODSize = MaxLODSize_Smallest;
				}
				else if (MaxLODSize_Smaller > 0)
				{
					MaxLODSize = MaxLODSize_Smaller;
				}
				break;
			case EPlatformMemorySizeBucket::Smaller:
				// use Smaller values if they exist
				if (LODBias_Smaller > 0)
				{
					LODBias = LODBias_Smaller;
				}
				if (MaxLODSize_Smaller > 0)
				{
					MaxLODSize = MaxLODSize_Smaller;
				}
				break;
			default:
				break;
		}

		if (TextureGroupMaxQualityLevel >= 0 && TextureGroupMaxQualityLevel < 4)
		{
			int32 MaxSizes[4];
			ComputeMaxSizesForQualityLevels(MaxSizes);
			if (MaxSizes[TextureGroupMaxQualityLevel] != -1)
			{
				MaxLODSize = MaxSizes[TextureGroupMaxQualityLevel];
			}
		}
	}

	MaxLODMipCount = FMath::CeilLogTwo(MaxLODSize);

	// Linear filtering
	if (MinMagFilter == NAME_Linear)
	{
		if (MipFilter == NAME_Point)
		{
			Filter = ETextureSamplerFilter::Bilinear;
		}
		else
		{
			Filter = ETextureSamplerFilter::Trilinear;
		}
	}
	// Point. Don't even care about mip filter.
	else if (MinMagFilter == NAME_Point)
	{
		Filter = ETextureSamplerFilter::Point;
	}
	// Aniso or unknown.
	else
	{
		if (MipFilter == NAME_Point)
		{
			Filter = ETextureSamplerFilter::AnisotropicPoint;
		}
		else
		{
			Filter = ETextureSamplerFilter::AnisotropicLinear;
		}
	}
}

bool FTextureLODGroup::operator==(const FTextureLODGroup& Other) const
{
	// Do a UPROPERTY compare to avoid easily broken manual checks
	UScriptStruct* ScriptStruct = FTextureLODGroup::StaticStruct();
	
	return ScriptStruct->CompareScriptStruct(this, &Other, 0);
}

void FTextureLODGroup::ComputeMaxSizesForQualityLevels(int32 OutMaxSizes[4]) const
{
	// We don't want to implicitly generate quality if no quality was set for this group
	if (MaxLODSize_Low == -1 &&
		MaxLODSize_Medium == -1 &&
		MaxLODSize_High == -1 &&
		MaxLODSize_Epic == -1)
	{
		OutMaxSizes[0] = OutMaxSizes[1] = OutMaxSizes[2] = OutMaxSizes[3] = -1;
		return;
	}

	// Copy or compute fallbacks for sizes
	OutMaxSizes[0] = MaxLODSize_Low == -1 ? OptionalMaxLODSize : MaxLODSize_Low;
	// In case none of the values are set
	if (OutMaxSizes[0] == -1)
	{
		OutMaxSizes[0] = 128;
	}
	OutMaxSizes[1] = MaxLODSize_Medium == -1 ? OutMaxSizes[0] << 1 : MaxLODSize_Medium;
	OutMaxSizes[2] = MaxLODSize_High == -1 ? OutMaxSizes[1] << 1 : MaxLODSize_High;
	OutMaxSizes[3] = MaxLODSize_Epic == -1 ? MaxLODSize : FMath::Min(MaxLODSize_Epic, MaxLODSize);

	// Ensure size[n] is not higher than size[n + 1]
	OutMaxSizes[2] = FMath::Min(OutMaxSizes[2], OutMaxSizes[3]);
	OutMaxSizes[1] = FMath::Min(OutMaxSizes[1], OutMaxSizes[2]);
	OutMaxSizes[0] = FMath::Min(OutMaxSizes[0], OutMaxSizes[1]);
}

UTextureLODSettings::UTextureLODSettings(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

/**
 * The texture LOD settings of every device profile whose config is loaded, and the active profile's, cached for
 * GetActive. Device profiles are rooted and never released, and so are their settings: the keys stay valid, and the
 * cook can name the settings as a SettingsObject dependency, which must be rooted.
 */
class FDeviceProfileTextureLODSettings final
{
public:
	static FDeviceProfileTextureLODSettings& Get()
	{
		static FDeviceProfileTextureLODSettings Instance;
		return Instance;
	}

	/** Follows the device profiles from before the object system is ready */
	void Bind()
	{
		check(IsInGameThread());
		UDeviceProfile::OnConfigLoaded().AddRaw(this, &FDeviceProfileTextureLODSettings::Load);
		UDeviceProfile::OnDump().AddRaw(this, &FDeviceProfileTextureLODSettings::Dump);
#if ALLOW_OTHER_PLATFORM_CONFIG
		// A redirect is set before the preview's cvar sinks run, which may read GetActive
		UDeviceProfile::OnPreviewProfileRedirectChanged().AddLambda([this](const UDeviceProfile&) { UpdateActive(); });
#endif
		// Normally no manager yet: Load binds to it when it creates its first profile. A host that loaded this module
		// late catches up here, reading each profile's settings with the ConfigPlatform it kept.
		TryBindManager();
	}

	/** Once the manager exists: follows its active and preview profiles and loads the profiles it already has */
	void TryBindManager()
	{
		UDeviceProfileManager* Manager = UDeviceProfileManager::DeviceProfileManagerSingleton;
		if (bManagerBound || !Manager)
		{
			return;
		}
		bManagerBound = true;
		// A test matches this text, and checks it comes before the manager is ready
		UE_LOGF(LogTexture, Log, "Texture LOD settings follow the device profile manager");
		Manager->OnManagerUpdated().AddRaw(this, &FDeviceProfileTextureLODSettings::UpdateActive);
		Manager->OnActiveDeviceProfileChanged().AddRaw(this, &FDeviceProfileTextureLODSettings::UpdateActive);
#if ALLOW_OTHER_PLATFORM_CONFIG
		Manager->OnPreviewDeviceProfileChanged().AddRaw(this, &FDeviceProfileTextureLODSettings::UpdateActive);
#endif
		int32 NumLate = 0;
		for (UDeviceProfile* Profile : Manager->Profiles)
		{
			if (Profile && !Find(*Profile))
			{
				Load(*Profile, EDeviceProfileConfigLoad::Validated);
				++NumLate;
			}
		}
		if (NumLate)
		{
			UE_LOGF(LogTexture, Display, "Texture LOD settings of %d device profiles created before RenderAssets followed them were loaded late, from the host's config for non-confidential platforms", NumLate);
		}
		UpdateActive();
	}

	UTextureLODSettings* Find(const UDeviceProfile& Profile) const
	{
		FReadScopeLock Lock(SettingsLock);
		UTextureLODSettings* const* Found = Settings.Find(&Profile);
		return Found ? *Found : nullptr;
	}

	UTextureLODSettings* GetActive()
	{
		UTextureLODSettings* Result = Active.load(std::memory_order_acquire);
		if (!Result && IsInGameThread())
		{
			// As the profile's settings did before, an early caller creates the manager, which loads the profiles
			UDeviceProfileManager::Get();
			TryBindManager();
			UpdateActive();
			Result = Active.load(std::memory_order_acquire);
		}
		return Result;
	}

	/**
	 * Loads the profile's settings, the first time and when the profile was reloaded: its section, then the groups it
	 * takes from the parent. When the profile was only validated, settings it has keep their groups in memory.
	 */
	void Load(UDeviceProfile& Profile, EDeviceProfileConfigLoad Reason)
	{
		check(IsInGameThread());
		TryBindManager();

		const UTextureLODSettings* ParentSettings = nullptr;
		const UDeviceProfile* Parent = Profile.GetParentProfile(true);
		if (Parent && Parent != &Profile)
		{
			ParentSettings = Find(*Parent);
			if (!ParentSettings)
			{
				// A profile loaded before RenderAssets followed the profiles: its parent is loaded first, as when creating
				Load(*const_cast<UDeviceProfile*>(Parent), EDeviceProfileConfigLoad::Validated);
				ParentSettings = Find(*Parent);
			}
		}

		UTextureLODSettings* ProfileSettings = Find(Profile);
		bool bLoadConfig = Reason == EDeviceProfileConfigLoad::Reloaded;
		if (!ProfileSettings)
		{
			// The config overrides find the profile through the outer
			ProfileSettings = NewObject<UTextureLODSettings>(&Profile, Profile.GetFName());
			ProfileSettings->AddToRoot();
			FWriteScopeLock Lock(SettingsLock);
			Settings.Add(&Profile, ProfileSettings);
			bLoadConfig = true;
		}
		if (bLoadConfig)
		{
			// With the flags the profile's ReloadConfig used for these properties when the profile held them
			ProfileSettings->LoadConfig(nullptr, nullptr, Reason == EDeviceProfileConfigLoad::Reloaded ? UE::LCPF_ReadParentSections : UE::LCPF_None);
		}
		ProfileSettings->ValidateTextureLODGroups(ParentSettings);
		UpdateActive();
#if WITH_EDITOR
		UTextureLODSettings::OnDeviceProfileSettingsLoaded().Broadcast(Profile);
#endif
	}

	void UpdateActive()
	{
		UTextureLODSettings* NewActive = nullptr;
		if (UDeviceProfileManager* Manager = UDeviceProfileManager::DeviceProfileManagerSingleton)
		{
			if (const UDeviceProfile* ActiveProfile = Manager->GetActiveProfile())
			{
				NewActive = UTextureLODSettings::GetForDeviceProfile(*ActiveProfile);
			}
		}
		Active.store(NewActive, std::memory_order_release);
	}

	/** Prints the profile's own texture groups for dpdump, which cooked non-shipping games run too */
	void Dump(const UDeviceProfile& Profile, FOutputDevice& Ar) const
	{
		const UTextureLODSettings* ProfileSettings = Find(Profile);
		if (!ProfileSettings)
		{
			return;
		}
		for (int32 Index = 0; Index < ProfileSettings->TextureLODGroups.Num(); Index++)
		{
			FString Buffer;
			FTextureLODGroup::StaticStruct()->ExportText(Buffer, &ProfileSettings->TextureLODGroups[Index], &ProfileSettings->TextureLODGroups[Index], nullptr, PPF_None, nullptr);
			Ar.Logf(TEXT("LODGroup[%d]=%s"), Index, *Buffer);
		}
	}

private:
	/** Written on the game thread only, under the lock; read from any thread (cook workers) under it */
	mutable FRWLock SettingsLock;
	TMap<const UDeviceProfile*, UTextureLODSettings*> Settings;
	std::atomic<UTextureLODSettings*> Active = nullptr;
	bool bManagerBound = false;
};

// At the first phase, so before the manager creates a profile in every host: Load must see each profile while the
// manager's CreateProfile still has its ConfigPlatform set, or a non-confidential platform's settings would read the
// host's hierarchy, and the active settings must be set when the manager sets its active profile, since the render
// thread reads them. A host's startup can make UObjects, and with them the manager, before PreObjectSystemReady runs.
// Bind needs no UObject.
static FDelayedAutoRegisterHelper GDeviceProfileTextureLODSettingsHelper(EDelayedRegisterRunPhase::StartOfEnginePreInit,
	[] { FDeviceProfileTextureLODSettings::Get().Bind(); });

UTextureLODSettings* UTextureLODSettings::GetForDeviceProfile(const UDeviceProfile& Profile)
{
	const UDeviceProfile* SettingsProfile = &Profile;
#if ALLOW_OTHER_PLATFORM_CONFIG
	if (const UDeviceProfile* Redirect = Profile.GetPreviewProfileRedirect())
	{
		SettingsProfile = Redirect;
	}
#endif
	return FDeviceProfileTextureLODSettings::Get().Find(*SettingsProfile);
}

UTextureLODSettings* UTextureLODSettings::GetActive()
{
	return FDeviceProfileTextureLODSettings::Get().GetActive();
}

#if WITH_EDITOR
UTextureLODSettings* UTextureLODSettings::FindInDeviceProfile(const UDeviceProfile& Profile)
{
	// Load names the settings after their profile, inside it
	return FindObjectFast<UTextureLODSettings>(const_cast<UDeviceProfile*>(&Profile), Profile.GetFName());
}

UTextureLODSettings::FOnDeviceProfileSettingsLoaded& UTextureLODSettings::OnDeviceProfileSettingsLoaded()
{
	static FOnDeviceProfileSettingsLoaded Delegate;
	return Delegate;
}
#endif

const UDeviceProfile* UTextureLODSettings::GetDeviceProfile() const
{
	return Cast<UDeviceProfile>(GetOuter());
}

void UTextureLODSettings::OverridePerObjectConfigSection(FString& SectionName)
{
	if (const UDeviceProfile* Profile = GetDeviceProfile())
	{
		SectionName = Profile->GetName() + TEXT(" ") + UDeviceProfile::StaticClass()->GetName();
	}
}

const TCHAR* UTextureLODSettings::GetConfigOverridePlatform() const
{
	const UDeviceProfile* Profile = GetDeviceProfile();
	return Profile ? Profile->GetConfigOverridePlatform() : Super::GetConfigOverridePlatform();
}

void UTextureLODSettings::ValidateTextureLODGroups(const UTextureLODSettings* Parent)
{
	// Ensure the Texture LOD Groups are in order of TextureGroup Enum
	TextureLODGroups.Sort([]
		(const FTextureLODGroup& Lhs, const FTextureLODGroup& Rhs)
		{
			return (int32)Lhs.Group < (int32)Rhs.Group;
		}
	);

	// Make sure every Texture Group has an entry, any that aren't specified for this profile should use it's parents values, or the defaults.
	for (int32 GroupId = 0; GroupId < (int32)TEXTUREGROUP_MAX; ++GroupId)
	{
		if (TextureLODGroups.Num() < (GroupId + 1) || TextureLODGroups[GroupId].Group > GroupId)
		{
			if (Parent && (Parent->TextureLODGroups.Num() > GroupId))
			{
				TextureLODGroups.Insert(Parent->TextureLODGroups[GroupId], GroupId);
			}
			else
			{
				TextureLODGroups.Insert(FTextureLODGroup(), GroupId);
			}

			TextureLODGroups[GroupId].Group = (TextureGroup)GroupId;
		}
	}

#define SETUPLODGROUP(GroupId) SetupLODGroup(GroupId);
	FOREACH_ENUM_TEXTUREGROUP(SETUPLODGROUP)
#undef SETUPLODGROUP

	// Propagate value from parent if the property isn't set.
	if (Parent && (TextureGroupOptionalQualityLevel == -1))
	{
		TextureGroupOptionalQualityLevel = Parent->TextureGroupOptionalQualityLevel;
	}
}

/**
 * Returns the texture group names, sorted like enum.
 *
 * @return array of texture group names
 */
TArray<FString> UTextureLODSettings::GetTextureGroupNames()
{
	// no need for this to be FString, could be TCHAR *
	TArray<FString> TextureGroupNames;

	// TEXTUREGROUP_MAX is not actually Max, it's count
	TextureGroupNames.Reserve(TEXTUREGROUP_MAX);

#define GROUPNAMES(g) TextureGroupNames.Emplace(TEXT(#g));
	FOREACH_ENUM_TEXTUREGROUP(GROUPNAMES)
#undef GROUPNAMES

	check( TextureGroupNames.Num() == TEXTUREGROUP_MAX );

	return TextureGroupNames;
}

void UTextureLODSettings::SetupLODGroup(int32 GroupId)
{
	TextureLODGroups[GroupId].SetupGroup();
}

int32 UTextureLODSettings::CalculateLODBias(int32 Width, int32 Height, int32 MinSize, int32 MaxSize, int32 LODGroup, int32 LODBias, int32 NumCinematicMipLevels, TextureMipGenSettings InMipGenSetting, bool bVirtualTexture, bool bCurrentlyStreamableTexture) const
{	
	checkf(LODGroup < TextureLODGroups.Num(), TEXT("A texture had passed a bad LODGroup to UTextureLODSettings::CalculateLODBias (%d, out of %d groups). This code does not have the texture name. The LODSettings object is '%s'"), LODGroup, TextureLODGroups.Num(), *GetPathName());

	// Find LOD group.
	const FTextureLODGroup& LODGroupInfo = TextureLODGroups[LODGroup];

	// Note: MaxLODSize sort of acts like a max texture size limit
	//	but it isn't really a good way to limit texture size
	// because there are various ways in which it can be ignored
	// eg. on textures set to NoMipmaps

	// Test to see if we have no mip generation as in which case the LOD bias will be ignored
	// VTs don't respect NoMipmaps, mips are required for VTs
	const TextureMipGenSettings FinalMipGenSetting = (InMipGenSetting == TMGS_FromTextureGroup) ? (TextureMipGenSettings)LODGroupInfo.MipGenSettings : InMipGenSetting;
	if ( !bVirtualTexture && FinalMipGenSetting == TMGS_NoMipmaps )
	{
		return 0;
	}

	// Calculate maximum number of miplevels.
	if (MaxSize > 0)
	{
		Width = FMath::Min(Width, MaxSize);
		Height = FMath::Min(Height, MaxSize);
	}

	// Don't let the LOD remove ALL mips
	int32 TextureMaxLOD = FImageCoreUtils::GetMipCountFromDimensions(Width, Height, 0, false) - 1;


	// Calculate LOD bias.
	int32 UsedLODBias = 0;
	if (!bVirtualTexture)
	{
		// VT doesn't support cinematic mips
		UsedLODBias += NumCinematicMipLevels;
	}
	if (!FPlatformProperties::RequiresCookedData())
	{
		// When cooking, LODBias and LODGroupInfo.LODBias are taken into account to strip the top mips.
		// Considering them again here would apply them twice.
		UsedLODBias	+= LODBias;
		UsedLODBias += bVirtualTexture ? LODGroupInfo.LODBias_VT : LODGroupInfo.LODBias;

		// GlobalTextureLODBias from cvar r.GlobalTextureLODBias
		//	only applied on non-cooked platforms (will apply when cooking)
		UsedLODBias += GlobalTextureLODBias;
	}
	
	if (LODGroup == TEXTUREGROUP_UI)
	{
		UsedLODBias += GUITextureLODBias;  
		// @todo Oodle : GUITextureLODBias is applied at both cook time & run time , which is screwy
		// -> this looks broken, probably should be inside the !RequiresCookedData
	}

	// Clamp the accumulated UsedLodBias to account for MinSize.
	if (MinSize > 0)
	{
		const int32 MaxLODBias = FMath::Max((int32)FMath::CeilLogTwo(FMath::Min(Width, Height)) - (int32)FMath::CeilLogTwo(MinSize), 0);
		UsedLODBias = FMath::Min(UsedLODBias, MaxLODBias);
	}

	// Min/Max LOD Size clamps the *LODBias*, not the actual texture LODs. Meaning:
	//	MaxLODSize caps the largest mip size.
	//	MinLODSize prevents LODBias from making the largest mip smaller than the given value. Does *not*
	//	affect the size of the smallest mip. Almost never used.
	int32 MaxLODSize = LODGroupInfo.MaxLODSize;
	if (!GIsEditor || TextureQualitySettingsAffectEditor)
	{
		// Non-streamable textures effectively bake in the bias once created and don't respond to changes, which means we can't apply bias that can change at runtime
		if (bCurrentlyStreamableTexture && !bVirtualTexture && TextureGroupQualityLevel >= 0 && TextureGroupQualityLevel < 4)
		{
			int32 QualityLevel = TextureGroupQualityLevel;
			if (TextureGroupMaxQualityLevel >= 0)
			{
				QualityLevel = FMath::Min(QualityLevel, TextureGroupMaxQualityLevel);
			}

			int32 MaxSizes[4];
			LODGroupInfo.ComputeMaxSizesForQualityLevels(MaxSizes);
			if (MaxSizes[QualityLevel] != -1)
			{
				MaxLODSize = MaxSizes[QualityLevel];
			}
		}
	}

	int32 MinLOD = FMath::CeilLogTwo(LODGroupInfo.MinLODSize);
	int32 MaxLOD = FMath::CeilLogTwo(MaxLODSize);

	if (bVirtualTexture)
	{
		// Virtual textures have no MinLOD and a specific MaxLOD setting.
		MinLOD = 0;
		MaxLOD = LODGroupInfo.MaxLODSize_VT > 0 ? FMath::CeilLogTwo(LODGroupInfo.MaxLODSize_VT) : TextureMaxLOD;
	}

	int32 WantedMaxLOD	= FMath::Clamp( TextureMaxLOD - UsedLODBias, MinLOD, MaxLOD );
	WantedMaxLOD		= FMath::Clamp( WantedMaxLOD, 0, TextureMaxLOD );
	UsedLODBias			= TextureMaxLOD - WantedMaxLOD;

	return UsedLODBias;
}

int32 UTextureLODSettings::CalculateNumOptionalMips(int32 LODGroup, const int32 Width, const int32 Height, const int32 NumMips, const int32 MinMipToInline, TextureMipGenSettings InMipGenSetting) const
{
	// shouldn't need to call this client side, this is calculated at save texture time
	check( FPlatformProperties::RequiresCookedData() == false);

	const FTextureLODGroup& LODGroupInfo = TextureLODGroups[LODGroup];

	const TextureMipGenSettings& FinalMipGenSetting = (InMipGenSetting == TMGS_FromTextureGroup) ? (TextureMipGenSettings)LODGroupInfo.MipGenSettings : InMipGenSetting;
	if ( FinalMipGenSetting == TMGS_NoMipmaps)
	{
		return 0;
	}

	int32 OptionalMaxLODSize = LODGroupInfo.OptionalMaxLODSize;
	if (TextureGroupOptionalQualityLevel >= 0 && TextureGroupOptionalQualityLevel < 4)
	{
		int32 MaxSizes[4];
		LODGroupInfo.ComputeMaxSizesForQualityLevels(MaxSizes);
		if (MaxSizes[TextureGroupOptionalQualityLevel] != -1)
		{
			OptionalMaxLODSize = MaxSizes[TextureGroupOptionalQualityLevel];
		}
	}

	int32 OptionalLOD = FMath::Min<int32>(FMath::CeilLogTwo(OptionalMaxLODSize) + 1, NumMips);

	// "MinMipToInline" actually comes from NumNonStreaming
	//  this ensures that optional mips are always streaming mips
	//  also streaming mips are always compression block sized aligned, therefore optional mips are too

	int32 NumOptionalMips = FMath::Min(NumMips - (OptionalLOD - LODGroupInfo.OptionalLODBias), MinMipToInline);
	return NumOptionalMips;
}

/**
* TextureLODGroups access with bounds check
*
* @param   GroupIndex      usually from Texture.LODGroup
* @return                  A handle to the indexed LOD group. 
*/
FTextureLODGroup& UTextureLODSettings::GetTextureLODGroup(TextureGroup GroupIndex)
{
	check(GroupIndex >= 0 && GroupIndex < TEXTUREGROUP_MAX);
	return TextureLODGroups[GroupIndex];
}

/**
* TextureLODGroups access with bounds check
*
* @param   GroupIndex      usually from Texture.LODGroup
* @return                  A handle to the indexed LOD group.
*/
const FTextureLODGroup& UTextureLODSettings::GetTextureLODGroup(TextureGroup GroupIndex) const
{
	check(GroupIndex >= 0 && GroupIndex < TEXTUREGROUP_MAX);
	return TextureLODGroups[GroupIndex];
}

/**
 * Returns the LODGroup mip gen settings
 *
 * @param	InLODGroup		The LOD Group ID 
 * @return	TextureMipGenSettings for lod group
 */
const TextureMipGenSettings UTextureLODSettings::GetTextureMipGenSettings(int32 InLODGroup) const
{
	return TextureLODGroups[InLODGroup].MipGenSettings;
}

ETextureSamplerFilter UTextureLODSettings::GetSamplerFilter(int32 InLODGroup) const
{
	return TextureLODGroups[InLODGroup].Filter;
}
