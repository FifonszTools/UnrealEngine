// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// RUN: clang++ -fautortfm -fno-exceptions %linux_x64_options -S -emit-llvm -O3 -o - %s | FileCheck %s %filecheck_options
// RUN: clang++ -fautortfm -fno-exceptions %linux_aarch64_options -S -emit-llvm -O3 -o - %s | FileCheck %s %filecheck_options
// RUN: clang-cl %windows_options -fautortfm /c -Xclang -emit-llvm /O2 /Fo%t_win.ll %s && FileCheck %s %filecheck_options --input-file=%t_win.ll

// Closed code compares the requested status with autortfm_status_on_track.
// Open code keeps the runtime query.

#include "AutoRTFM.h"

extern "C" void Expensive();

// CHECK-LABEL: define {{.*}}i1 @IsIdleQuery()
// CHECK: call {{.*}}i1 @autortfm_is_context_status(i32 noundef 0)
// CHECK-LABEL: define {{.*}}i1 @__RTFM.IsIdleQuery()
// CHECK-NOT: @autortfm_is_context_status
// CHECK-NOT: @"__RTFM.$lookup.autortfm_is_context_status"
// CHECK: ret i1 false
extern "C" bool IsIdleQuery() { return AutoRTFM::IsIdle(); }

// CHECK-LABEL: define {{.*}}i1 @__RTFM.IsCommittingQuery()
// CHECK-NOT: @autortfm_is_context_status
// CHECK: ret i1 false
extern "C" bool IsCommittingQuery() { return AutoRTFM::IsCommitting(); }

// CHECK-LABEL: define {{.*}}i1 @__RTFM.IsAbortingQuery()
// CHECK-NOT: @autortfm_is_context_status
// CHECK: ret i1 false
extern "C" bool IsAbortingQuery() { return AutoRTFM::IsAborting(); }

// CHECK-LABEL: define {{.*}}i1 @__RTFM.IsOnTrackQuery()
// CHECK-NOT: @autortfm_is_context_status
// CHECK: ret i1 true
extern "C" bool IsOnTrackQuery() { return autortfm_is_context_status(autortfm_status_on_track); }

// CHECK-LABEL: define {{.*}}@__RTFM.IsStatusVar(
// CHECK-NOT: @autortfm_is_context_status
// CHECK: icmp eq i32 %{{.*}}, 1
extern "C" bool IsStatusVar(autortfm_context_status S) { return autortfm_is_context_status(S); }

// The guard returns unconditionally in the closed clone, making Expensive() unreachable.
// CHECK-LABEL: define {{.*}}void @EarlyOutIfNotIdle()
// CHECK: call void @Expensive()
// CHECK-LABEL: define {{.*}}void @__RTFM.EarlyOutIfNotIdle()
// CHECK-NOT: @Expensive
// CHECK-NOT: @"__RTFM.$lookup.Expensive"
// CHECK: ret void
extern "C" void EarlyOutIfNotIdle()
{
	if (!AutoRTFM::IsIdle())
	{
		return;
	}
	Expensive();
}
