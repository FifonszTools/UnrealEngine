// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

namespace UE::ToolsetRegistry::Private
{
	/** Lets CreateSkill and UpdateSkill write the Skills/<name>/SKILL.md bundles of enabled, mounted plugins and of the project. Game thread. */
	void StartMarkdownSkillWriter();

	/** Withdraws the writer, after which both tools refuse skill:// paths. Game thread. */
	void StopMarkdownSkillWriter();
}
