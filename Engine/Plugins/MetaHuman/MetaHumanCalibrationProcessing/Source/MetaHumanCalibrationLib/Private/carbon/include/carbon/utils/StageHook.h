// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/Common.h>

#include <atomic>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

//! A stage callback; name is the stage's string literal.
using StageHook = void (*)(const char* name);

/**
    Optional callbacks at the start and end of a named stage, so a host application can time titan's stages in its
    own profiler. Both are null unless the host sets them; the stage names must be string literals. A host may set or
    clear them while stages run on other threads: a stage calls begin only when both are set, and then ends with the
    end it saw at its start, so the host's functions must stay callable after they are cleared.
 */
struct StageHooks
{
    std::atomic<StageHook> begin{ nullptr };
    std::atomic<StageHook> end{ nullptr };
};

//! The process-wide hooks.
inline StageHooks& GlobalStageHooks()
{
    static StageHooks hooks;
    return hooks;
}

/**
    Calls the stage hooks at construction and destruction. Use CARBON_STAGE.
 */
class StageScope
{
public:
    explicit StageScope(const char* name) : m_name(name)
    {
        const StageHook begin = GlobalStageHooks().begin.load();
        const StageHook end = GlobalStageHooks().end.load();
        if (begin != nullptr && end != nullptr)
        {
            m_end = end;
            begin(m_name);
        }
    }

    ~StageScope()
    {
        if (m_end != nullptr)
        {
            m_end(m_name);
        }
    }

    StageScope(const StageScope&) = delete;
    StageScope& operator=(const StageScope&) = delete;

private:
    const char* m_name;
    //! The end hook to call, captured with the begin call; null when begin was not called.
    StageHook m_end = nullptr;
};

CARBON_NAMESPACE_END(TITAN_NAMESPACE)

#define CARBON_STAGE_JOIN_INNER(a, b) a##b
#define CARBON_STAGE_JOIN(a, b) CARBON_STAGE_JOIN_INNER(a, b)
//! Marks the enclosing scope as a named stage for the host's profiler; name must be a string literal.
#define CARBON_STAGE(name) ::TITAN_NAMESPACE::StageScope CARBON_STAGE_JOIN(carbonStage_, __LINE__)(name)
