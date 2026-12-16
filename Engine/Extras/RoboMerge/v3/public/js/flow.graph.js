// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

class Info {
    constructor(id, tooltip, name, sources) {
        this.id = id;
        this.tooltip = tooltip;
        this.name = name;
        this.sources = sources;
        this.filteredEdges = new Set();
        this.forcedEdges = new Set();
        this.blockAssetDests = new Set();
        this.importance = 0;
    }
    update(branch, getId) {
        const edgeId = (alias) => branch.def.name + '->' + getId(alias);
        // should really do the same for block assets
        this.filteredEdges = new Set([...this.filteredEdges, ...branch.def.graphFilteredTargets.map(edgeId)]);
        this.forcedEdges = new Set([...this.forcedEdges, ...branch.def.forceFlowTo.map(edgeId)]);
        this.blockAssetDests = new Set([...this.blockAssetDests, 
            ...branch.def.blockAssetTargets.filter(([key,value]) => value == 'all').map(([key]) => edgeId(key))]);
    }
}

function decoratedAlias(bot, alias) {
    return bot + ':' + alias;
}
function aliasForBranch(branch) {
    return decoratedAlias(branch.bot, branch.def.upperName);
}

const EDGE_STYLES = {
    roboshelf: [['color', 'purple'], ['arrowhead', 'diamond']],
    forced: [],
    gated: [['color', 'darkorange']],
    onRequest: [['color', 'darkgray'], ['style', 'dashed']],
    blockAssets: [['color', 'darkgray'], ['style', 'dashed'], ['arrowhead', 'odiamond']]
};

class Graph {
    constructor(allBranches, options) {
        this.allBranches = allBranches;
        this.options = options;
        this.nodeLabels = new Map();
        this.links = [];
        this.aliases = new Map();
        // decorated alias -> { in, out } cell ports, for nodes drawn as a cell of a stream's box
        this.ports = new Map();
        this.allInfos = [];
        this.connectedNodes = new Set();
        this.branchList = [];
        // edge style keys actually emitted on this graph — used by the legend
        // to hide rows whose arrow type doesn't appear in the rendered dot.
        this.usedEdgeStyles = new Set();
    }
    
    singleBot(botName) {
        this.branchList = this.allBranches.filter(b => b.bot === botName);
        this.findSharedNodes();
        this.addNodesAndEdges(false);
        const title = this.options.aliases.length > 0 ? botName + ' (' + this.options.aliases.join(", ") + ')': botName
        const lines = this.makeGraph(title, botName + ' integration paths');
        return { lines, usedEdgeStyles: this.usedEdgeStyles };
    }

    allBots() {
        this.branchList = this.options.botsToShow
            ? this.allBranches.filter(b => this.options.botsToShow.indexOf(b.bot) >= 0)
            : this.allBranches;
        this.findSharedNodes();
        this.addNodesAndEdges(this.options.showGroups);

        let title = 'All bots';
        if (this.options.botsToShow)
        {
            title = `Bots: ${this.options.botsToShow.join(',')}`;
        }

        const lines = this.makeGraph(title, 'Flow including shared bots');
        const nodes = this.allInfos.map(({ id, name, tooltip, sources }) => ({ id, name, tooltip, bots: [...new Set(sources.map(b => b.bot))] }));
        return { lines, usedEdgeStyles: this.usedEdgeStyles, nodes };
    }
    isHidden(id) {
        return !!this.options.hiddenNodes && this.options.hiddenNodes.has(id);
    }

    addNodesAndEdges(grouped) {
        for (const branchStatus of this.branchList) {
            const botTitle = grouped
                                ? this.options.aliases && this.options.aliases.get(branchStatus.bot).length > 0
                                    ? branchStatus.bot + ' (' + this.options.aliases.get(branchStatus.bot).join(", ") + ')'
                                    : branchStatus.bot
                                : null;

            this.addBranch(branchStatus, grouped ? branchStatus.bot : null, botTitle);
        }
        for (const info of this.allInfos) {
            for (const sourceBranch of info.sources) {
                info.update(sourceBranch, this.getIdForBot(sourceBranch.bot));
            }
        }
        for (const branchStatus of this.branchList) {
            for (const flow of branchStatus.def.flowsTo) {
                this.addEdge(branchStatus, flow);
            }
        }
    }
    makeGraph(title, tooltip) {
        const lines = [
            'digraph robomerge {',
            'fontname="sans-serif"; labelloc=top; fontsize=16;',
            'edge [penwidth=2]; nodesep=.7; ranksep=1.2;',
            `label = "${title}";`,
            `tooltip="${tooltip}";`,
            `node [shape=box, style=filled, fontname="sans-serif", fillcolor=moccasin];`,
        ];
        const nodeGroups = [];
        for (const [groupName, v] of this.nodeLabels) {
            const nodeInfo = [];
            nodeGroups.push([groupName, nodeInfo]);
            for (const info of v) {
                const { id, tooltip, name, importance } = info;
                let factor = (Math.min(importance, 10) - 1) / 9;
                nodeInfo.push({
                    importance: factor,
                    marginX: (.2 * (1 - factor) + .4 * factor).toPrecision(1),
                    marginY: (.1 * (1 - factor) + .25 * factor).toPrecision(1),
                    fontSize: (14 * (1 - factor) + 20 * factor).toPrecision(2),
                    info: info
                });
            }
        }
        for (const [groupName, nodeInfo] of nodeGroups) {
            if (groupName !== 'nogroup') {
                lines.push(`subgraph cluster_${groupName} {
                            label="${nodeInfo[0].info.title}";
                        `);
            }
            for (const info of nodeInfo) {
                if (this.isHidden(info.info.id) || (this.options.hideDisconnected && !this.connectedNodes.has(info.info.id))) {
                    continue;
                }
                if (info.info.cells) {
                    lines.push(this.boxLine(info));
                    continue;
                }
                const attrs = [
                    ['label', `"${info.info.name}"`],
                    ['tooltip', `"${info.info.tooltip}"`],
                    ['margin', `"${info.marginX},${info.marginY}"`],
                    ['fontsize', info.fontSize],
                ];
                if (info.importance > .5) {
                    attrs.push(['style', '"filled,bold"']);
                }
                if (info.info.graphNodeColor) {
                    attrs.push(['fillcolor', `"${info.info.graphNodeColor}"`]);
                }
                const attrStrs = attrs.map(([key, value]) => `${key}=${value}`);
                lines.push(`${info.info.id} [${attrStrs.join(', ')}];`);
            }
            if (groupName !== 'nogroup') {
                lines.push('}');
            }
        }
        lines.push(...this.linkLines());
        lines.push('}');
        return lines;
    }
    // Where two branches flow both ways, only one direction sets the ranks: the one into a
    // box's node cell, then forced over on-request, then the one heading toward the group's
    // most important node.
    // Two-way pairs with the same style are drawn as one edge with arrows at both ends.
    linkLines() {
        const neighbours = new Map();
        for (const link of this.links) {
            setDefault(neighbours, link.src, []).push(link.dst);
            setDefault(neighbours, link.dst, []).push(link.src);
        }
        const importance = new Map(this.allInfos.map(info => [info.id, info.importance]));
        const roots = [...neighbours.keys()].sort((a, b) => importance.get(b) - importance.get(a));
        const depth = new Map();
        for (const root of roots) {
            if (depth.has(root)) {
                continue;
            }
            depth.set(root, 0);
            const queue = [root];
            for (let i = 0; i < queue.length; ++i) {
                for (const next of neighbours.get(queue[i])) {
                    if (!depth.has(next)) {
                        depth.set(next, depth.get(queue[i]) + 1);
                        queue.push(next);
                    }
                }
            }
        }

        // Each group's hub lists its children busiest first, alternating between the two ends,
        // so ones with more hanging off them get room at the sides and single nodes sit between
        const lines = [];
        const links = [...this.links];
        const hubOut = new Set();
        for (const hub of roots.filter(root => depth.get(root) === 0)) {
            const feedsHub = new Set(links.filter(l => l.dst === hub && l.isForced).map(l => l.src));
            const out = links.filter(l => l.src === hub && l.dst !== hub && !feedsHub.has(l.dst));
            const children = [...new Set(out.map(l => l.dst))];
            if (children.length < 3) {
                continue;
            }
            const busy = (id) => new Set(neighbours.get(id)).size - 1;
            const sorted = children.map((id, i) => ({ id, i })).sort((a, b) => busy(b.id) - busy(a.id) || a.i - b.i);
            const left = [], right = [];
            sorted.forEach(({ id }, i) => i % 2 ? right.unshift(id) : left.push(id));
            const place = new Map([...left, ...right].map((id, i) => [id, i]));
            const slots = out.map(l => links.indexOf(l));
            out.sort((a, b) => place.get(a.dst) - place.get(b.dst));
            slots.forEach((slot, i) => links[slot] = out[i]);
            out.forEach(l => hubOut.add(l));
            lines.push(`${hub} [ordering=out];`);
        }

        // pair with the reverse edge between the same cells if there is one, else any between the same nodes
        const ends = (src, srcPort, dst, dstPort) => `${src}:${srcPort || ''}->${dst}:${dstPort || ''}`;
        const byEnds = new Map(this.links.map(link => [ends(link.src, link.srcPort, link.dst, link.dstPort), link]));
        const byNodes = new Map();
        for (const link of this.links) {
            setDefault(byNodes, link.src + '->' + link.dst, []).push(link);
        }
        // A node feeding one of a box's node cells sits above the box, so the box's own
        // edges back to that node don't set ranks
        const feedsCell = new Set(this.links.filter(l => l.dstPort && l.dstPort !== 'stream').map(l => l.src + '->' + l.dst));
        const yields = (l) => l.srcPort === 'stream' && feedsCell.has(l.dst + '->' + l.src);
        // such an edge heads up, so it leaves from the top of the cell rather than wherever dot picks
        const upward = (l) => ({ ...l, srcPort: l.srcPort + ':n' });
        const sameStyle = (a, b) => JSON.stringify(a.styles) === JSON.stringify(b.styles);
        const done = new Set();
        // each edge line goes where its own link sits, so pairing doesn't undo the hubs' child order
        const edgeLines = [];
        const at = (...pair) => links.indexOf(pair.find(l => hubOut.has(l)) || pair[0]);
        for (const link of links) {
            if (done.has(link)) {
                continue;
            }
            done.add(link);
            const exact = byEnds.get(ends(link.dst, link.dstPort, link.src, link.srcPort));
            const reverse = link.src === link.dst ? null :
                exact && !done.has(exact) ? exact : (byNodes.get(link.dst + '->' + link.src) || []).find(l => !done.has(l));
            if (!reverse || done.has(reverse)) {
                edgeLines.push([at(link), yields(link)
                    ? this.linkLine(upward(link), [...link.styles, ['constraint', 'false']], link.tooltip)
                    : this.linkLine(link, link.styles, link.tooltip)]);
                continue;
            }
            done.add(reverse);
            const towardHub = (l) => depth.get(l.dst) < depth.get(l.src);
            const leads = yields(link) !== yields(reverse) ? !yields(link) :
                link.isForced !== reverse.isForced ? link.isForced : towardHub(link) || !towardHub(reverse);
            const [ranked, other] = leads ? [link, reverse] : [reverse, link];
            // a pair that leaves and lands on different cells of a box stays two arrows
            const samePorts = link.srcPort === reverse.dstPort && link.dstPort === reverse.srcPort;
            if (sameStyle(link, reverse) && samePorts) {
                const head = ranked.styles.find(([key]) => key === 'arrowhead');
                const styles = [...ranked.styles, ...(head ? [['arrowtail', head[1]]] : []), ['dir', 'both']];
                edgeLines.push([at(ranked, other), this.linkLine(ranked, styles, ranked.tooltip + '\n' + other.tooltip)]);
            }
            else {
                edgeLines.push([at(ranked), this.linkLine(ranked, ranked.styles, ranked.tooltip)]);
                // dot draws two edges pinned to the same cell on top of each other, so the
                // reverse one goes to the box's outer corner (the stream cell is leftmost)
                const corner = (port, compass) => samePorts && port === 'stream' ? `${port}:${compass}` : port;
                const moved = samePorts ? { ...other, srcPort: corner(other.srcPort, 'nw'), dstPort: corner(other.dstPort, 'sw') }
                    : yields(other) ? upward(other) : other;
                edgeLines.push([at(other), this.linkLine(moved, [...other.styles, ['constraint', 'false']], other.tooltip)]);
            }
        }
        edgeLines.sort((a, b) => a[0] - b[0]);
        return [...lines, ...edgeLines.map(([, line]) => line)];
    }
    linkLine(link, styles, tooltip) {
        const end = (id, port) => port ? `${id}:${port}` : id;
        const styleStrs = styles.map(([key, value]) => `${key}=${value}`);
        const suffix = styleStrs.length === 0 ? '' : ` [${styleStrs.join(', ')}]`;
        return `${end(link.src, link.srcPort)} -> ${end(link.dst, link.dstPort)}${suffix} [tooltip="${tooltip}"];`;
    }
    // A stream's box: the stream's own cell first, then a cell per node that has one
    boxLine({ info, importance, fontSize }) {
        const esc = s => String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
        const padding = Math.round(6 + 6 * importance);
        const border = importance > .5 ? 2 : 1;
        const bg = info.graphNodeColor || 'moccasin';
        const cells = info.cells.map(cell => {
            const text = cell.port === 'stream' ? `<B>${esc(cell.label)}</B>` : esc(cell.label);
            // spaces either side: the font's real width can run past what graphviz allows for
            return `<TD PORT="${cell.port}">&#160;${text}&#160;</TD>`;
        });
        const table = `<TABLE BORDER="0" CELLBORDER="${border}" CELLSPACING="0" CELLPADDING="${padding}" BGCOLOR="${esc(bg)}"><TR>${cells.join('')}</TR></TABLE>`;
        return `${info.id} [shape=none, style="", margin=0, fontsize=${fontSize}, tooltip="${info.tooltip}", label=<${table}>];`;
    }
    addBranch(branchStatus, group = null, title = null) {
        const branch = branchStatus.def;
        if (this.aliases.has(decoratedAlias(branchStatus.bot, branch.upperName)))
            return;
        let tooltip = `${branchStatus.bot} - ${branch.rootPath}`;
        if (branch.aliases && branch.aliases.length !== 0) {
            const displayAliases = branch.aliases.map(a => a === branch.upperName ? branchStatus.display_name : a);
            tooltip += ` (${displayAliases.join(', ')})`;
        }
        const info = new Info(`_${branchStatus.bot}_${branch.upperName.replace(/[^\w]+/g, '_')}`, tooltip, branchStatus.display_name, [branchStatus]);
        info.title = title
        this.allInfos.push(info);
        if (branch.config.graphNodeColor) {
            info.graphNodeColor = branch.config.graphNodeColor;
        }
        if (branch.upperName === 'MAIN') {
            // special case branches named Main
            info.importance = 10;
        }
        // note: branch.upperName is always in branch.aliases
        for (const alias of branch.aliases) {
            this.aliases.set(decoratedAlias(branchStatus.bot, alias), info);
        }
        setDefault(this.nodeLabels, group || 'nogroup', []).push(info);
    }
    // dstName 
    addEdge(srcBranchStatus, dst) {
        const src = aliasForBranch(srcBranchStatus);
        const srcInfo = this.aliases.get(src);
        const dstInfo = this.aliases.get(decoratedAlias(srcBranchStatus.bot, dst));
        ++srcInfo.importance;
        ++dstInfo.importance;
        if (this.isHidden(srcInfo.id) || this.isHidden(dstInfo.id)) {
            return;
        }
        const dstId = this.getIdForBot(srcBranchStatus.bot)(dst);
        const hasEdge = (edges) => edges.has(srcBranchStatus.def.name + '->' + dstId);
        const isForced = hasEdge(srcInfo.forcedEdges);
        if (!isForced && this.options.showOnlyForced) {
            return;
        }
        const isFiltered = hasEdge(srcInfo.filteredEdges);
        if (isFiltered && !this.options.showFiltered) {
            return;
        }
        const isGated = new Map(srcBranchStatus.def.edgeProperties).get(dst).lastGoodCLPath
        this.connectedNodes.add(srcInfo.id);
        this.connectedNodes.add(dstInfo.id);
        const edgeStyle = isForced ? (isGated ? 'gated' : 'forced') :
                hasEdge(srcInfo.blockAssetDests) ? 'blockAssets' : 'onRequest';
        this.usedEdgeStyles.add(edgeStyle);
        const styles = [...EDGE_STYLES[edgeStyle]];

        // prepare the tool tip of the edge to be as informative as possible
        let tooltipcontent = `${srcInfo.name} -> ${dstInfo.name} (${edgeStyle})\n`;
        tooltipcontent += `\n${srcInfo.name}:\n${srcInfo.tooltip}\n`;
        tooltipcontent += `\n${dstInfo.name}:\n${dstInfo.tooltip}\n`;
        if (isGated)
        {
            tooltipcontent += `\nlast good CL path:\n${isGated}`
        }

        const srcPorts = this.ports.get(src);
        const dstPorts = this.ports.get(decoratedAlias(srcBranchStatus.bot, dst));
        const link = { src: srcInfo.id, dst: dstInfo.id, srcPort: srcPorts && srcPorts.out, dstPort: dstPorts && dstPorts.in,
            styles, tooltip: tooltipcontent, isForced };
        this.links.push(link);
    }
    // Nodes of different bots in the same stream share one node, whatever their streamSubpath.
    // Where a bot splits a stream across several nodes, or has a uniqueBranch node in it, the
    // stream is drawn as one box: the stream's own cell, then a cell per such node. Edges land
    // on a node's cell; edges out of a node watching the whole stream leave from the stream's
    // cell, as every node of the stream sees every change in it.
    findSharedNodes() {
        const byStream = new Map();
        for (const branchStatus of this.branchList) {
            setDefault(byStream, branchStatus.def.stream || branchStatus.def.rootPath, []).push(branchStatus);
        }

        for (const [key, members] of byStream) {
            if (members.length < 2) {
                continue;
            }
            const nodesOfBot = new Map();
            for (const b of members) {
                setDefault(nodesOfBot, b.bot, []).push(b);
            }
            const leaf = key.replace(/\/\.\.\.$/, '').split('/').pop();
            const wholeStream = b => !b.def.stream || b.def.rootPath === b.def.stream + '/...';

            // cell label -> members; '' is the stream's own cell. Regular nodes get cells before uniqueBranch ones
            const cellMembers = new Map([['', []]]);
            for (const b of [...members].sort((x, y) => !!x.def.uniqueBranch - !!y.def.uniqueBranch)) {
                let label = '';
                if (nodesOfBot.get(b.bot).length > 1 || b.def.uniqueBranch) {
                    if (!wholeStream(b)) {
                        label = b.def.rootPath.slice(b.def.stream.length + 1).replace(/\/\.\.\.$/, '');
                    }
                    else {
                        const name = b.display_name;
                        const at = name.toLowerCase().indexOf(leaf.toLowerCase());
                        label = at < 0 ? name : name.slice(at + leaf.length).replace(/^[-_.\s]+|[-_.\s]+$/g, '');
                        if (!label && b.def.uniqueBranch) {
                            label = name;
                        }
                    }
                    // two nodes of one bot never share a cell
                    const taken = cellMembers.get(label);
                    if (taken && taken.some(other => other.bot === b.bot)) {
                        label = b.display_name;
                    }
                }
                setDefault(cellMembers, label, []).push(b);
            }

            const tooltip = members.map(b => {
                let tip = `${b.bot} - ${b.def.rootPath}`;
                if (b.def.aliases && b.def.aliases.length !== 0) {
                    tip += ` (${b.def.aliases.map(a => a === b.def.upperName ? b.display_name : a).join(', ')})`;
                }
                return tip;
            }).join('\n');

            const streamMembers = cellMembers.get('');
            const streamLabel = streamMembers.length === 1 ? streamMembers[0].display_name : streamMembers.length > 1 ? key : leaf;
            const boxed = cellMembers.size > 1;
            const info = new Info(key.replace(/[^\w]+/g, '_'), tooltip, boxed ? streamLabel : key, members);
            const color = members.map(b => b.def.config.graphNodeColor).find(c => c);
            if (color) {
                info.graphNodeColor = color;
            }
            if (boxed) {
                info.cells = [];
                let n = 0;
                for (const [label, cellNodes] of cellMembers) {
                    const port = label ? `c${++n}` : 'stream';
                    info.cells.push({ port, label: label || streamLabel });
                    for (const b of cellNodes) {
                        const ports = { in: port, out: wholeStream(b) ? 'stream' : port };
                        for (const alias of b.def.aliases) {
                            this.ports.set(decoratedAlias(b.bot, alias), ports);
                        }
                    }
                }
            }
            this.allInfos.push(info);
            for (const b of members) {
                for (const alias of b.def.aliases) {
                    this.aliases.set(decoratedAlias(b.bot, alias), info);
                }
            }
            setDefault(this.nodeLabels, 'nogroup', []).push(info);
        }
    }
    getIdForBot(bot) {
        return (alias) => {
            const info = this.aliases.get(decoratedAlias(bot, alias));
            const ports = this.ports.get(decoratedAlias(bot, alias));
            return info ? info.id + (ports ? ':' + ports.in : '') : alias;
        };
    }
}