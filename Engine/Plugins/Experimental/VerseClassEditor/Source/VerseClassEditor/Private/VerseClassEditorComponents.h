// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

namespace UE::A2UI
{
	class FA2UICatalog;
}

namespace UE::VerseClassEditor
{
	/**
	 * Adds the editor's own component types to a catalog of its surface:
	 *
	 * VerseCodeEditor {filePath, classPath, readOnly, hasFile, text} is a view of the Verse source document of the file at
	 * filePath, shared with every other view of that file, scrolled to the declaration of the class at classPath.
	 * Without a file that can be opened, when readOnly or when hasFile is false, it shows text and cannot be typed in.
	 */
	void RegisterComponents(UE::A2UI::FA2UICatalog& Catalog);
}
