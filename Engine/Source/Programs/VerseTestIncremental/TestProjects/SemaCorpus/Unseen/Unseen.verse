# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Package Unseen, which no package depends on. Its members are in the module around Main's root module, where those of package Digest are. Each has the name of a definition Main sees, of Digest or of Main itself: Main/009_PackageVisibility.verse and Main/003_DigestMembers.verse name them, and mean the one Main sees.

# Names package Digest defines in this module
digest_class<public> := class{}
digest_alias<public> := float
DigestModule<public> := class{}

# Names Main defines in its root module
visibility_class<public> := class{}
visibility_alias<public> := float
VisibilityModule<public> := module:
    visibility_inner<public> := class{}
