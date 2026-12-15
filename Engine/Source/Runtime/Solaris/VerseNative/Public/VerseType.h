// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "VerseVM/VVMNativeType.h"

namespace verse
{

using type = ::Verse::FNativeType;

using castable_type = ::Verse::FNativeCastableType;

using concrete_type = ::Verse::FNativeConcreteType;

using castable_concrete_type = ::Verse::FNativeCastableConcreteType;

template<class T>
using subtype = ::Verse::TNativeSubtype<T>;

template<class T>
using castable_subtype = ::Verse::TNativeCastableSubtype<T>;

template<class T>
using concrete_subtype = ::Verse::TNativeConcreteSubtype<T>;

template <typename T>
using castable_concrete_subtype = ::Verse::TNativeCastableConcreteSubtype<T>;

using EDefaultConstructNativeType = ::Verse::EDefaultConstructNativeType;
}
