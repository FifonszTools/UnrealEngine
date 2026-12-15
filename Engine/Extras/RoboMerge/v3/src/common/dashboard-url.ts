// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/** Dashboard link to a bot's tab, scrolled to a node's row or one of its edge rows.
 * The dashboard reads it as #BOT/NODE/EDGE (see boilerplate.js parseDashboardHash). */
export function makeDashboardUrl(externalUrl: string, bot: string, node?: string, edge?: string) {
	let hash = encodeURIComponent(bot)
	if (node) {
		hash += '/' + encodeURIComponent(node)
		if (edge) {
			hash += '/' + encodeURIComponent(edge)
		}
	}
	return `${externalUrl}#${hash}`
}
