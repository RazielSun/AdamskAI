# The state machine of a behavior file as a diagram, shared by Tools/adsk_graph.sh and Tools/adsk_graph_win64.ps1.
# Usage: python3 -I adsk_graph.py <file.xml> [mermaid|dot|json]. Mermaid renders in GitHub Markdown inside a ```mermaid
# block; DOT renders with Graphviz (`dot -Tsvg`); JSON (schema adsk.graph/1) is for editors: states, transitions and
# trees with their source lines, and the trees of imported libraries. It reads the file as written and checks nothing:
# validate first.
# Exit codes: 0 written, 2 usage or a file that is not an Agent.

import json
import os
import sys
import xml.etree.ElementTree as ET
from xml.parsers import expat


def condition(on):
    """The handler's guard as text: `if Target is none`, `unless Alert`, `60%`."""
    parts = []
    for key in ("if", "unless"):
        if key in on.attrib:
            text = f"{key} {on.attrib[key]}"
            for op in ("is", "below", "above"):
                if op in on.attrib:
                    text += f" {op} {on.attrib[op]}"
            parts.append(text)
    if on.find("When") is not None or on.find("Any") is not None:
        parts.append("when ...")
    if "chance" in on.attrib:
        chance = on.attrib["chance"]
        try:
            parts.append(f"{float(chance) * 100:g}%")
        except ValueError:
            parts.append(f"chance {chance}")
    return ", ".join(parts)


def label(on):
    text = on.attrib.get("event", "?")
    guard = condition(on)
    return f"{text} [{guard}]" if guard else text


class Graph:
    def __init__(self, root):
        self.machine = root.find("StateMachine")
        if self.machine is None:
            raise ValueError("no StateMachine")
        self.edges = []
        self.collect(self.machine)

    def collect(self, state):
        for on in state.findall("On"):
            if "goto" in on.attrib:
                self.edges.append((state.attrib["id"], on.attrib["goto"], label(on)))
        for child in state.findall("State"):
            self.collect(child)

    @staticmethod
    def entry(state):
        """How a parent picks its child: `initial`, a `select` mode, and `history`."""
        notes = []
        if "select" in state.attrib:
            notes.append(f"select={state.attrib['select']}")
        if "history" in state.attrib:
            notes.append(f"history={state.attrib['history']}")
        return notes

    def mermaid(self):
        lines = ["stateDiagram-v2"]

        def emit(state, depth):
            pad = "  " * depth
            children = state.findall("State")
            sid = state.attrib["id"]
            if children:
                if state is not self.machine:
                    lines.append(f"{pad}state {sid} {{")
                inner = pad + ("  " if state is not self.machine else "")
                lines.append(f"{inner}[*] --> {state.attrib.get('initial', children[0].attrib['id'])}")
                for note in self.entry(state):
                    lines.append(f"{inner}note right of {state.attrib.get('initial', children[0].attrib['id'])} : {sid} {note}")
                for child in children:
                    emit(child, depth + (0 if state is self.machine else 1))
                if state is not self.machine:
                    lines.append(f"{pad}}}")
            elif "tree" in state.attrib:
                lines.append(f"{pad}{sid} : tree {state.attrib['tree']}")
            else:
                # Declared inside its parent, so an edge naming it does not create it at the top level.
                lines.append(f"{pad}{sid}")

        emit(self.machine, 1)
        for source, target, text in self.edges:
            lines.append(f"  {source} --> {target} : {text}")
        return "\n".join(lines) + "\n"

    def dot(self):
        lines = ["digraph agent {", "  compound=true;", "  node [shape=box, style=rounded];"]

        def emit(state, depth):
            pad = "  " * depth
            children = state.findall("State")
            sid = state.attrib["id"]
            if children:
                notes = ", ".join([f"initial={state.attrib.get('initial', '')}"] + self.entry(state))
                lines.append(f'{pad}subgraph "cluster_{sid}" {{')
                lines.append(f'{pad}  label="{sid} ({notes})";')
                for child in children:
                    emit(child, depth + 1)
                lines.append(f"{pad}}}")
            else:
                tree = f"\\ntree {state.attrib['tree']}" if "tree" in state.attrib else ""
                lines.append(f'{pad}"{sid}" [label="{sid}{tree}"];')

        emit(self.machine, 1)
        leaves = {s.attrib["id"]: s for s in self.machine.iter("State") if s.find("State") is None}
        parents = {s.attrib["id"]: s for s in self.machine.iter("State") if s.find("State") is not None}
        parents[self.machine.attrib["id"]] = self.machine

        def anchor(sid):
            """A leaf inside a parent, so an edge to or from a parent can attach to its cluster."""
            state = parents.get(sid)
            while state is not None and state.find("State") is not None:
                state = next((c for c in state.findall("State") if c.attrib["id"] == state.attrib.get("initial")), state.findall("State")[0])
            return state.attrib["id"] if state is not None else sid

        for source, target, text in self.edges:
            attrs = [f'label="{text}"']
            if source in parents:
                attrs.append(f'ltail="cluster_{source}"')
            if target in parents:
                attrs.append(f'lhead="cluster_{target}"')
            src = source if source in leaves else anchor(source)
            dst = target if target in leaves else anchor(target)
            lines.append(f'  "{src}" -> "{dst}" [{", ".join(attrs)}];')
        lines.append("}")
        return "\n".join(lines) + "\n"


def parse_with_lines(path):
    """The root element and LINES: element -> (first, last) 1-based source line."""
    builder = ET.TreeBuilder()
    lines = {}
    parser = expat.ParserCreate()
    stack = []

    def start(tag, attrib):
        element = builder.start(tag, attrib)
        lines[element] = (parser.CurrentLineNumber, parser.CurrentLineNumber)
        stack.append(element)

    def end(tag):
        element = builder.end(tag)
        lines[element] = (lines[element][0], parser.CurrentLineNumber)
        stack.pop()

    parser.StartElementHandler = start
    parser.EndElementHandler = end
    with open(path, "rb") as source:
        parser.ParseFile(source)
    return builder.close(), lines


def find_import(importer, src):
    """`src` resolves in the importer's behavior root: the nearest folder above the importer that holds it."""
    folder = os.path.dirname(os.path.abspath(importer))
    while True:
        candidate = os.path.join(folder, src)
        if os.path.isfile(candidate):
            return candidate
        parent = os.path.dirname(folder)
        if parent == folder:
            return None
        folder = parent


def tree_node(element, lines):
    rows = {k: v for k, v in element.attrib.items() if k != "id"}
    first, last = lines[element]
    return {"tag": element.tag, "id": element.attrib.get("id", ""), "line": first, "end": last,
            "attrs": rows, "children": [tree_node(child, lines) for child in element]}


def trees_of(parsed, file):
    root, lines = parsed
    return [dict(tree_node(tree, lines), file=file) for tree in root.findall("Tree")]


def state_json(state, lines):
    keys = ("tree", "initial", "select", "history", "tags")
    first, last = lines[state]
    return {"id": state.attrib["id"], "line": first, "end": last,
            **{key: state.attrib[key] for key in keys if key in state.attrib},
            "children": [state_json(child, lines) for child in state.findall("State")]}


def to_json(path):
    parsed = parse_with_lines(path)
    root, lines = parsed
    if root.tag not in ("Agent", "Library"):
        raise ValueError("the root element is not Agent or Library")
    result = {"schema": "adsk.graph/1", "kind": root.tag.lower(), "id": root.attrib.get("id", ""),
              "machine": None, "transitions": [], "trees": trees_of(parsed, path), "imports": []}
    machine = root.find("StateMachine")
    if machine is not None:
        result["machine"] = state_json(machine, lines)
        for state in machine.iter("State"):
            for on in state.findall("On"):
                if "goto" in on.attrib:
                    result["transitions"].append({"source": state.attrib["id"], "target": on.attrib["goto"],
                                                  "label": label(on), "line": lines[on][0]})
        for on in machine.findall("On"):
            if "goto" in on.attrib:
                result["transitions"].append({"source": machine.attrib["id"], "target": on.attrib["goto"],
                                              "label": label(on), "line": lines[on][0]})
    for element in root.findall("Import"):
        src = element.attrib.get("src", "")
        found = find_import(path, src)
        entry = {"src": src, "line": lines[element][0], "file": found}
        if found:
            try:
                result["trees"] += trees_of(parse_with_lines(found), found)
            except (OSError, expat.ExpatError) as error:
                entry["error"] = str(error)
        result["imports"].append(entry)
    return result


def main(argv):
    if len(argv) < 2 or len(argv) > 3 or (len(argv) == 3 and argv[2] not in ("mermaid", "dot", "json")):
        print("usage: adsk_graph.py <file.xml> [mermaid|dot|json]", file=sys.stderr)
        return 2
    mode = argv[2] if len(argv) == 3 else "mermaid"
    try:
        if mode == "json":
            sys.stdout.write(json.dumps(to_json(argv[1])) + "\n")
            return 0
        root = ET.parse(argv[1]).getroot()
        if root.tag != "Agent":
            raise ValueError("the root element is not Agent")
        graph = Graph(root)
    except (OSError, ET.ParseError, expat.ExpatError, ValueError, KeyError) as error:
        print(f"ERROR: {argv[1]}: {error}", file=sys.stderr)
        return 2
    sys.stdout.write(graph.dot() if mode == "dot" else graph.mermaid())
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
