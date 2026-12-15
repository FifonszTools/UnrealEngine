// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// A conflicted .ini, .uproject or .uplugin merged by its structure rather than by line: an .ini by section and
// key, a descriptor by JSON key and by Name in its lists. p4 conflicts on edits to neighbouring lines that
// change different settings; this keeps both sides' changes. Anything both sides changed, a list both sides
// reordered, or a place where both sides edited the same line, leaves the file to a person.

import { promises as fs } from 'fs'
import { ConflictedResolveNFile } from '../common/perforce'
import { newDefects } from './json-merge-check'

export const STRUCTURED_FILE = /\.(ini|uproject|uplugin)$/i

export type StructuredMerge = { merged: string } | { decline: string }

// What the pass needs from Perforce, for the merge's changelist
export interface StructuredMergeOps {
	// file#rev each file's resolve merges from, by client file
	bases(clientFiles: string[]): Promise<Map<string, string>>
	// head and opened file types, and depot path, by client file
	types(clientFiles: string[]): Promise<Map<string, { headType: string, type: string, depotFile: string }>>
	// a revision's bytes, as the workspace would have them on disk
	print(path: string): Promise<Buffer>
	// resolve -af: the file takes the merge's integration record
	acceptMerged(clientFiles: string[]): Promise<void>
	// reopen for edit, so the file can be written
	edit(clientFiles: string[]): Promise<void>
}

export type StructuredMergeOutcome =
	| { outcome: 'merged', depotFiles: string[] }
	| { outcome: 'declined' }	// nothing was changed
	| { outcome: 'failed', error: unknown }	// the changelist was changed part way

const PLAIN_TEXT = /^text(\+\w*)?$/

// Merges every conflict of a merge by structure, or none: any file it can't merge, or any read that fails,
// leaves the merge's changelist as it was. Each file must be a plain text .ini, .uproject or .uplugin with a
// three-way text conflict.
export async function mergeConflictsByStructure(conflicts: ConflictedResolveNFile[], ops: StructuredMergeOps): Promise<StructuredMergeOutcome> {
	if (conflicts.length === 0 || conflicts.some(file => file.resolveType !== 'content' || file.contentResolveType !== '3waytext'
		|| !STRUCTURED_FILE.test(file.clientFile))) {
		return { outcome: 'declined' }
	}
	const clientFiles = conflicts.map(file => file.clientFile)
	let found: ({ clientFile: string, depotFile: string, merged: string } | null)[]
	try {
		const [types, bases] = await Promise.all([ops.types(clientFiles), ops.bases(clientFiles)])
		found = await Promise.all(conflicts.map(async file => {
			const type = types.get(file.clientFile)
			const base = bases.get(file.clientFile)
			if (!type || !PLAIN_TEXT.test(type.headType) || type.type !== type.headType || !base) {
				return null
			}
			// yours is on disk: integrate -v writes a file that needs a resolve, and resolve -am leaves a conflict as it is
			const sides = await Promise.all([ops.print(base), ops.print(`${file.fromFile}#${file.endFromRev}`), fs.readFile(file.clientFile)])
			const [baseText, theirs, yours] = sides.map(utf8)
			if (baseText === null || theirs === null || yours === null) {
				return null
			}
			const result = structuredMerge(file.clientFile, baseText, theirs, yours)
			return 'merged' in result ? { clientFile: file.clientFile, depotFile: type.depotFile, merged: result.merged } : null
		}))
	}
	catch {
		return { outcome: 'declined' }
	}
	const merges = found.filter(merge => merge !== null)
	if (merges.length < found.length) {
		return { outcome: 'declined' }
	}
	try {
		await ops.acceptMerged(clientFiles)
		await ops.edit(clientFiles)
		for (const merge of merges) {
			const bytes = Buffer.from(merge.merged, 'utf8')
			await fs.writeFile(merge.clientFile, bytes)
			if (!(await fs.readFile(merge.clientFile)).equals(bytes)) {
				throw new Error(`${merge.depotFile} did not read back as written`)
			}
		}
	}
	catch (error) {
		return { outcome: 'failed', error }
	}
	return { outcome: 'merged', depotFiles: merges.map(merge => merge.depotFile) }
}

const BOM = String.fromCharCode(0xFEFF)

// the text of bytes that are UTF-8 (a BOM kept), or null: other bytes wouldn't be written back as they were
function utf8(bytes: Buffer): string | null {
	try {
		return new TextDecoder('utf-8', { fatal: true, ignoreBOM: true }).decode(bytes)
	}
	catch {
		return null
	}
}

// base, theirs (the source) and yours (the target), as the workspace has them on disk
export function structuredMerge(path: string, base: string, theirs: string, yours: string): StructuredMerge {
	const ext = (/\.([^./]+)$/.exec(path) || ['', ''])[1].toLowerCase()
	if (ext !== 'ini' && ext !== 'uproject' && ext !== 'uplugin') {
		return { decline: 'not an .ini, .uproject or .uplugin' }
	}
	if (sameLineEdited(base, theirs, yours)) {
		return { decline: 'both sides edited the same line' }
	}
	const result = ext === 'ini' ? mergeIniText(base, theirs, yours) : jsonMerge3(base, theirs, yours)
	if ('decline' in result) {
		return result
	}
	if (markers(result.merged) > Math.max(markers(theirs), markers(yours))) {
		return { decline: 'the result has conflict markers' }
	}
	if (ext !== 'ini' && newDefects(result.merged, yours, theirs, true).length > 0) {
		return { decline: 'the result has a defect neither side has' }
	}
	return result
}

const lines = (text: string) => text.replace(/\r\n/g, '\n').split('\n')

const markers = (text: string) => lines(text).filter(line => /^(>>>> ORIGINAL|==== THEIRS|==== YOURS|<<<<|<<<<<<<|=======|>>>>>>>)/.test(line)).length

// ---------- line diff and three-way merge ----------

interface Hunk {
	// [oStart, oEnd) of the old lines is replaced by [nStart, nEnd) of the new
	oStart: number
	oEnd: number
	nStart: number
	nEnd: number
}

// past this many edits Myers' search costs too much: split on lines unique to both sides instead
const MAX_EDITS = 1000

function diff(a: string[], b: string[]): Hunk[] {
	const ids = new Map<string, number>()
	const id = (s: string) => { let v = ids.get(s); if (v === undefined) { v = ids.size; ids.set(s, v) } return v }
	const x = Int32Array.from(a, id)
	const y = Int32Array.from(b, id)
	const pairs: [number, number][] = []
	match(x, y, 0, x.length, 0, y.length, pairs)
	const hunks: Hunk[] = []
	let i = 0, j = 0
	for (const [pi, pj] of [...pairs, [x.length, y.length] as [number, number]]) {
		if (pi > i || pj > j) hunks.push({ oStart: i, oEnd: pi, nStart: j, nEnd: pj })
		i = pi + 1
		j = pj + 1
	}
	return hunks
}

// matched index pairs of x[xlo, xhi) and y[ylo, yhi), appended in order
function match(x: Int32Array, y: Int32Array, xlo: number, xhi: number, ylo: number, yhi: number, out: [number, number][]): void {
	const head: [number, number][] = []
	while (xlo < xhi && ylo < yhi && x[xlo] === y[ylo]) head.push([xlo++, ylo++])
	const tail: [number, number][] = []
	while (xlo < xhi && ylo < yhi && x[xhi - 1] === y[yhi - 1]) tail.push([--xhi, --yhi])
	out.push(...head)
	if (xlo < xhi && ylo < yhi) {
		const m = myers(x.subarray(xlo, xhi), y.subarray(ylo, yhi), MAX_EDITS)
		if (m) {
			for (const [i, j] of m) out.push([xlo + i, ylo + j])
		}
		else {
			let pi = xlo, pj = ylo
			for (const [i, j] of anchors(x, y, xlo, xhi, ylo, yhi)) {
				match(x, y, pi, i, pj, j, out)
				out.push([i, j])
				pi = i + 1
				pj = j + 1
			}
			// with no anchors nothing matches: the whole gap is replaced
			if (pi > xlo) match(x, y, pi, xhi, pj, yhi, out)
		}
	}
	out.push(...tail.reverse())
}

// lines once on each side, as pairs in order on both (the longest such run)
function anchors(x: Int32Array, y: Int32Array, xlo: number, xhi: number, ylo: number, yhi: number): [number, number][] {
	const cx = new Map<number, number>(), cy = new Map<number, number>(), py = new Map<number, number>()
	for (let i = xlo; i < xhi; i++) cx.set(x[i], (cx.get(x[i]) || 0) + 1)
	for (let j = ylo; j < yhi; j++) { cy.set(y[j], (cy.get(y[j]) || 0) + 1); py.set(y[j], j) }
	const cand: [number, number][] = []
	for (let i = xlo; i < xhi; i++) if (cx.get(x[i]) === 1 && cy.get(x[i]) === 1) cand.push([i, py.get(x[i])!])
	const tops: number[] = [], prev: number[] = new Array(cand.length).fill(-1)
	for (let k = 0; k < cand.length; k++) {
		let lo = 0, hi = tops.length
		while (lo < hi) { const mid = (lo + hi) >> 1; if (cand[tops[mid]][1] < cand[k][1]) lo = mid + 1; else hi = mid }
		if (lo > 0) prev[k] = tops[lo - 1]
		tops[lo] = k
	}
	const res: [number, number][] = []
	for (let k = tops.length ? tops[tops.length - 1] : -1; k >= 0; k = prev[k]) res.push(cand[k])
	return res.reverse()
}

// matched index pairs of a shortest edit script, or null past maxD edits
function myers(a: Int32Array, b: Int32Array, maxD: number): [number, number][] | null {
	const n = a.length, m = b.length
	if (!n || !m) return []
	const max = Math.min(n + m, maxD)
	const off = max + 1
	const v = new Int32Array(2 * max + 4)
	const trace: Int32Array[] = []
	let found = -1
	for (let d = 0; d <= max && found < 0; d++) {
		trace.push(v.slice(off - d - 1, off + d + 2))
		for (let k = -d; k <= d; k += 2) {
			let x = (k === -d || (k !== d && v[off + k - 1] < v[off + k + 1])) ? v[off + k + 1] : v[off + k - 1] + 1
			let y = x - k
			while (x < n && y < m && a[x] === b[y]) { x++; y++ }
			v[off + k] = x
			if (x >= n && y >= m) { found = d; break }
		}
	}
	if (found < 0) return null
	// walk back through the saved frontiers; trace[d] holds v before step d, indexed from k = -d - 1
	const pairs: [number, number][] = []
	let x = n, y = m
	for (let d = found; d > 0; d--) {
		const prevV = trace[d]
		const at = (k: number) => prevV[k + d + 1]
		const k = x - y
		const down = k === -d || (k !== d && at(k - 1) < at(k + 1))
		const pk = down ? k + 1 : k - 1
		const px = at(pk), py = px - pk
		const sx = down ? px : px + 1
		while (x > sx && y > sx - k) { x--; y--; pairs.push([x, y]) }
		x = px
		y = py
	}
	while (x > 0 && y > 0) { x--; y--; pairs.push([x, y]) }
	return pairs.reverse()
}

interface Conflict {
	oStart: number
	oEnd: number
	aStart: number
	aEnd: number
	bStart: number
	bEnd: number
	o: string[]
	a: string[]
	b: string[]
}

type Chunk = { ok: string[] } | { conflict: Conflict }

// Strict: changes that touch conflict, as diff3 does. Loose: only overlapping changes, or two insertions at one
// point, conflict.
function touches(s1: number, e1: number, s2: number, e2: number, strict: boolean): boolean {
	if (strict) return s2 <= e1 && s1 <= e2
	if (s1 === e1 || s2 === e2) return s2 <= e1 && s1 <= e2
	return s2 < e1 && s1 < e2
}

// three-way merge of sequences: base o, theirs a, yours b
function diff3(o: string[], a: string[], b: string[], strict: boolean): Chunk[] {
	const all = [
		...diff(o, a).map(h => ({ h, side: 'a' as const })),
		...diff(o, b).map(h => ({ h, side: 'b' as const })),
	].sort((x, y) => x.h.oStart - y.h.oStart || x.h.oEnd - y.h.oEnd)
	const chunks: Chunk[] = []
	const push = (ls: string[]) => {
		if (!ls.length) return
		const last = chunks[chunks.length - 1]
		if (last && 'ok' in last) last.ok.push(...ls)
		else chunks.push({ ok: [...ls] })
	}
	let pos = 0
	let i = 0
	while (i < all.length) {
		const group = [all[i]]
		const rs = all[i].h.oStart
		let re = all[i].h.oEnd
		let j = i + 1
		// a hunk joins the region when it touches a hunk of the other side in it
		while (j < all.length && (group.some(g => g.side !== all[j].side && touches(g.h.oStart, g.h.oEnd, all[j].h.oStart, all[j].h.oEnd, strict))
			|| all[j].h.oStart < re)) {
			group.push(all[j])
			re = Math.max(re, all[j].h.oEnd)
			j++
		}
		push(o.slice(pos, rs))
		const as = group.filter(g => g.side === 'a').map(g => g.h)
		const bs = group.filter(g => g.side === 'b').map(g => g.h)
		const span = (hs: Hunk[]): [number, number] | null => hs.length
			? [hs[0].nStart - (hs[0].oStart - rs), hs[hs.length - 1].nEnd + (re - hs[hs.length - 1].oEnd)]
			: null
		const sa = span(as), sb = span(bs)
		if (!sa || !sb) {
			const [s, e] = (sa || sb)!
			push((sa ? a : b).slice(s, e))
		}
		else {
			const ca = a.slice(sa[0], sa[1]), cb = b.slice(sb[0], sb[1])
			if (ca.length === cb.length && ca.every((l, k) => l === cb[k])) push(ca)
			else chunks.push({ conflict: { oStart: rs, oEnd: re, aStart: sa[0], aEnd: sa[1], bStart: sb[0], bEnd: sb[1], o: o.slice(rs, re), a: ca, b: cb } })
		}
		pos = re
		i = j
	}
	push(o.slice(pos))
	return chunks
}

// Whether a conflict region has both sides changing the same line of the base: a choice for a person, not
// changes to tell apart by key
function sameLineEdited(base: string, theirs: string, yours: string): boolean {
	return diff3(lines(base), lines(theirs), lines(yours), true).some(chunk => {
		if (!('conflict' in chunk)) {
			return false
		}
		const { o, a, b } = chunk.conflict
		if (!o.length) {
			return false
		}
		for (const x of diff(o, a)) {
			for (const y of diff(o, b)) {
				const xi = x.oStart === x.oEnd, yi = y.oStart === y.oEnd
				if (xi && yi) continue
				const overlap = xi ? x.oStart > y.oStart && x.oStart < y.oEnd
					: yi ? y.oStart > x.oStart && y.oStart < x.oEnd
					: x.oStart < y.oEnd && y.oStart < x.oEnd
				if (overlap) return true
			}
		}
		return false
	})
}

// ---------- ordered list merge by identity ----------

type Res<T> = { value: T } | { conflict: string }

// Yours' order; theirs' additions after their nearest preceding surviving neighbour in theirs; an item either
// side removed is removed, unless the other side changed it.
function mergeOrder(base: string[], theirs: string[], yours: string[], changedT: Set<string>, changedY: Set<string>): Res<string[]> {
	const bs = new Set(base), ts = new Set(theirs), ys = new Set(yours)
	for (const id of base) {
		if (!ts.has(id) && changedY.has(id)) return { conflict: `theirs removed ${id} that yours changed` }
		if (!ys.has(id) && changedT.has(id)) return { conflict: `yours removed ${id} that theirs changed` }
	}
	const out = yours.filter(id => ts.has(id) || !bs.has(id))
	for (let i = 0; i < theirs.length; ++i) {
		const id = theirs[i]
		if (bs.has(id) || ys.has(id)) continue
		// after the nearest preceding item of theirs that survives; when the nearest base item before it was
		// removed, before the nearest following survivor instead, else at the end
		let at = -2
		for (let j = i - 1; j >= 0; --j) {
			const k = out.indexOf(theirs[j])
			if (k >= 0) { at = k; break }
			if (bs.has(theirs[j])) break
		}
		if (at === -2 && i > 0 && theirs.slice(0, i).some(x => bs.has(x))) {
			let before = -1
			for (let j = i + 1; j < theirs.length && before < 0; ++j) if (bs.has(theirs[j])) before = out.indexOf(theirs[j])
			out.splice(before < 0 ? out.length : before, 0, id)
			continue
		}
		out.splice(at === -2 ? 0 : at + 1, 0, id)
	}
	return { value: out }
}

// ---------- .ini ----------

// A section is an ordered list of items. Item id: 'k:<key>' for a plain key, 'l:<line>' for array operations
// (+ - . ! prefixes) and any other line, with an occurrence number for repeats. Comments and blank lines are items.
type Item = { id: string, line: string }
type Ini = { order: string[], sections: Map<string, Item[]>, headers: Map<string, string> }

function parseIni(text: string): Ini {
	const ls = lines(text.startsWith(BOM) ? text.slice(1) : text)
	if (ls[ls.length - 1] === '') ls.pop()
	const ini: Ini = { order: [''], sections: new Map([['', []]]), headers: new Map() }
	let cur = ''
	const seenSec = new Map<string, number>()
	let seen = new Map<string, number>()
	for (const line of ls) {
		const h = line.match(/^\s*\[(.*)\]\s*$/)
		if (h) {
			const n = (seenSec.get(h[1]) || 0) + 1
			seenSec.set(h[1], n)
			cur = n > 1 ? `${h[1]}#${n}` : h[1]
			ini.order.push(cur)
			ini.sections.set(cur, [])
			ini.headers.set(cur, line)
			seen = new Map()
			continue
		}
		const kv = line.match(/^([A-Za-z0-9_.:\/()\[\] -]+?)\s*=/)
		let id = kv && !/^[+\-.!@*]/.test(line) ? 'k:' + kv[1].trim().toLowerCase() : 'l:' + line
		const n = (seen.get(id) || 0) + 1
		seen.set(id, n)
		if (n > 1) id = `${id}#${n}`
		ini.sections.get(cur)!.push({ id, line })
	}
	return ini
}

function mergeIni(b: Ini, t: Ini, y: Ini): Res<Ini> {
	const secChanged = (x: Ini, s: string) => {
		const xb = b.sections.get(s), xx = x.sections.get(s)
		return !xb || !xx || xb.length !== xx.length || xb.some((it, i) => it.line !== xx[i].line)
	}
	const changedT = new Set(b.order.filter(s => secChanged(t, s))), changedY = new Set(b.order.filter(s => secChanged(y, s)))
	const so = mergeOrder(b.order, t.order, y.order, changedT, changedY)
	if ('conflict' in so) return { conflict: so.conflict }
	const out: Ini = { order: [], sections: new Map(), headers: new Map([...b.headers, ...t.headers, ...y.headers]) }
	for (const s of so.value) {
		const ib = b.sections.get(s), it = t.sections.get(s), iy = y.sections.get(s)
		if (ib && !it && changedY.has(s) && iy) return { conflict: `[${s}] removed by theirs, changed by yours` }
		if (ib && !iy && changedT.has(s) && it) return { conflict: `[${s}] removed by yours, changed by theirs` }
		if (ib && (!it || !iy)) continue
		const bm = new Map((ib || []).map(i => [i.id, i.line])), tm = new Map((it || []).map(i => [i.id, i.line])), ym = new Map((iy || []).map(i => [i.id, i.line]))
		const cT = new Set([...bm.keys()].filter(k => tm.get(k) !== bm.get(k))), cY = new Set([...bm.keys()].filter(k => ym.get(k) !== bm.get(k)))
		for (const k of cT) if (cY.has(k) && tm.get(k) !== ym.get(k)) return { conflict: `[${s}] ${k} changed on both sides` }
		for (const k of tm.keys()) if (!bm.has(k) && ym.has(k) && tm.get(k) !== ym.get(k)) return { conflict: `[${s}] ${k} added differently on both sides` }
		// an unkeyed line (array operation) both sides replaced, each with its own lines
		const anchorOf = (side: string[]) => {
			const m = new Map<string, string>()
			let prev = '^'
			for (const id of side) { if (bm.has(id)) prev = id; else m.set(id, prev) }
			return m
		}
		const baseIds = [...bm.keys()]
		const prevInBase = (id: string) => { const i = baseIds.indexOf(id); return i > 0 ? baseIds[i - 1] : '^' }
		const aT = new Set(anchorOf([...tm.keys()]).values()), aY = new Set(anchorOf([...ym.keys()]).values())
		for (const k of baseIds) {
			if (k.startsWith('k:') || tm.has(k) || ym.has(k) || !bm.get(k)!.trim()) continue
			const p = prevInBase(k)
			if (aT.has(p) && aY.has(p)) return { conflict: `[${s}] ${k} replaced on both sides` }
		}
		// only keyed items change in place; other lines are their own identity
		const keyed = (x: Set<string>) => new Set([...x].filter(k => k.startsWith('k:')))
		const o = mergeOrder(baseIds, [...tm.keys()], [...ym.keys()], keyed(cT), keyed(cY))
		if ('conflict' in o) return { conflict: `[${s}] ${o.conflict}` }
		out.order.push(s)
		out.sections.set(s, o.value.map(id => ({ id, line: cT.has(id) && tm.has(id) ? tm.get(id)! : ym.has(id) ? ym.get(id)! : tm.get(id)! })))
	}
	return { value: out }
}

function iniLines(x: Ini): string[] {
	const out: string[] = []
	for (const s of x.order) {
		if (s !== '') out.push(x.headers.get(s) || `[${s.replace(/#\d+$/, '')}]`)
		for (const i of x.sections.get(s)!) out.push(i.line)
	}
	return out
}

function mergeIniText(base: string, theirs: string, yours: string): StructuredMerge {
	const m = mergeIni(parseIni(base), parseIni(theirs), parseIni(yours))
	if ('conflict' in m) {
		return { decline: m.conflict }
	}
	// the final newline as a three-way merge of its own, then yours' line endings and BOM
	const endsNl = (text: string) => /\n$/.test(text)
	const nl = endsNl(theirs) !== endsNl(base) ? endsNl(theirs) : endsNl(yours)
	const eol = yours.includes('\r\n') ? '\r\n' : '\n'
	return { merged: (yours.startsWith(BOM) ? BOM : '') + iniLines(m.value).join(eol) + (nl ? eol : '') }
}

// ---------- JSON (a descriptor) ----------
// Parsed keeping each value's place in the text, so whatever the merge leaves as yours keeps yours' text, and
// whatever it takes from theirs keeps theirs'. Lists of objects are matched by Name, lists of literals by value.

type Lit = { k: 'lit', raw: string, start: number, end: number }
type Obj = { k: 'obj', entries: { key: string, keyRaw: string, keyStart: number, val: Node }[], start: number, end: number }
type Arr = { k: 'arr', items: Node[], start: number, end: number }
type Node = Lit | Obj | Arr

type Parsed = { root: Node, text: string, comments: boolean }

class ParseError extends Error {
	constructor(message: string, readonly pos: number) { super(message) }
}

function parseJson(text: string): Parsed {
	let i = 0
	let comments = false
	const ws = () => {
		for (;;) {
			while (i < text.length && /\s/.test(text[i])) i++
			if (text.startsWith('//', i)) { comments = true; while (i < text.length && text[i] !== '\n') i++; continue }
			if (text.startsWith('/*', i)) {
				comments = true
				const e = text.indexOf('*/', i + 2)
				if (e < 0) throw new ParseError('unterminated comment', i)
				i = e + 2
				continue
			}
			return
		}
	}
	const str = (): string => {
		const s = i
		i++
		while (i < text.length && text[i] !== '"') {
			if (text[i] === '\\') i++
			else if (text[i] === '\n') throw new ParseError('newline in string', i)
			i++
		}
		if (i >= text.length) throw new ParseError('unterminated string', s)
		i++
		return text.slice(s, i)
	}
	const value = (): Node => {
		ws()
		const s = i
		const c = text[i]
		if (c === '{') {
			i++
			const entries: Obj['entries'] = []
			for (;;) {
				ws()
				if (text[i] === '}') { i++; break }
				if (entries.length) {
					if (text[i] !== ',') throw new ParseError('expected , or }', i)
					i++
					ws()
					if (text[i] === '}') { i++; break }
				}
				if (text[i] !== '"') throw new ParseError('expected key', i)
				const keyStart = i
				const keyRaw = str()
				let key: string
				try {
					key = JSON.parse(keyRaw)
				}
				catch {
					throw new ParseError('bad key', keyStart)
				}
				ws()
				if (text[i] !== ':') throw new ParseError('expected :', i)
				i++
				entries.push({ key, keyRaw, keyStart, val: value() })
			}
			return { k: 'obj', entries, start: s, end: i }
		}
		if (c === '[') {
			i++
			const items: Node[] = []
			for (;;) {
				ws()
				if (text[i] === ']') { i++; break }
				if (items.length) {
					if (text[i] !== ',') throw new ParseError('expected , or ]', i)
					i++
					ws()
					if (text[i] === ']') { i++; break }
				}
				items.push(value())
			}
			return { k: 'arr', items, start: s, end: i }
		}
		if (c === '"') { str(); return { k: 'lit', raw: text.slice(s, i), start: s, end: i } }
		const m = /^(-?\d+(\.\d+)?([eE][+-]?\d+)?|true|false|null)/.exec(text.slice(i, i + 64))
		if (!m) throw new ParseError('unexpected text', i)
		i += m[0].length
		return { k: 'lit', raw: m[0], start: s, end: i }
	}
	const root = value()
	ws()
	if (i < text.length) throw new ParseError('text after the root value', i)
	return { root, text, comments }
}

// a plain value for comparison: objects as ordered pairs, literals by their text
type Val = string | Val[] | { o: [string, Val][] }
function val(n: Node): Val {
	if (n.k === 'lit') return n.raw
	if (n.k === 'arr') return n.items.map(val)
	return { o: n.entries.map(e => [e.key, val(e.val)] as [string, Val]) }
}
const key = (v: unknown) => JSON.stringify(v)
// object keys in any order, list entries in order
function canon(v: Val): unknown {
	if (typeof v === 'string') return v
	if (Array.isArray(v)) return v.map(canon)
	return Object.fromEntries([...v.o].sort((a, b) => a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0).map(([k, x]) => [k, canon(x)]))
}
const sameVal = (a: Node | undefined, b: Node | undefined) => a === b || (!!a && !!b && key(canon(val(a))) === key(canon(val(b))))

// An entry's identity: an object's Name, a literal's text; a repeat is the second, third... of that id.
// Null when the list can't be keyed.
function entryIds(xs: Node[]): string[] | null {
	const ids: string[] = []
	for (const x of xs) {
		if (x.k === 'lit') ids.push('=' + x.raw)
		else if (x.k === 'obj') {
			const n = x.entries.find(e => e.key === 'Name')
			if (!n || n.val.k !== 'lit') return null
			ids.push('Name=' + n.val.raw)
		}
		else return null
	}
	const seen = new Map<string, number>()
	return ids.map(id => { const c = (seen.get(id) || 0) + 1; seen.set(id, c); return c > 1 ? id + '#' + c : id })
}

// what to write: a whole value from a side, or a rebuilt object or list
type Plan = { take: Node, side: 'a' | 'b' } | { obj: { keyRaw: string, p: Plan }[], like?: Node, likeO?: Obj, likeA?: Obj } | { arr: Plan[], like?: Node }
const CONFLICT = Symbol('conflict')
type R = Plan | undefined | typeof CONFLICT

// the merge in progress: why it declined, and the three texts (a = theirs, b = yours)
let why = ''
let T = { o: '', a: '', b: '' }
const text = (n: Node, side: 'o' | 'a' | 'b') => T[side].slice(n.start, n.end).replace(/\r\n/g, '\n')
const fail = (w: string): typeof CONFLICT => { why = why || w; return CONFLICT }

function m3(o: Node | undefined, a: Node | undefined, b: Node | undefined, path: string): R {
	// the same value, but each side changed its layout: merge inside it
	if (sameVal(a, o) && a && a.k === 'obj' && o && o.k === 'obj' && b && b.k === 'obj' && text(a, 'a') !== text(o, 'o') && text(b, 'b') !== text(o, 'o')) return mObj(o, a, b, path)
	if (sameVal(a, o)) return b && (a && o && text(b, 'b') === text(o, 'o') && text(a, 'a') !== text(o, 'o') ? { take: a, side: 'a' } : { take: b, side: 'b' })
	if (sameVal(b, o) || sameVal(a, b)) return a && (sameVal(a, b) && b ? { take: b, side: 'b' } : { take: a, side: 'a' })
	if (!o && a && b) return fail(`${path || '/'} added differently on both sides`)
	if (a && a.k === 'obj' && b && b.k === 'obj' && (!o || o.k === 'obj')) return mObj(o, a, b, path)
	if (a && a.k === 'arr' && b && b.k === 'arr' && (!o || o.k === 'arr')) return mArr(o, a, b, path)
	return fail(`${path || '/'} changed on both sides`)
}

// Order of the merged ids: a clean three-way merge of the id lists when there is one, else the side that reordered
// leads (yours if neither did) and the other side's new ids go after their neighbour, or in their sorted place
// when both lists are sorted
function order(ids: Set<string>, o: string[], a: string[], b: string[], path: string): string[] | typeof CONFLICT {
	const d = diff3(o, a, b, false)
	if (!d.some(c => 'conflict' in c)) {
		const seq = d.flatMap(c => 'ok' in c ? c.ok : [])
		if (seq.length === ids.size && seq.every(x => ids.has(x)) && new Set(seq).size === seq.length) return seq
	}
	const rel = (xs: string[], ys: string[]) => key(xs.filter(x => ys.includes(x))) === key(ys.filter(y => xs.includes(y)))
	const aMoved = !rel(o, a), bMoved = !rel(o, b)
	if (aMoved && bMoved && !rel(a, b)) return fail(`${path || '/'} reordered on both sides`)
	const [lead, other] = aMoved && !bMoved ? [a, b] : [b, a]
	const res = lead.filter(x => ids.has(x))
	const lc = (x: string) => x.toLowerCase()
	const isSorted = (xs: string[]) => xs.length > 2 && xs.every((x, j) => j === 0 || lc(xs[j - 1]) <= lc(x))
	const sorted = isSorted(res) && isSorted(other.filter(x => ids.has(x)))
	for (let j = 0; j < other.length; j++) {
		const x = other[j]
		if (!ids.has(x) || res.includes(x)) continue
		if (sorted) { const p = res.findIndex(y => lc(y) > lc(x)); res.splice(p < 0 ? res.length : p, 0, x); continue }
		let at = 0
		for (let k = j - 1; k >= 0; k--) { const p = res.indexOf(other[k]); if (p >= 0) { at = p + 1; break } }
		res.splice(at, 0, x)
	}
	return res
}

function mObj(o: Obj | undefined, a: Obj, b: Obj, path: string): R {
	const map = (n: Obj | undefined) => new Map((n ? n.entries : []).map(e => [e.key, e]))
	for (const n of [o, a, b]) if (n && map(n).size !== n.entries.length) return fail(`${path || '/'} has a repeated key`)
	const om = map(o), am = map(a), bm = map(b)
	const plans = new Map<string, Plan>()
	const raw = new Map<string, string>()
	for (const k of new Set([...om.keys(), ...am.keys(), ...bm.keys()])) {
		const r = m3(om.get(k) && om.get(k)!.val, am.get(k) && am.get(k)!.val, bm.get(k) && bm.get(k)!.val, path + '.' + k)
		if (r === CONFLICT) return CONFLICT
		if (r) { plans.set(k, r); raw.set(k, (bm.get(k) || am.get(k))!.keyRaw) }
	}
	const ks = order(new Set(plans.keys()), [...om.keys()], [...am.keys()], [...bm.keys()], path)
	if (ks === CONFLICT) return CONFLICT
	return { obj: ks.map(k => ({ keyRaw: raw.get(k)!, p: plans.get(k)! })), like: b, likeO: o, likeA: a }
}

function mArr(o: Arr | undefined, a: Arr, b: Arr, path: string): R {
	const oi = o ? entryIds(o.items) : [], ai = entryIds(a.items), bi = entryIds(b.items)
	const hasName = (n: Arr | undefined) => !!n && n.items.some(x => x.k === 'obj' && x.entries.some(e => e.key === 'Name'))
	if (!oi || !ai || !bi) return hasName(o) || hasName(a) || hasName(b) ? fail(`${path || '/'} has entries with no Name`) : mSeq(o, a, b, path)
	const om = new Map(oi.map((id, j) => [id, o!.items[j]])), am = new Map(ai.map((id, j) => [id, a.items[j]])), bm = new Map(bi.map((id, j) => [id, b.items[j]]))
	const plans = new Map<string, Plan>()
	for (const id of new Set([...oi, ...ai, ...bi])) {
		const r = m3(om.get(id), am.get(id), bm.get(id), `${path}[${id}]`)
		if (r === CONFLICT) return CONFLICT
		if (r) plans.set(id, r)
	}
	const ids = order(new Set(plans.keys()), oi, ai, bi, path)
	if (ids === CONFLICT) return CONFLICT
	return { arr: ids.map(id => plans.get(id)!), like: b }
}

// Lists with no entry identity: a three-way merge over whole entries. A region both sides changed merges only
// when each side edited the same number of entries in place; then those merge pairwise.
function mSeq(o: Arr | undefined, a: Arr, b: Arr, path: string): R {
	const h = (n: Node) => key(canon(val(n)))
	const os = o ? o.items : []
	const pick = new Map<string, Plan>()
	for (const x of a.items) pick.set(h(x), { take: x, side: 'a' })
	for (const x of b.items) pick.set(h(x), { take: x, side: 'b' })
	const out: Plan[] = []
	for (const c of diff3(os.map(h), a.items.map(h), b.items.map(h), false)) {
		if ('ok' in c) {
			for (const x of c.ok) {
				const p = pick.get(x)
				if (!p) return fail(`${path || '/'} lost an entry`)
				out.push(p)
			}
			continue
		}
		const k = c.conflict
		const n = k.oEnd - k.oStart
		if (!n || k.aEnd - k.aStart !== n || k.bEnd - k.bStart !== n) return fail(`${path || '/'} entries changed on both sides`)
		for (let j = 0; j < n; j++) {
			const r = m3(os[k.oStart + j], a.items[k.aStart + j], b.items[k.bStart + j], `${path}[${k.oStart + j}]`)
			if (r === CONFLICT) return CONFLICT
			if (r) out.push(r)
		}
	}
	return { arr: out, like: b }
}

type Style = { indent: string, colon: string, nl: string }
function style(t: string): Style {
	const ind = /\n([ \t]+)\S/.exec(t)
	const colon = /"\s*(:\s*)/.exec(t)
	return {
		indent: ind ? (ind[1][0] === '\t' ? '\t' : ind[1].length % 4 === 0 ? '    ' : ind[1].length % 2 === 0 ? '  ' : ind[1]) : '\t',
		colon: colon ? colon[1] : ': ',
		nl: t.includes('\r\n') ? '\r\n' : '\n'
	}
}

function render(p: Plan, depth: number, s: Style, texts: { a: string, b: string }, sa: Style): string {
	if ('take' in p) {
		let t = texts[p.side].slice(p.take.start, p.take.end)
		if (p.side === 'a') {
			// theirs' text in yours' line endings and indent
			t = t.replace(/\r?\n/g, s.nl)
			if (sa.indent !== s.indent) {
				t = t.split(s.nl).map(l => { let n = 0; while (l.startsWith(sa.indent, n * sa.indent.length)) n++; return s.indent.repeat(n) + l.slice(n * sa.indent.length) }).join(s.nl)
			}
		}
		return t
	}
	// a rebuilt object or list keeps yours' spacing around every entry it still has
	const tb = texts.b, like = p.like
	const oneLine = !!like && !tb.slice(like.start, like.end).includes('\n')
	const pad = s.indent.repeat(depth + 1), end = s.indent.repeat(depth)
	const dPre = oneLine ? ' ' : s.nl + pad
	// the text between the previous entry's comma (or the bracket) and this entry
	const between = (from: number, to: number, first: boolean) => { const t = tb.slice(from, to); return first ? t : t.slice(t.indexOf(',') + 1) }
	const pre = new Map<unknown, string>(), sep = new Map<string, string>()
	let tail: string | undefined
	if (like && like.k === 'obj' && 'obj' in p && like.entries.length) {
		like.entries.forEach((e, j) => {
			pre.set(e.key, between(j ? like.entries[j - 1].val.end : like.start + 1, e.keyStart, !j))
			sep.set(e.key, tb.slice(e.keyStart + e.keyRaw.length, e.val.start))
		})
		tail = tb.slice(like.entries[like.entries.length - 1].val.end, like.end - 1).replace(',', '')
	}
	if (like && like.k === 'arr' && 'arr' in p && like.items.length) {
		like.items.forEach((x, j) => pre.set(x, between(j ? like.items[j - 1].end : like.start + 1, x.start, !j)))
		tail = tb.slice(like.items[like.items.length - 1].end, like.end - 1).replace(',', '')
	}
	// a separator between key and value only theirs changed: theirs'
	if ('obj' in p && p.likeA) {
		const lf = (t: string) => t.replace(/\r\n/g, '\n')
		const seps = (n: Obj | undefined, t: string) => new Map((n ? n.entries : []).map(e => [e.key, lf(t.slice(e.keyStart + e.keyRaw.length, e.val.start))]))
		const so = seps(p.likeO, T.o), sa2 = seps(p.likeA, T.a)
		for (const [k, v] of sep) {
			const x = sa2.get(k), y = so.get(k)
			if (x !== undefined && y !== undefined && x !== y && lf(v) === y) sep.set(k, x.replace(/\n/g, s.nl))
		}
	}
	const yoursNode = (x: Plan) => 'take' in x ? (x.side === 'b' ? x.take : undefined) : x.like
	const parts = 'obj' in p
		? p.obj.map(e => { const k = JSON.parse(e.keyRaw); return (pre.has(k) ? pre.get(k) : dPre) + e.keyRaw + (sep.has(k) ? sep.get(k) : s.colon) + render(e.p, depth + 1, s, texts, sa) })
		: p.arr.map(x => { const n = yoursNode(x); return (n && pre.has(n) ? pre.get(n) : dPre) + render(x, depth + 1, s, texts, sa) })
	const [open, close] = 'obj' in p ? ['{', '}'] : ['[', ']']
	if (!parts.length) return open + close
	return open + parts.join(',') + (tail !== undefined ? tail : (oneLine ? ' ' : s.nl + end)) + close
}

function jsonMerge3(base: string, theirs: string, yours: string): StructuredMerge {
	const parsed: Parsed[] = []
	for (const [name, t] of [['base', base], ['theirs', theirs], ['yours', yours]]) {
		try {
			parsed.push(parseJson(t))
		}
		catch (err) {
			if (!(err instanceof ParseError)) throw err
			return { decline: `${name} is not valid JSON` }
		}
	}
	const [o, a, b] = parsed
	if (a.comments || b.comments) return { decline: 'comments' }
	why = ''
	T = { o: base, a: theirs, b: yours }
	const r = m3(o.root, a.root, b.root, '')
	if (r === CONFLICT) return { decline: why }
	if (!r) return { decline: 'nothing left' }
	const s = style(yours), sa = style(theirs)
	const body = render(r, 0, s, { a: theirs, b: yours }, sa)
	// the text around the root (BOM, final newline): theirs' when only theirs changed it
	const edge = (f: (p: Parsed) => string) => f(a) !== f(o) && f(b) === f(o) ? f(a) : f(b)
	return { merged: edge(p => p.text.slice(0, p.root.start)) + body + edge(p => p.text.slice(p.root.end)) }
}
